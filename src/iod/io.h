/* The shared input/output image of brew-iod. Bus threads (or the simulator) fill the inputs; the
 * main thread reads them, runs the interlocks and PWM, and sets the FreeWave coil commands.
 * Everything here is protected by `lock`; hold it only to copy values in or out. */
#ifndef BREWERY_IO_H
#define BREWERY_IO_H

#include "config.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

struct io_reading {
    double v;
    int valid;
    int64_t t_ms;           /* bclock_mono_ms when read; 0 = never */
};

struct io_meter {
    struct io_reading density, temp_f, flow_gpm, volume;
    uint32_t status;
    int ok;                 /* last poll succeeded */
    unsigned polls, errors; /* since start */
};

struct io_image {
    pthread_mutex_t lock;

    /* PCB thermistors */
    struct io_reading temp_f[CFG_MAX_TH];   /* filtered + offset; what everything uses */
    double raw_f[CFG_MAX_TH], ohms[CFG_MAX_TH], volts[CFG_MAX_TH];
    char temp_fault[CFG_MAX_TH][8];         /* "", "open", "short", "range", "i2c" */

    /* MSP430 pulse counters (raw, since MSP power-up) */
    uint32_t pulse_count[CFG_MAX_PULSE];
    int64_t pulse_t_ms;
    int pulse_valid;
    unsigned msp_resets;

    /* FreeWave */
    struct io_reading ai[CFG_MAX_AI];       /* scaled engineering units */
    double ai_ma[CFG_MAX_AI];
    struct io_reading di[CFG_MAX_DI];       /* after inversion: 1 = active */
    int coil_want[CFG_MAX_COIL];            /* logical (1 = on/open), set by main */
    int coil_pulse_ms[CFG_MAX_COIL];        /* pending pulse, taken by the bus thread */
    int coil_actual[CFG_MAX_COIL];          /* logical, from read-back */
    int coil_known[CFG_MAX_COIL];
    int fw_ok;
    int fw_cycle_ms;

    /* Coriolis meters */
    struct io_meter meter[CFG_MAX_METER];

    /* Heater power actually applied, for the simulator (fraction of the cycle) */
    double heater_applied[HTR_N];
    int still_mode;

    /* Simulator-only: brewd-relayed still sensor arrives via main, not here */
    unsigned bus_errors;
};

struct bus_ctx {
    const struct site_config *cfg;
    struct io_image *img;
    atomic_int *stop;
    int read_only;
    double time_scale;        /* sim */
};

void io_image_init(struct io_image *img, const struct site_config *cfg);

/* Bus threads (hardware). Each runs until *stop. */
void *i2c_thread(void *arg);
void *freewave_thread(void *arg);
void *coriolis_thread(void *arg);
/* Simulated plant instead of all three. */
void *sim_thread(void *arg);

/* Simulator fault injection (JSON command from the control socket). 0 / -1 with a message. */
struct cJSON;
int sim_command(const struct cJSON *msg, char *err, unsigned errlen);

/* Drive every GPIO output low and every FreeWave coil to its off state, then return. */
int outputs_all_off(const struct site_config *cfg);

/* GPIO (sysfs) */
int gpio_open_out(int line);             /* exports, sets direction low, returns value fd */
int gpio_write(int fd, int on);

#endif
