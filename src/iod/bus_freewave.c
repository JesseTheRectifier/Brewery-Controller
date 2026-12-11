/* FreeWave bus thread (Modbus RTU on serial): coil writes + pulses, then the input poll chain
 * (AI blocks FC4, DI blocks FC2, coil read-back FC1). About once a second. */
#include "bclock.h"
#include "io.h"
#include "log.h"
#include "modbus.h"

#include <errno.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define PERIOD_MS 1000
#define REFRESH_MS 10000         /* re-send coil states even if unchanged */
#define FAILS_TO_DOWN 3

static void sleep_ms(int ms)
{
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

struct fw {
    struct bus_ctx *bx;
    const struct site_config *c;
    int fd;
    int fails;
    int written[CFG_MAX_COIL];      /* physical value last written, -1 = unknown */
    int64_t last_refresh;
    int64_t last_err_log;
};

static int tx(struct fw *f, int fc, int addr, int value, uint8_t *data, size_t *dl)
{
    int r = mb_transact(f->fd, f->c->fw.unit, fc, addr, value, f->c->fw.timeout_ms, data, dl);
    if (r == MB_OK) {
        f->fails = 0;
    } else {
        f->fails++;
        int64_t now = bclock_mono_ms();
        if (now - f->last_err_log > 10000) {
            log_warn("FreeWave fc%d @%d: error %d", fc, addr, r);
            f->last_err_log = now;
        }
        if (r == MB_EIO) {
            close(f->fd);
            f->fd = -1;
        }
    }
    return r;
}

static void write_coils(struct fw *f)
{
    const struct site_config *c = f->c;
    struct io_image *img = f->bx->img;
    int want[CFG_MAX_COIL], pulse[CFG_MAX_COIL];

    pthread_mutex_lock(&img->lock);
    memcpy(want, img->coil_want, sizeof want);
    memcpy(pulse, img->coil_pulse_ms, sizeof pulse);
    memset(img->coil_pulse_ms, 0, sizeof img->coil_pulse_ms);
    pthread_mutex_unlock(&img->lock);

    int64_t now = bclock_mono_ms();
    int refresh = now - f->last_refresh >= REFRESH_MS;
    if (refresh)
        f->last_refresh = now;

    for (int i = 0; i < c->fw.n_coil && f->fd >= 0; i++) {
        const struct cfg_coil *k = &c->fw.coil[i];
        int phys = want[i] ^ k->inverted;
        if (pulse[i] > 0) {
            /* Motorised valve nudge: on for pulse ms, then back to the wanted state. */
            if (tx(f, MB_WRITE_COIL, k->coil, !k->inverted, NULL, NULL) == MB_OK) {
                sleep_ms(pulse[i]);
                f->written[i] = -1;              /* force the write below */
            }
        }
        if (f->fd >= 0 && (refresh || f->written[i] != phys)) {
            if (tx(f, MB_WRITE_COIL, k->coil, phys, NULL, NULL) == MB_OK)
                f->written[i] = phys;
            else
                f->written[i] = -1;
        }
    }
}

static void poll_inputs(struct fw *f)
{
    const struct site_config *c = f->c;
    struct io_image *img = f->bx->img;
    uint8_t data[MB_MAX_ADU];
    size_t dl;

    /* Analog blocks: one FC4 read of 4 floats (8 registers) per distinct register. */
    for (int i = 0; i < c->fw.n_ai && f->fd >= 0; i++) {
        int dup = 0;
        for (int j = 0; j < i; j++)
            dup |= c->fw.ai[j].reg == c->fw.ai[i].reg;
        if (dup)
            continue;
        int ok = tx(f, MB_READ_INPUT, c->fw.ai[i].reg, 8, data, &dl) == MB_OK && dl == 16;
        int64_t t = bclock_mono_ms();
        pthread_mutex_lock(&img->lock);
        for (int j = i; j < c->fw.n_ai; j++) {
            const struct cfg_ai *a = &c->fw.ai[j];
            if (a->reg != c->fw.ai[i].reg)
                continue;
            if (!ok)
                continue;                       /* keep last value; it ages out via t_ms */
            double ma = mb_float(data, (a->channel - c->fw.first_channel) * 2, 1);
            img->ai_ma[j] = ma;
            img->ai[j].v = a->min + (ma - 4.0) / 16.0 * (a->max - a->min);
            img->ai[j].valid = ma >= 3.5 && ma <= 20.5;      /* outside: loop broken / fault */
            img->ai[j].t_ms = t;
        }
        pthread_mutex_unlock(&img->lock);
    }

    /* Digital blocks: FC2, 6 inputs per distinct register. */
    for (int i = 0; i < c->fw.n_di && f->fd >= 0; i++) {
        int dup = 0;
        for (int j = 0; j < i; j++)
            dup |= c->fw.di[j].reg == c->fw.di[i].reg;
        if (dup)
            continue;
        int ok = tx(f, MB_READ_DI, c->fw.di[i].reg, 6, data, &dl) == MB_OK && dl >= 1;
        int64_t t = bclock_mono_ms();
        pthread_mutex_lock(&img->lock);
        for (int j = i; j < c->fw.n_di; j++) {
            const struct cfg_di *d = &c->fw.di[j];
            if (d->reg != c->fw.di[i].reg)
                continue;
            if (ok) {                           /* on error keep last value (ages out) */
                img->di[j].valid = 1;
                img->di[j].v = mb_bit(data, d->channel - c->fw.first_channel) ^ d->inverted;
                img->di[j].t_ms = t;
            }
        }
        pthread_mutex_unlock(&img->lock);
    }

    /* Coil read-back: FC1 over runs of nearby coils (at most 16 apart). */
    int done[CFG_MAX_COIL] = { 0 };
    for (int i = 0; i < c->fw.n_coil && f->fd >= 0; i++) {
        if (done[i])
            continue;
        int lo = c->fw.coil[i].coil, hi = lo;
        for (int j = 0; j < c->fw.n_coil; j++) {
            int a = c->fw.coil[j].coil;
            if (!done[j] && a >= lo && a < lo + 16 && a > hi)
                hi = a;
        }
        int qty = hi - lo + 1;
        int ok = tx(f, MB_READ_COILS, lo, qty, data, &dl) == MB_OK;
        pthread_mutex_lock(&img->lock);
        for (int j = 0; j < c->fw.n_coil; j++) {
            int a = c->fw.coil[j].coil;
            if (done[j] || a < lo || a > hi)
                continue;
            done[j] = 1;
            img->coil_known[j] = ok;
            if (ok)
                img->coil_actual[j] = mb_bit(data, a - lo) ^ c->fw.coil[j].inverted;
        }
        pthread_mutex_unlock(&img->lock);
    }
}

void *freewave_thread(void *arg)
{
    struct fw f;
    memset(&f, 0, sizeof f);
    f.bx = arg;
    f.c = f.bx->cfg;
    f.fd = -1;
    for (int i = 0; i < CFG_MAX_COIL; i++)
        f.written[i] = -1;

    while (!atomic_load(f.bx->stop)) {
        int64_t start = bclock_mono_ms();
        if (f.fd < 0) {
            f.fd = mb_serial_open(f.c->fw.port, f.c->fw.baud);
            if (f.fd < 0) {
                if (start - f.last_err_log > 60000) {
                    log_err("open %s: %s", f.c->fw.port, strerror(errno));
                    f.last_err_log = start;
                }
                f.fails = FAILS_TO_DOWN;
            } else {
                log_info("FreeWave on %s at %d baud", f.c->fw.port, f.c->fw.baud);
                for (int i = 0; i < CFG_MAX_COIL; i++)
                    f.written[i] = -1;
            }
        }
        if (f.fd >= 0) {
            if (!f.bx->read_only)
                write_coils(&f);
            poll_inputs(&f);
        }
        int cycle = (int)(bclock_mono_ms() - start);
        pthread_mutex_lock(&f.bx->img->lock);
        f.bx->img->fw_ok = f.fails < FAILS_TO_DOWN;
        f.bx->img->fw_cycle_ms = cycle;
        pthread_mutex_unlock(&f.bx->img->lock);
        if (cycle < PERIOD_MS)
            sleep_ms(PERIOD_MS - cycle);
        else if (f.fd < 0)
            sleep_ms(PERIOD_MS);
    }
    if (f.fd >= 0)
        close(f.fd);
    return NULL;
}
