#include "ads131m02.h"
#include "ble_provisioning.h"
#include "calibration.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "energy_counter.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "fota_manager.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "led_indicator.h"
#include "mqtt_client_app.h"
#include "emon_current.h"
#include "offline_buffer.h"
#include "persistent_storage.h"
#include "power_calc.h"
#include "relay_controller.h"
#include "sensors.h"
#include "watchdog.h"
#include "wifi_manager.h"
#include "zmpt101b.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static const char *TAG = "SEM_MAIN";
#define SEM_FIRMWARE_VERSION "1.3.5"

// ESP32-S3 Internal 12-bit ADC1 Pins (GPIO 4 = ZMPT101B, GPIO 5 = SCT-013-000, GPIO 15 = Status LED)
#define PIN_ADC_MOSI -1
#define PIN_ADC_MISO -1
#define PIN_ADC_SCLK -1
#define PIN_ADC_CS -1
#define PIN_ADC_DRDY -1
#define PIN_ADC_RESET -1
#define PIN_PROV_BTN 0

// Sensor sampling & filtering matching calibrated standalone ESP32-S3 reference
#define SAMPLE_INTERVAL_US 2000000LL
#define EMON_SAMPLES 1480
#define CURR_FILTER_SIZE 5
#define CURR_ZERO_THRESHOLD_A 0.15f
#define CURR_MAX_AMPS 100.0f
#define CURR_SMOOTHING_ALPHA 0.25f
#define VOLTAGE_LOOP_CYCLES 2

// EMQX Cloud Serverless TLS Root CA (DigiCert Global Root G2 - valid until 2038)
static const char *DEFAULT_CA_PEM =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIDjjCCAnagAwIBAgIQAzrx5qcRqaC7KGSxHQn65TANBgkqhkiG9w0BAQsFADBh\n"
    "MQswCQYDVQQGEwJVUzEVMBMGA1UEChMMRGlnaUNlcnQgSW5jMRkwFwYDVQQLExB3\n"
    "d3cuZGlnaWNlcnQuY29tMSAwHgYDVQQDExdEaWdpQ2VydCBHbG9iYWwgUm9vdCBH\n"
    "MjAeFw0xMzA4MDExMjAwMDBaFw0zODAxMTUxMjAwMDBaMGExCzAJBgNVBAYTAlVT\n"
    "MRUwEwYDVQQKEwxEaWdpQ2VydCBJbmMxGTAXBgNVBAsTEHd3dy5kaWdpY2VydC5j\n"
    "b20xIDAeBgNVBAMTF0RpZ2lDZXJ0IEdsb2JhbCBSb290IEcyMIIBIjANBgkqhkiG\n"
    "9w0BAQEFAAOCAQ8AMIIBCgKCAQEAuzfNNNx7a8myaJCtSnX/RrohCgiN9RlUyfuI\n"
    "2/Ou8jqJkTx65qsGGmvPrC3oXgkkRLpimn7Wo6h+4FR1IAWsULecYxpsMNzaHxmx\n"
    "1x7e/dfgy5SDN67sH0NO3Xss0r0upS/kqbitOtSZpLYl6ZtrAGCSYP9PIUkY92eQ\n"
    "q2EGnI/yuum06ZIya7XzV+hdG82MHauVBJVJ8zUtluNJbd134/tJS7SsVQepj5Wz\n"
    "tCO7TG1F8PapspUwtP1MVYwnSlcUfIKdzXOS0xZKBgyMUNGPHgm+F6HmIcr9g+UQ\n"
    "vIOlCsRnKPZzFBQ9RnbDhxSJITRNrw9FDKZJobq7nMWxM4MphQIDAQABo0IwQDAP\n"
    "BgNVHRMBAf8EBTADAQH/MA4GA1UdDwEB/wQEAwIBhjAdBgNVHQ4EFgQUTiJUIBiV\n"
    "5uNu5g/6+rkS7QYXjzkwDQYJKoZIhvcNAQELBQADggEBAGBnKJRvDkhj6zHd6mcY\n"
    "1Yl9PMWLSn/pvtsrF9+wX3N3KjITOYFnQoQj8kVnNeyIv/iPsGEMNKSuIEyExtv4\n"
    "NeF22d+mQrvHRAiGfzZ0JFrabA0UWTW98kndth/Jsw1HKj2ZL7tcu7XUIOGZX1NG\n"
    "Fdtom/DzMNU+MeKNhJ7jitralj41E6Vf8PlwUHBHQRFXGU7Aj64GxJUTFy8bJZ91\n"
    "8rGOmaFvE7FBcf6IKshPECBV1/MUReXgRPTqh5Uykw7+U0b6LJ3/iyK5S9kJRaTe\n"
    "pLiaWN0bfVKfjllDiIGknibVb63dDcY3fe0Dkhvld1927jyNxF1WW6LZZm6zNTfl\n"
    "MrY=\n"
    "-----END CERTIFICATE-----\n";
static const char *DEFAULT_BROKER_URI =
    "mqtts://z3af2919.ala.asia-southeast1.emqxsl.com:8883";

static char s_device_id[64] = "SEM_ESP32S3_01";
static char s_mqtt_user[64] = "";
static char s_mqtt_pass[64] = "";
static bool s_mqtt_started = false;

static void on_mqtt_state(bool connected, bool auth_failed) {
  if (connected) {
    ble_prov_set_status("MQTT_READY");
  } else if (auth_failed) {
    ble_prov_set_status("AUTH_FAIL");
  }
}

static void start_or_reload_mqtt_from_nvs(bool force_restart) {
  bool loaded = pstore_load_mqtt_creds(s_device_id, sizeof(s_device_id), s_mqtt_user,
                                       sizeof(s_mqtt_user), s_mqtt_pass, sizeof(s_mqtt_pass));
  if (!loaded || strlen(s_mqtt_user) == 0 || strlen(s_mqtt_pass) == 0) {
    ESP_LOGW(TAG, "MQTT NOT started for %s: username/password not saved in NVS yet", s_device_id);
    if (wifi_mgr_is_connected()) {
      ble_prov_set_status("MQTT_CREDS_MISSING");
    }
    return;
  }
  if (force_restart || !s_mqtt_started) {
    ESP_LOGI(TAG, "Starting/reloading MQTTS client for device=%s user=%s", s_device_id, s_mqtt_user);
    sem_mqtt_config_t mcfg = {
        .broker_uri = DEFAULT_BROKER_URI,
        .ca_cert_pem = strlen(DEFAULT_CA_PEM) > 0 ? DEFAULT_CA_PEM : NULL,
        .device_id = s_device_id,
        .mqtt_user = s_mqtt_user,
        .mqtt_pass = s_mqtt_pass,
        .firmware_version = SEM_FIRMWARE_VERSION,
        .on_state = on_mqtt_state,
    };
    sem_mqtt_start(&mcfg);
    s_mqtt_started = true;
  }
}

static void on_wifi_state(bool got_ip, bool conn_failed) {
  if (got_ip) {
    if (!s_mqtt_started) {
      ble_prov_set_status("WIFI_CONNECTED");
    }
    start_or_reload_mqtt_from_nvs(false);
  } else if (conn_failed) {
    ble_prov_set_status("WIFI_FAIL");
  }
}

static void ble_reprovision_task(void *arg) {
  (void)arg;
  // Allow NimBLE GATT write ACK to finish cleanly before resetting Wi-Fi/MQTT
  vTaskDelay(pdMS_TO_TICKS(200));
  s_mqtt_started = false;
  wifi_mgr_reconnect_with_nvs();
  vTaskDelete(NULL);
}

static void on_ble_provisioned(void) {
  xTaskCreate(ble_reprovision_task, "ble_reprov", 4096, NULL, 5, NULL);
}

static bool drain_offline_sample_cb(const offline_sample_t *s) {
  const char *ts_arg = s->timestamp_iso;
  if (strncmp(s->timestamp_iso, "1970", 4) == 0 && time(NULL) > 1700000000L) {
    ts_arg = NULL; // Use newly synced SNTP clock instead of 1970 epoch timestamp
  }
  bool ok = sem_mqtt_publish_telemetry(
      s_device_id, s->voltage_rms, s->current_rms, s->active_power_w,
      s->apparent_power_va, s->power_factor, s->frequency_hz, s->energy_kwh,
      s->wifi_rssi, s->seq, ts_arg, true);
  if (ok) {
    vTaskDelay(pdMS_TO_TICKS(50)); // Pace burst so EMQX broker ingests cleanly
  }
  return ok;
}

static float median_of_window(const float *buf, int count) {
  float tmp[CURR_FILTER_SIZE];
  for (int i = 0; i < count; i++) tmp[i] = buf[i];
  for (int i = 0; i < count - 1; i++) {
    for (int j = i + 1; j < count; j++) {
      if (tmp[i] > tmp[j]) {
        float t = tmp[i];
        tmp[i] = tmp[j];
        tmp[j] = t;
      }
    }
  }
  return tmp[count / 2];
}

static void measurement_task(void *arg) {
  (void)arg;
  sem_watchdog_add_current_task();

  sensor_scaling_t scaling;
  sensors_get_default_scaling(&scaling);

  calibration_params_t cal;
  calibration_load(&cal);

  zmpt101b_t zmpt_dev;
  zmpt101b_init(&zmpt_dev, (uint16_t)cal.nominal_frequency_hz,
                scaling.zmpt101b_v_per_adc_volt * cal.voltage_cal_factor);
  emon_current_t emon_dev;
  emon_current_init(&emon_dev,
                    (double)scaling.sct013_amps_per_volt * (double)cal.current_cal_factor);
  ESP_LOGI(TAG,
           "Sensors ready (ZMPT101B GPIO4 sens=%.1f Vzero=%.0fV | EmonLib GPIO5 ICAL=%.3f)",
           zmpt_dev.sensitivity, (double)ZMPT101B_V_ZERO_BELOW, emon_dev.ical);

  uint32_t seq = 0;
  int64_t last_publish_us = esp_timer_get_time();
  int64_t last_energy_us = last_publish_us;
  int64_t next_sample_us = last_publish_us;

  float i_med_ring[CURR_FILTER_SIZE] = {0};
  int i_med_idx = 0;
  int i_med_count = 0;
  float filtered_current = 0.0f;
  bool filter_started = false;
  int startup_count = 0;

  while (1) {
    // Autonomous local RTC relay scheduling continues every loop even when
    // offline
    relay_ctrl_tick_offline_schedules();

    if (!ads131m02_is_spi_healthy()) {
      sem_watchdog_log_error("ADC", "ESP32-S3 ADC1 driver not ready");
      led_ind_set_visual_state(LED_DEV_STATE_FAULT);
      sem_mqtt_publish_alert(s_device_id, "sensor_failure", 0.0f,
                             "ESP32-S3 ADC1 read fault");
      sem_watchdog_feed();
      vTaskDelay(pdMS_TO_TICKS(500));
      continue;
    }

    int64_t loop_now_us = esp_timer_get_time();
    if (loop_now_us < next_sample_us) {
      sem_watchdog_feed();
      vTaskDelay(pdMS_TO_TICKS(100));
      continue;
    }

    calibration_load(&cal);
    zmpt101b_set_sensitivity(&zmpt_dev,
                             scaling.zmpt101b_v_per_adc_volt * cal.voltage_cal_factor);
    emon_current_set_cal(&emon_dev,
                         (double)scaling.sct013_amps_per_volt * (double)cal.current_cal_factor);

    // Voltage measurement: ZMPT101B library (GPIO 4, 2 AC cycles, < 30V -> 0V)
    sem_watchdog_feed();
    double adc_v_rms_counts = 0.0;
    float measured_v =
        zmpt101b_get_rms_voltage(&zmpt_dev, VOLTAGE_LOOP_CYCLES, &adc_v_rms_counts);
    if (!isfinite(measured_v) || measured_v < ZMPT101B_V_ZERO_BELOW) {
      measured_v = 0.0f;
    }

    // Current measurement: EmonLib::calcIrms(1480) on GPIO 5 (ADC_COUNTS=1024, ICAL=23.202)
    sem_watchdog_feed();
    double raw_irms = emon_calc_irms(&emon_dev, EMON_SAMPLES);
    sem_watchdog_feed();

    // Ignore initial EmonLib DC-offset settling readings
    if (startup_count < 3) {
      startup_count++;
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }

    if (isfinite(raw_irms) && raw_irms >= 0.0 && raw_irms <= (double)CURR_MAX_AMPS) {
      i_med_ring[i_med_idx] = (float)raw_irms;
      i_med_idx = (i_med_idx + 1) % CURR_FILTER_SIZE;
      if (i_med_count < CURR_FILTER_SIZE) i_med_count++;

      if (i_med_count < CURR_FILTER_SIZE) {
        vTaskDelay(pdMS_TO_TICKS(20));
        continue;
      }

      float median_i = median_of_window(i_med_ring, i_med_count);
      if (median_i < CURR_ZERO_THRESHOLD_A) {
        median_i = 0.0f;
      }
      if (!filter_started) {
        filtered_current = median_i;
        filter_started = true;
      } else {
        filtered_current = (CURR_SMOOTHING_ALPHA * median_i) +
                           ((1.0f - CURR_SMOOTHING_ALPHA) * filtered_current);
      }
    }

    int64_t now_us = esp_timer_get_time();
    next_sample_us = ((now_us - next_sample_us) > 5000000LL)
                         ? (now_us + SAMPLE_INTERVAL_US)
                         : (next_sample_us + SAMPLE_INTERVAL_US);

    power_metrics_t m = {0};
    m.voltage_rms = measured_v;
    m.current_rms = filtered_current;
    m.frequency_hz = (m.voltage_rms >= ZMPT101B_V_ZERO_BELOW) ? cal.nominal_frequency_hz : 0.0f;
    m.active_power_w = m.voltage_rms * m.current_rms;
    m.apparent_power_va = m.active_power_w;
    m.power_factor = (m.voltage_rms >= ZMPT101B_V_ZERO_BELOW && m.current_rms > 0.0f) ? 1.0f : 0.0f;
    m.valid = sensors_check_plausible(m.voltage_rms, m.current_rms);

    double dt_sec = (double)(now_us - last_energy_us) / 1000000.0;
    last_energy_us = now_us;

    double total_kwh = energy_counter_get_kwh();
    if (m.valid) {
      total_kwh = energy_counter_integrate(m.active_power_w, dt_sec);
      // Blink external consumption LED proportionally to electrical energy
      // usage
      led_ind_on_power_sample(m.active_power_w, dt_sec);
      ESP_LOGI(TAG, "%.1f V | %.3f A | %.1f W | rawI=%.3fA (sens=%.1f, ICAL=%.3f)",
               m.voltage_rms, m.current_rms, m.active_power_w, raw_irms,
               zmpt_dev.sensitivity, emon_dev.ical);
    } else {
      ESP_LOGW(TAG, "Implausible reading discarded: V=%.2fV (adc_v_rms=%.1f) I=%.3fA",
               m.voltage_rms, adc_v_rms_counts, m.current_rms);
      sem_watchdog_log_error("MEAS",
                             "Implausible electrical metrics discarded");
    }

    int interval_s = sem_mqtt_get_interval_sec();
    bool mqtt_up = sem_mqtt_is_connected();
    bool immediate_first = (seq == 0 && mqtt_up);
    if (immediate_first || (now_us - last_publish_us) >= (int64_t)interval_s * 1000000LL) {
      last_publish_us = now_us;
      if (m.valid) {
        seq++;
        if (mqtt_up) {
          // Drain up to 25 buffered historical records when network returns
          if (offline_buffer_get_count() > 0) {
            int drained = offline_buffer_drain(drain_offline_sample_cb, 25);
            if (drained > 0) {
              sem_mqtt_publish_status("online", NULL, 0, SEM_FIRMWARE_VERSION);
            }
          }
          sem_mqtt_publish_telemetry(s_device_id, m.voltage_rms, m.current_rms,
                                     m.active_power_w, m.apparent_power_va,
                                     m.power_factor, m.frequency_hz, total_kwh,
                                     wifi_mgr_get_rssi(), seq, NULL, false);
          led_ind_set_visual_state(LED_DEV_STATE_ONLINE);
          ble_prov_set_status("MQTT_READY");
        } else if (offline_buffer_is_enabled()) {
          offline_sample_t off = {
              .voltage_rms = m.voltage_rms,
              .current_rms = m.current_rms,
              .active_power_w = m.active_power_w,
              .apparent_power_va = m.apparent_power_va,
              .power_factor = m.power_factor,
              .frequency_hz = m.frequency_hz,
              .energy_kwh = total_kwh,
              .wifi_rssi = wifi_mgr_get_rssi(),
              .seq = seq,
          };
          sem_mqtt_format_ist_iso8601(off.timestamp_iso,
                                      sizeof(off.timestamp_iso));
          offline_buffer_push(&off);
          led_ind_set_visual_state(LED_DEV_STATE_OFFLINE_BUFFER);
        }
      }
    }
    sem_watchdog_feed();
    vTaskDelay(pdMS_TO_TICKS(50));
  }
}

void app_main(void) {
  sem_watchdog_init();
  pstore_init();
  energy_counter_init();
  offline_buffer_init();
  relay_ctrl_init();
  led_ind_init();

  // Load provisioned device & MQTT credentials from NVS if present
  pstore_load_mqtt_creds(s_device_id, sizeof(s_device_id), s_mqtt_user,
                         sizeof(s_mqtt_user), s_mqtt_pass, sizeof(s_mqtt_pass));

  ads131m02_config_t adc_cfg = {
      .spi_host = SPI2_HOST,
      .pin_mosi = PIN_ADC_MOSI,
      .pin_miso = PIN_ADC_MISO,
      .pin_sclk = PIN_ADC_SCLK,
      .pin_cs = PIN_ADC_CS,
      .pin_drdy = PIN_ADC_DRDY,
      .pin_sync_reset = PIN_ADC_RESET,
      .spi_clock_hz = 4000000,
  };
  if (ads131m02_init(&adc_cfg) != ESP_OK) {
    sem_watchdog_log_error("INIT", "ADS131M02 init failed");
    led_ind_set_visual_state(LED_DEV_STATE_FAULT);
  }

  wifi_mgr_set_state_cb(on_wifi_state);
  wifi_mgr_init_and_connect();
  ble_prov_start(s_device_id, on_ble_provisioned);

  // Confirm OTA image valid now that NVS, sensors, relays, and network stack
  // initialized cleanly
  fota_manager_confirm_boot_image();

  ESP_LOGI(TAG,
           "Smart Energy Monitor ESP32-S3 booted (fw=%s, device=%s, "
           "lifetime_kwh=%.4f)",
           SEM_FIRMWARE_VERSION, s_device_id, energy_counter_get_kwh());

  xTaskCreatePinnedToCore(measurement_task, "sem_meas", 8192, NULL, 5, NULL, 1);
}
