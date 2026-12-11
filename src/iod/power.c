#include "power.h"

#include <math.h>
#include <string.h>

void pwr_schedule(int n, const double *duty, const double *watts, const int *order,
                  double budget_w, int cycle_ms, struct pwr_slot *out)
{
    memset(out, 0, sizeof *out * (size_t)n);

    double max_w = 0;
    for (int i = 0; i < n; i++)
        if (duty[i] > 0 && watts[i] <= budget_w && watts[i] > max_w)
            max_w = watts[i];
    if (max_w <= 0)
        return;
    int lanes = (int)floor(budget_w / max_w + 1e-9);
    int capacity = lanes * cycle_ms;
    int pos = 0;

    for (int k = 0; k < n; k++) {
        int h = order[k];
        double d = duty[h] < 0 ? 0 : duty[h] > 1 ? 1 : duty[h];
        int want = (int)lround(d * cycle_ms / 10.0) * 10;
        if (want <= 0)
            continue;
        int grant = want;
        if (watts[h] > budget_w || lanes == 0)
            grant = 0;                       /* this element can never fit */
        else if (grant > capacity - pos)
            grant = (capacity - pos) / 10 * 10;
        out[h].limited = grant < want;
        out[h].dur_ms = grant;
        out[h].start_ms = pos % cycle_ms;
        pos += grant;
    }
}

int pwr_is_on(const struct pwr_slot *s, int cycle_ms, int t)
{
    if (s->dur_ms <= 0)
        return 0;
    int rel = t - s->start_ms;
    if (rel < 0)
        rel += cycle_ms;
    return rel < s->dur_ms;
}

void pwr_avg_init(struct pwr_avg *a, int window_s, int64_t now_ms)
{
    memset(a, 0, sizeof *a);
    a->n_buckets = window_s < 1 ? 1 : window_s > PWR_MAX_BUCKETS ? PWR_MAX_BUCKETS : window_s;
    a->cur_start_ms = now_ms;
}

void pwr_avg_add(struct pwr_avg *a, double watts, int dt_ms, int64_t now_ms)
{
    /* Advance to the bucket containing now, zeroing the ones we pass. */
    while (now_ms - a->cur_start_ms >= 1000) {
        a->cur = (a->cur + 1) % a->n_buckets;
        a->sum_j -= a->bucket_j[a->cur];
        a->bucket_j[a->cur] = 0;
        a->cur_start_ms += 1000;
        if (now_ms - a->cur_start_ms > 1000L * a->n_buckets) {   /* long gap: reset */
            memset(a->bucket_j, 0, sizeof a->bucket_j);
            a->sum_j = 0;
            a->cur_start_ms = now_ms;
        }
    }
    double j = watts * dt_ms / 1000.0;
    a->bucket_j[a->cur] += j;
    a->sum_j += j;
}

double pwr_avg_watts(const struct pwr_avg *a)
{
    return a->sum_j / a->n_buckets;
}
