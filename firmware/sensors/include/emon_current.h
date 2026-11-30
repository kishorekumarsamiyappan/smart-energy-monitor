#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * ESP-IDF C port of EmonLib::calcIrms(1480) for SCT-013-000 (GPIO 5 / ADC1_CH4).
 * NOTE: On ESP32-S3 (Xtensa, non-ARM), Arduino EmonLib.h sets ADC_BITS=10 -> ADC_COUNTS=1024
 * even with analogReadResolution(12) (0..4095 raw counts). FIXED_CURRENT_CAL = 23.202 was
 * bench-calibrated with ADC_COUNTS = 1024; using 4096 reads 4x too low.
 */
#define EMON_ADC_COUNTS 1024
#define EMON_SUPPLY_VOLTS 3.3

typedef struct {
    double ical;
    double offset_i;
} emon_current_t;

void emon_current_init(emon_current_t *dev, double ical);
void emon_current_set_cal(emon_current_t *dev, double ical);
double emon_calc_irms(emon_current_t *dev, unsigned int num_samples);

#ifdef __cplusplus
}
#endif
