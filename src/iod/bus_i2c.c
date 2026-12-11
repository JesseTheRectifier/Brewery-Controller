/* I2C bus thread: 8 thermistors on two TLA2024/ADS1115 ADCs + the MSP430 pulse counter. 1 s. */
#include "bclock.h"
#include "io.h"
#include "log.h"
#include "thermistor.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/i2c-dev.h>
#include <math.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define PERIOD_MS 1000
#define CONV_TIMEOUT_MS 50

static void sleep_ms(int ms)
{
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static int select_dev(int fd, int addr)
{
    return ioctl(fd, I2C_SLAVE, addr);
}

/* One single-shot conversion: OS | MUX single-ended | PGA | single-shot | DR | comparator off.
 * Same bits as getTemps.cpp. Returns 0 and the raw result, or -1. */
static int adc_convert(int fd, int addr, int ain, int pga, int16_t *raw)
{
    uint16_t cfg = (uint16_t)(0x8000 | (0x4 + ain) << 12 | pga << 9 | 0x0100 | 0x00A0 | 0x0003);
    uint8_t b[3] = { 0x01, (uint8_t)(cfg >> 8), (uint8_t)cfg };
    if (select_dev(fd, addr) < 0 || write(fd, b, 3) != 3)
        return -1;

    int64_t deadline = bclock_mono_ms() + CONV_TIMEOUT_MS;
    for (;;) {                                   /* wait for OS = 1 (conversion done) */
        sleep_ms(1);
        uint8_t r[2];
        b[0] = 0x01;
        if (write(fd, b, 1) != 1 || read(fd, r, 2) != 2)
            return -1;
        if (r[0] & 0x80)
            break;
        if (bclock_mono_ms() > deadline)
            return -1;
    }
    uint8_t r[2];
    b[0] = 0x00;
    if (write(fd, b, 1) != 1 || read(fd, r, 2) != 2)
        return -1;
    *raw = (int16_t)(r[0] << 8 | r[1]);
    return 0;
}

struct therm_state {
    int have_filtered;
    double filtered;
};

static void read_thermistor(int fd, const struct site_config *c, int i, struct io_image *img,
                            struct therm_state *ts)
{
    const struct cfg_therm *ch = &c->therm.ch[i];
    int16_t raw;
    const char *fault = "";
    double volts = 0, ohms = 0, f = NAN;

    int pga = 0;
    int ok = adc_convert(fd, ch->adc, ch->ain, 0, &raw) == 0;
    if (ok && (pga = therm_pick_pga(raw)) != 0)
        ok = adc_convert(fd, ch->adc, ch->ain, pga, &raw) == 0;

    if (!ok) {
        fault = "i2c";
    } else {
        volts = adc_raw_to_volts(raw, pga);
        ohms = therm_ohms(volts, c->therm.gain, c->therm.bias_ua);
        f = therm_beta_f(ohms, c->therm.r25_ohm, ch->beta);
        if (volts >= c->therm.saturation_v)
            fault = "open";                      /* op-amp saturated: open or very cold */
        else if (volts <= 0.001)
            fault = "short";
        else if (!(f >= c->therm.min_valid_f && f <= c->therm.max_valid_f))
            fault = "range";
    }

    int valid = fault[0] == '\0';
    if (valid) {
        /* Legacy exponential filter, once per second. */
        ts->filtered = ts->have_filtered ? ch->filter * f + (1 - ch->filter) * ts->filtered : f;
        ts->have_filtered = 1;
    } else if (ok) {
        ts->have_filtered = 0;                   /* restart the filter after a sensor fault */
    }

    pthread_mutex_lock(&img->lock);
    img->volts[i] = volts;
    img->ohms[i] = ohms;
    img->raw_f[i] = f;
    strcpy(img->temp_fault[i], fault);
    if (valid) {
        img->temp_f[i].v = ts->filtered + ch->offset_f;
        img->temp_f[i].t_ms = bclock_mono_ms();
        img->temp_f[i].valid = 1;
    } else if (ok) {
        img->temp_f[i].valid = 0;                /* the sensor itself is faulty */
    }                                            /* i2c error: last value ages out */
    pthread_mutex_unlock(&img->lock);
}

/* MSP430: always exactly 12 bytes in one read (SPEC 1.4). */
static void read_pulses(int fd, const struct site_config *c, struct io_image *img)
{
    uint8_t b[12];
    int ok = select_dev(fd, c->pulse.addr) == 0 && read(fd, b, 12) == 12;

    pthread_mutex_lock(&img->lock);
    img->pulse_valid = ok;
    if (ok) {
        for (int i = 0; i < 3; i++) {
            uint32_t v = (uint32_t)b[4 * i] << 24 | (uint32_t)b[4 * i + 1] << 16 |
                         (uint32_t)b[4 * i + 2] << 8 | b[4 * i + 3];
            if (img->pulse_t_ms && v < img->pulse_count[i])
                img->msp_resets++;               /* counters only go up: MSP restarted */
            img->pulse_count[i] = v;
        }
        img->pulse_t_ms = bclock_mono_ms();
    }
    pthread_mutex_unlock(&img->lock);
}

void *i2c_thread(void *arg)
{
    struct bus_ctx *bx = arg;
    const struct site_config *c = bx->cfg;
    struct therm_state ts[CFG_MAX_TH];
    memset(ts, 0, sizeof ts);
    int fd = -1;
    int64_t last_err_log = 0;

    while (!atomic_load(bx->stop)) {
        int64_t start = bclock_mono_ms();
        if (fd < 0) {
            fd = open(c->therm.bus, O_RDWR | O_CLOEXEC);
            if (fd < 0 && start - last_err_log > 60000) {
                log_err("open %s: %s", c->therm.bus, strerror(errno));
                last_err_log = start;
            }
        }
        if (fd >= 0) {
            for (int i = 0; i < c->therm.n; i++)
                read_thermistor(fd, c, i, bx->img, &ts[i]);
            if (c->pulse.n > 0)
                read_pulses(fd, c, bx->img);
        } else {
            pthread_mutex_lock(&bx->img->lock);
            for (int i = 0; i < c->therm.n; i++)       /* values age out via t_ms */
                strcpy(bx->img->temp_fault[i], "i2c");
            bx->img->pulse_valid = 0;
            pthread_mutex_unlock(&bx->img->lock);
        }
        int64_t left = PERIOD_MS - (bclock_mono_ms() - start);
        if (left > 0)
            sleep_ms((int)left);
    }
    if (fd >= 0)
        close(fd);
    return NULL;
}
