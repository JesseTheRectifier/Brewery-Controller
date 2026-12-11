/* Thermistor maths, ported from legacy getTemps.cpp + the Node-RED "Apply calibration" node.
 * Circuit: LM334 bias current through the thermistor, op-amp gain, ADC (TLA2024/ADS1115 style). */
#ifndef BREWERY_THERMISTOR_H
#define BREWERY_THERMISTOR_H

#include <stdint.h>

/* ADS1x15 / TLA2024 full-scale ranges, index = PGA field value (config bits 11:9). */
extern const double adc_fsr_volts[6];

/* Legacy auto-range: given the raw result measured at +-6.144 V, the PGA index to re-measure at
 * (0 = keep the 6.144 V reading). */
int therm_pick_pga(int16_t raw_at_6v144);
/* Raw 16-bit result -> volts for a PGA index. */
double adc_raw_to_volts(int16_t raw, int pga);
/* Volts at the ADC -> thermistor ohms. */
double therm_ohms(double volts, double gain, double bias_ua);
/* Beta equation, ohms -> deg F (legacy: r25 10 k, beta 3950). */
double therm_beta_f(double ohms, double r25, double beta);
/* Inverse, for the simulator: deg F -> ohms. */
double therm_beta_ohms(double deg_f, double r25, double beta);

#endif
