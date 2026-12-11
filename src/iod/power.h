/* Heater time-proportioning under a supply budget (ARCHITECTURE 3.6, interlock S9).
 *
 * Each heater gets one on-window per PWM cycle: on while (t - start) mod cycle < dur. Windows are
 * packed back to back across L "lanes" (L = elements that fit the budget at once, 2 for 11 kW of
 * 5.5 kW elements), wrapping from one lane to the next (McNaughton's rule). Since each window is at
 * most one cycle long, no more than L heaters are ever on together. When requests exceed the lanes'
 * capacity, heaters are granted in priority order. */
#ifndef BREWERY_POWER_H
#define BREWERY_POWER_H

#include <stdint.h>

struct pwr_slot {
    int start_ms;
    int dur_ms;        /* granted on-time per cycle, multiple of 10 ms */
    int limited;       /* granted less than requested because of the budget */
};

/* duty[]/watts[] indexed by heater id; order[] = ids by priority (highest first). */
void pwr_schedule(int n, const double *duty, const double *watts, const int *order,
                  double budget_w, int cycle_ms, struct pwr_slot *out);
int pwr_is_on(const struct pwr_slot *s, int cycle_ms, int t_in_cycle_ms);

/* Rolling average of switched-on power over a window (backstop for S9). 1 s buckets. */
#define PWR_MAX_BUCKETS 600
struct pwr_avg {
    double bucket_j[PWR_MAX_BUCKETS];
    int n_buckets;
    int cur;
    int64_t cur_start_ms;
    double sum_j;
};

void pwr_avg_init(struct pwr_avg *a, int window_s, int64_t now_ms);
/* Account `watts` switched on for the dt_ms just elapsed (ending at now_ms). */
void pwr_avg_add(struct pwr_avg *a, double watts, int dt_ms, int64_t now_ms);
double pwr_avg_watts(const struct pwr_avg *a);

#endif
