#include "thermistor.h"

#include <math.h>

const double adc_fsr_volts[6] = { 6.144, 4.096, 2.048, 1.024, 0.512, 0.256 };

int therm_pick_pga(int16_t raw)
{
    /* Same thresholds as getTemps.cpp: the highest gain whose range still holds the value. */
    if (raw < 1297)  return 5;   /* < 0.243 V  -> +-0.256 V */
    if (raw < 2594)  return 4;   /* -> +-0.512 V */
    if (raw < 5188)  return 3;   /* -> +-1.024 V */
    if (raw < 10376) return 2;   /* -> +-2.048 V */
    if (raw < 20752) return 1;   /* -> +-4.096 V */
    return 0;
}

double adc_raw_to_volts(int16_t raw, int pga)
{
    return (double)raw * adc_fsr_volts[pga] / 32768.0;
}

double therm_ohms(double volts, double gain, double bias_ua)
{
    return volts / gain / (bias_ua * 1e-6);
}

double therm_beta_f(double ohms, double r25, double beta)
{
    if (ohms <= 0)
        return NAN;
    double kelvin = 1.0 / (1.0 / 298.15 + log(ohms / r25) / beta);
    return (kelvin - 273.15) * 9.0 / 5.0 + 32.0;
}

double therm_beta_ohms(double deg_f, double r25, double beta)
{
    double kelvin = (deg_f - 32.0) * 5.0 / 9.0 + 273.15;
    return r25 * exp(beta * (1.0 / kelvin - 1.0 / 298.15));
}
