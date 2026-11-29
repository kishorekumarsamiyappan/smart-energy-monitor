#include "led_indicator.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include <math.h>
#include <string.h>

static const char *TAG = "SEM_LED";
static const char *NVS_IO_NS = "sem_io";
static const char *NVS_IO_KEY = "cfg_v2";

#define SEM_LONG_OFFLINE_MS 1800000ULL

static sem_led_io_config_t s_cfg = {
    .status_mode = STATUS_LED_MODE_SINGLE_GPIO,
    .status_single_gpio = SEM_STATUS_LED_DEFAULT_GPIO,
    .pulse_enabled = true,
    .pulse_gpio = 21,
    .pulse_imp_per_kwh = 1600,
};

static volatile sem_device_visual_state_t s_visual_state = LED_DEV_STATE_BLE_PROV;
static volatile uint32_t s_pending_pulses = 0;
static volatile uint64_t s_reconn_blink_start_ms = 0;
static volatile uint64_t s_offline_start_ms = 0;
static double s_wh_accum = 0.0;
static int s_configured_status_gpio = -1;
static int s_configured_pulse_gpio = -1;

static uint64_t now_ms(void) {
    return (uint64_t)(esp_timer_get_time() / 1000LL);
}

static bool is_valid_led_gpio(int gpio) {
    if (gpio < 1 || gpio > 48) return false;
    if (gpio == 4 || gpio == 5 || gpio == 19 || gpio == 20) return false;
    if (gpio >= 26 && gpio <= 32) return false;
    return true;
}

static void configure_outputs(void) {
    if (s_configured_status_gpio != s_cfg.status_single_gpio) {
        if (s_configured_status_gpio >= 1 && s_configured_status_gpio <= 48) {
            gpio_set_level((gpio_num_t)s_configured_status_gpio, 0);
        }
        s_configured_status_gpio = -1;
    }

    if (s_cfg.status_mode == STATUS_LED_MODE_SINGLE_GPIO && is_valid_led_gpio(s_cfg.status_single_gpio)) {
        gpio_config_t io = {
            .pin_bit_mask = (1ULL << s_cfg.status_single_gpio),
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        if (gpio_config(&io) == ESP_OK) {
            gpio_set_level((gpio_num_t)s_cfg.status_single_gpio, 0);
            s_configured_status_gpio = s_cfg.status_single_gpio;
        }
    }

    if (s_configured_pulse_gpio != s_cfg.pulse_gpio) {
        if (s_configured_pulse_gpio >= 1 && s_configured_pulse_gpio <= 48) {
            gpio_set_level((gpio_num_t)s_configured_pulse_gpio, 0);
        }
        s_configured_pulse_gpio = -1;
    }

    if (s_cfg.pulse_enabled && is_valid_led_gpio(s_cfg.pulse_gpio) && s_cfg.pulse_gpio != s_cfg.status_single_gpio) {
        gpio_config_t io = {
            .pin_bit_mask = (1ULL << s_cfg.pulse_gpio),
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        if (gpio_config(&io) == ESP_OK) {
            gpio_set_level((gpio_num_t)s_cfg.pulse_gpio, 0);
            s_configured_pulse_gpio = s_cfg.pulse_gpio;
        }
    }
}

static bool compute_status_led_level(uint64_t t_ms) {
    // 1. Fresh online/reconnect confirmation: 200 ms ON / 200 ms OFF x 3 times
    uint64_t reconn_start = s_reconn_blink_start_ms;
    if (reconn_start != 0ULL) {
        uint64_t elapsed = (t_ms >= reconn_start) ? (t_ms - reconn_start) : 0ULL;
        if (elapsed < 1200ULL) {
            return (elapsed < 1000ULL) && (((elapsed / 200ULL) % 2ULL) == 0ULL);
        }
        s_reconn_blink_start_ms = 0ULL;
    }

    switch (s_visual_state) {
        case LED_DEV_STATE_BLE_PROV: {
            // Provisioning / AP-equivalent active: 200 ms ON / 200 ms OFF x 3 times, then 2 s pause
            uint64_t phase = t_ms % 3000ULL;
            return (phase < 1000ULL) && (((phase / 200ULL) % 2ULL) == 0ULL);
        }
        case LED_DEV_STATE_ONLINE:
            // Online & sending telemetry: 150 ms blink once every 15 seconds
            return (t_ms % 15000ULL) < 150ULL;
        case LED_DEV_STATE_OFFLINE_BUFFER: {
            uint64_t off_start = s_offline_start_ms;
            if (off_start == 0ULL) {
                s_offline_start_ms = t_ms;
                off_start = t_ms;
            }
            uint64_t offline_elapsed = (t_ms >= off_start) ? (t_ms - off_start) : 0ULL;
            if (offline_elapsed >= SEM_LONG_OFFLINE_MS) {
                // Long offline (>= 30 min): double-blink (50 ms ON, 150 ms OFF, 50 ms ON) once every 30 s
                uint64_t phase = t_ms % 30000ULL;
                return (phase < 50ULL) || (phase >= 200ULL && phase < 250ULL);
            }
            // Offline (< 30 min): once every 15 minutes (900 s), fast blink (150 ms ON/OFF) for 60 s
            uint64_t cycle_pos = offline_elapsed % 900000ULL;
            if (cycle_pos < 60000ULL) {
                return ((cycle_pos / 150ULL) % 2ULL) == 0ULL;
            }
            return false;
        }
        case LED_DEV_STATE_FOTA:
        case LED_DEV_STATE_FAULT:
        default:
            return ((t_ms / 150ULL) % 2ULL) == 0ULL;
    }
}

static void led_service_task(void *arg) {
    (void)arg;
    bool pulse_active = false;
    uint64_t pulse_off_at_ms = 0;

    while (1) {
        uint64_t t_ms = now_ms();

        // 1. Non-blocking External Consumption Pulse LED blink (keeps 25 ms status LED cadence accurate)
        if (pulse_active) {
            if (t_ms >= pulse_off_at_ms) {
                if (s_configured_pulse_gpio >= 1) {
                    gpio_set_level((gpio_num_t)s_configured_pulse_gpio, 0);
                }
                pulse_active = false;
            }
        } else if (s_cfg.pulse_enabled && s_pending_pulses > 0 && s_configured_pulse_gpio >= 1) {
            s_pending_pulses--;
            gpio_set_level((gpio_num_t)s_configured_pulse_gpio, 1);
            pulse_active = true;
            pulse_off_at_ms = t_ms + 50ULL;
        }

        // 2. Single-GPIO Status LED (GPIO 15 default)
        if (s_configured_status_gpio >= 1) {
            if (s_cfg.status_mode == STATUS_LED_MODE_SINGLE_GPIO) {
                gpio_set_level((gpio_num_t)s_configured_status_gpio, compute_status_led_level(t_ms) ? 1 : 0);
            } else {
                gpio_set_level((gpio_num_t)s_configured_status_gpio, 0);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(25));
    }
}

void led_ind_init(void) {
    nvs_handle_t h;
    if (nvs_open(NVS_IO_NS, NVS_READONLY, &h) == ESP_OK) {
        sem_led_io_config_t loaded_cfg;
        size_t sz = sizeof(loaded_cfg);
        if (nvs_get_blob(h, NVS_IO_KEY, &loaded_cfg, &sz) == ESP_OK && sz == sizeof(loaded_cfg)) {
            s_cfg = loaded_cfg;
        }
        nvs_close(h);
    }
    if (!is_valid_led_gpio(s_cfg.status_single_gpio)) {
        s_cfg.status_single_gpio = SEM_STATUS_LED_DEFAULT_GPIO;
    }
    configure_outputs();
    xTaskCreate(led_service_task, "sem_led", 3072, NULL, 3, NULL);
    ESP_LOGI(TAG, "LED indicator ready (status_mode=%d, status_gpio=%d, pulse_gpio=%d, %d imp/kWh)",
             (int)s_cfg.status_mode, s_cfg.status_single_gpio, s_cfg.pulse_gpio, s_cfg.pulse_imp_per_kwh);
}

void led_ind_set_visual_state(sem_device_visual_state_t state) {
    sem_device_visual_state_t prev = s_visual_state;
    uint64_t t_ms = now_ms();
    s_visual_state = state;

    if (state == LED_DEV_STATE_ONLINE) {
        s_offline_start_ms = 0ULL;
        if (prev != LED_DEV_STATE_ONLINE) {
            s_reconn_blink_start_ms = t_ms;
        }
    } else if (state == LED_DEV_STATE_OFFLINE_BUFFER) {
        if (prev != LED_DEV_STATE_OFFLINE_BUFFER || s_offline_start_ms == 0ULL) {
            s_offline_start_ms = t_ms;
        }
    }
}

void led_ind_on_power_sample(float active_power_w, double dt_sec) {
    if (!s_cfg.pulse_enabled || active_power_w <= 1.0f || dt_sec <= 0.0) return;
    double wh_step = ((double)active_power_w * dt_sec) / 3600.0;
    s_wh_accum += wh_step;
    double wh_per_pulse = 1000.0 / (double)(s_cfg.pulse_imp_per_kwh > 0 ? s_cfg.pulse_imp_per_kwh : 1000);
    while (s_wh_accum >= wh_per_pulse) {
        s_wh_accum -= wh_per_pulse;
        if (s_pending_pulses < 10) s_pending_pulses++;
    }
}

void led_ind_apply_config_json(const cJSON *io_cfg) {
    if (!cJSON_IsObject(io_cfg)) return;

    const cJSON *mode = cJSON_GetObjectItem(io_cfg, "status_mode");
    if (!mode) mode = cJSON_GetObjectItem(io_cfg, "status_led_mode");
    const cJSON *single_g = cJSON_GetObjectItem(io_cfg, "single_gpio");
    if (!single_g) single_g = cJSON_GetObjectItem(io_cfg, "status_single_led_gpio");
    const cJSON *p_en = cJSON_GetObjectItem(io_cfg, "pulse_enabled");
    if (!p_en) p_en = cJSON_GetObjectItem(io_cfg, "pulse_led_enabled");
    const cJSON *p_g = cJSON_GetObjectItem(io_cfg, "pulse_gpio");
    if (!p_g) p_g = cJSON_GetObjectItem(io_cfg, "pulse_led_gpio");
    const cJSON *p_imp = cJSON_GetObjectItem(io_cfg, "imp_per_kwh");
    if (!p_imp) p_imp = cJSON_GetObjectItem(io_cfg, "pulse_imp_per_kwh");

    if (cJSON_IsString(mode)) {
        if (strcmp(mode->valuestring, "disabled") == 0) {
            s_cfg.status_mode = STATUS_LED_MODE_DISABLED;
        } else if (strcmp(mode->valuestring, "single_gpio") == 0 ||
                   strcmp(mode->valuestring, "inbuilt_rgb") == 0) {
            s_cfg.status_mode = STATUS_LED_MODE_SINGLE_GPIO;
        }
    }
    if (cJSON_IsNumber(single_g) && is_valid_led_gpio(single_g->valueint) && single_g->valueint != 48) {
        s_cfg.status_single_gpio = single_g->valueint;
    }
    if (cJSON_IsBool(p_en)) s_cfg.pulse_enabled = cJSON_IsTrue(p_en);
    if (cJSON_IsNumber(p_g) && is_valid_led_gpio(p_g->valueint)) s_cfg.pulse_gpio = p_g->valueint;
    if (cJSON_IsNumber(p_imp) && p_imp->valueint >= 100) s_cfg.pulse_imp_per_kwh = p_imp->valueint;

    nvs_handle_t h;
    if (nvs_open(NVS_IO_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, NVS_IO_KEY, &s_cfg, sizeof(s_cfg));
        nvs_commit(h);
        nvs_close(h);
    }
    configure_outputs();
    ESP_LOGI(TAG, "Applied I/O LED config (mode=%d, status_gpio=%d, pulse_en=%d, pulse_gpio=%d, %d imp/kWh)",
             (int)s_cfg.status_mode, s_cfg.status_single_gpio, s_cfg.pulse_enabled, s_cfg.pulse_gpio, s_cfg.pulse_imp_per_kwh);
}
