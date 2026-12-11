/* Coriolis bus thread: Micro Motion meters through the RTU-over-TCP gateway. 1 s.
 * Registers (0-based, as the legacy flows): 248-253 density / temp F / flow, 264 volume,
 * 244 status. Floats are word-swapped (low word first). */
#include "bclock.h"
#include "io.h"
#include "log.h"
#include "modbus.h"

#include <errno.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define PERIOD_MS 1000
#define GAP_MS 10

static void sleep_ms(int ms)
{
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

void *coriolis_thread(void *arg)
{
    struct bus_ctx *bx = arg;
    const struct site_config *c = bx->cfg;
    struct io_image *img = bx->img;
    int fd = -1;
    int64_t last_err_log = 0;

    while (!atomic_load(bx->stop)) {
        int64_t start = bclock_mono_ms();
        if (fd < 0) {
            fd = mb_tcp_connect(c->cor.host, c->cor.port, 2000);
            if (fd < 0 && start - last_err_log > 60000) {
                log_err("Coriolis gateway %s:%d unreachable", c->cor.host, c->cor.port);
                last_err_log = start;
            } else if (fd >= 0) {
                log_info("Coriolis gateway %s:%d connected", c->cor.host, c->cor.port);
            }
        }
        for (int m = 0; m < c->cor.n; m++) {
            uint8_t d1[MB_MAX_ADU], d2[MB_MAX_ADU], d3[MB_MAX_ADU];
            size_t l1 = 0, l2 = 0, l3 = 0;
            int unit = c->cor.m[m].unit, to = c->cor.timeout_ms;
            /* GAP_MS between requests, as Node-RED's commandDelay: the gateway's
             * serial side needs an idle gap between frames. */
            int r1 = fd >= 0 ? mb_transact(fd, unit, MB_READ_HOLDING, 248, 6, to, d1, &l1) : MB_EIO;
            if (r1 == MB_OK) sleep_ms(GAP_MS);
            int r2 = r1 == MB_OK ? mb_transact(fd, unit, MB_READ_HOLDING, 264, 2, to, d2, &l2) : r1;
            if (r2 == MB_OK) sleep_ms(GAP_MS);
            int r3 = r2 == MB_OK ? mb_transact(fd, unit, MB_READ_HOLDING, 244, 2, to, d3, &l3) : r2;
            sleep_ms(GAP_MS);
            int ok = r1 == MB_OK && r2 == MB_OK && r3 == MB_OK && l1 == 12 && l2 == 4 && l3 == 4;
            int64_t t = bclock_mono_ms();

            pthread_mutex_lock(&img->lock);
            struct io_meter *im = &img->meter[m];
            im->ok = ok;                          /* last poll; values age out via t_ms */
            im->polls++;
            if (!ok)
                im->errors++;
            if (ok) {
                im->density.valid = im->temp_f.valid = im->flow_gpm.valid = im->volume.valid = 1;
                im->density.v = mb_float(d1, 0, 0);
                im->temp_f.v = mb_float(d1, 2, 0);
                im->flow_gpm.v = mb_float(d1, 4, 0);
                im->volume.v = mb_float(d2, 0, 0);
                im->status = (uint32_t)mb_reg(d3, 0) << 16 | mb_reg(d3, 1);
                im->density.t_ms = im->temp_f.t_ms = im->flow_gpm.t_ms = im->volume.t_ms = t;
            }
            pthread_mutex_unlock(&img->lock);

            if (!ok && fd >= 0) {
                if (t - last_err_log > 10000) {
                    log_warn("%s (unit %d): modbus error %d/%d/%d", c->cor.m[m].name, unit, r1, r2, r3);
                    last_err_log = t;
                }
                if (r1 == MB_EIO || r2 == MB_EIO || r3 == MB_EIO) {
                    close(fd);
                    fd = -1;
                }
            }
        }
        int64_t left = PERIOD_MS - (bclock_mono_ms() - start);
        sleep_ms(left > 0 ? (int)left : (fd < 0 ? PERIOD_MS : 1));
    }
    if (fd >= 0)
        close(fd);
    return NULL;
}
