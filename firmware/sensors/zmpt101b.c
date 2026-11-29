#include "zmpt101b.h"
#include "ads131m02.h"
#include "esp_timer.h"
#include <math.h>
#include <stddef.h>

void zmpt101b_init(zmpt101b_t *dev, uint16_t frequency_hz, float sensitivity) {
    if (!dev) return;
    uint16_t freq = (frequency_hz >= 40U && frequency_hz <= 70U) ? frequency_hz : ZMPT101B_DEFAULT_FREQUENCY_HZ;
    dev->frequency_hz = freq;
    dev->period_us = (uint32_t)(1000000UL / freq);
    dev->sensitivity = (sensitivity > 0.0f) ? sensitivity : ZMPT101B_DEFAULT_SENSITIVITY;
    dev->noise_threshold_adc = ZMPT101B_DEFAULT_NOISE_ADC;
}

void zmpt101b_set_sensitivity(zmpt101b_t *dev, float sensitivity) {
    if (!dev || sensitivity <= 0.0f) return;
    dev->sensitivity = sensitivity;
}

int zmpt101b_get_zero_point(const zmpt101b_t *dev) {
    if (!dev || dev->period_us == 0U) return 0;

    uint64_t v_sum = 0;
    uint32_t measurements_count = 0;
    int64_t t_start = esp_timer_get_time();

    while ((uint64_t)(esp_timer_get_time() - t_start) < (uint64_t)dev->period_us) {
        int raw = 0;
        if (ads131m02_read_voltage_raw(&raw) == ESP_OK) {
            v_sum += (uint64_t)(raw >= 0 ? raw : 0);
            measurements_count++;
        }
    }

    if (measurements_count == 0U) return 0;
    return (int)(v_sum / measurements_count);
}

float zmpt101b_get_rms_voltage(const zmpt101b_t *dev, uint8_t loop_count, double *out_adc_rms) {
    if (!dev || dev->period_us == 0U) {
        if (out_adc_rms) *out_adc_rms = 0.0;
        return 0.0f;
    }
    uint8_t loops = (loop_count == 0U) ? 1U : loop_count;
    double reading_voltage = 0.0;
    double adc_rms_accum = 0.0;

    for (uint8_t i = 0; i < loops; i++) {
        int zero_point = zmpt101b_get_zero_point(dev);

        uint64_t v_sum = 0;
        uint32_t measurements_count = 0;
        int64_t t_start = esp_timer_get_time();

        while ((uint64_t)(esp_timer_get_time() - t_start) < (uint64_t)dev->period_us) {
            int raw = 0;
            if (ads131m02_read_voltage_raw(&raw) == ESP_OK) {
                int32_t v_now = (int32_t)raw - (int32_t)zero_point;
                v_sum += (uint64_t)((int64_t)v_now * (int64_t)v_now);
                measurements_count++;
            }
        }

        if (measurements_count > 0U) {
            double adc_rms = sqrt((double)v_sum / (double)measurements_count);
            adc_rms_accum += adc_rms;
            if (adc_rms > (double)dev->noise_threshold_adc) {
                reading_voltage += (adc_rms / ZMPT101B_ADC_SCALE) * ZMPT101B_VREF * (double)dev->sensitivity;
            }
        }
    }

    if (out_adc_rms) {
        *out_adc_rms = adc_rms_accum / (double)loops;
    }
    return (float)(reading_voltage / (double)loops);
}
