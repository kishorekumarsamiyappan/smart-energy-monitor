#include "emon_current.h"
#include "ads131m02.h"
#include <math.h>
#include <stddef.h>

void emon_current_init(emon_current_t *dev, double ical) {
    if (!dev) return;
    dev->ical = (ical > 0.0) ? ical : 23.202;
    dev->offset_i = (double)(EMON_ADC_COUNTS >> 1);
}

void emon_current_set_cal(emon_current_t *dev, double ical) {
    if (!dev || ical <= 0.0) return;
    dev->ical = ical;
}

double emon_calc_irms(emon_current_t *dev, unsigned int num_samples) {
    if (!dev || num_samples == 0U) return 0.0;

    double sum_i = 0.0;
    unsigned int valid_samples = 0U;

    for (unsigned int n = 0U; n < num_samples; n++) {
        int raw = 0;
        if (ads131m02_read_current_raw(&raw) == ESP_OK) {
            double sample_i = (double)raw;
            dev->offset_i = dev->offset_i + ((sample_i - dev->offset_i) / 1024.0);
            double filtered_i = sample_i - dev->offset_i;
            sum_i += filtered_i * filtered_i;
            valid_samples++;
        }
    }

    if (valid_samples == 0U) return 0.0;
    double i_ratio = dev->ical * (EMON_SUPPLY_VOLTS / (double)EMON_ADC_COUNTS);
    return i_ratio * sqrt(sum_i / (double)valid_samples);
}
