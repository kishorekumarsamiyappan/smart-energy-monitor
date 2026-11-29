#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Hardware Analog Front-End Scaling:
 * - Voltage: ZMPT101B library (GPIO 4 / ADC1_CH3, DEFAULT_SENSITIVITY = 500.0)
 * - Current: SCT-013-000 (100 A / 50 mA) + 22 Ohm external burden via EmonLib (GPIO 5 / ADC1_CH4, ICAL = 23.202)
 */
typedef struct {
    float zmpt101b_v_per_adc_volt; // ZMPT101B sensitivity (500.0 default)
    float sct013_amps_per_volt;    // EmonLib ICAL for SCT-013-000 (23.202)
} sensor_scaling_t;

void sensors_get_default_scaling(sensor_scaling_t *out);
float sensors_adc_to_mains_voltage(float adc_ch0_volts, float v_scale, float v_cal_factor);
float sensors_adc_to_mains_current(float adc_ch1_volts, float i_scale, float i_cal_factor);
bool sensors_check_plausible(float v_rms, float i_rms);

#ifdef __cplusplus
}
#endif
