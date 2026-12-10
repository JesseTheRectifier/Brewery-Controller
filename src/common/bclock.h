/* Clocks.
 *
 * bclock_mono_ms(): real monotonic time. Used for everything safety-related that must not speed
 *   up in simulation (heartbeats, comms timeouts).
 * bclock_now_ms(): "process time" = real time multiplied by the simulation scale (1 on hardware).
 *   Used by the plant model, PID loops, step timers and sequencer, so a brew day can run x60. */
#ifndef BREWERY_BCLOCK_H
#define BREWERY_BCLOCK_H

#include <stdint.h>

void bclock_init(double scale);
double bclock_scale(void);
int64_t bclock_mono_ms(void);
int64_t bclock_now_ms(void);

#endif
