#include "bclock.h"

#include <time.h>

static double clk_scale = 1.0;
static int64_t clk_start;

int64_t bclock_mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void bclock_init(double scale)
{
    clk_scale = scale > 0 ? scale : 1.0;
    clk_start = bclock_mono_ms();
}

double bclock_scale(void)
{
    return clk_scale;
}

int64_t bclock_now_ms(void)
{
    return (int64_t)((double)(bclock_mono_ms() - clk_start) * clk_scale);
}
