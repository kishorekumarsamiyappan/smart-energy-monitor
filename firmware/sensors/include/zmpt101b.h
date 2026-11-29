#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * ESP-IDF C port of the Arduino ZMPT101B library (Abdurraziq/ZMPT101B)
 * for ESP32-S3 12-bit ADC1 (GPIO 4 / ADC1_CH3, ADC_SCALE = 4095.0, VREF = 3.3).
 */
#define ZMPT101B_DEFAULT_FREQUENCY_HZ 50U
#define ZMPT101B_DEFAULT_SENSITIVITY 500.0f
#define ZMPT101B_ADC_SCALE 4095.0
#define ZMPT101B_VREF 3.3
#define ZMPT101B_DEFAULT_NOISE_ADC 0.0f
#define ZMPT101B_V_ZERO_BELOW 30.0f

typedef struct {
    uint16_t frequency_hz;
    uint32_t period_us;
    float sensitivity;
    float noise_threshold_adc;
} zmpt101b_t;

void zmpt101b_init(zmpt101b_t *dev, uint16_t frequency_hz, float sensitivity);
void zmpt101b_set_sensitivity(zmpt101b_t *dev, float sensitivity);
int zmpt101b_get_zero_point(const zmpt101b_t *dev);
float zmpt101b_get_rms_voltage(const zmpt101b_t *dev, uint8_t loop_count, double *out_adc_rms);

#ifdef __cplusplus
}
#endif
