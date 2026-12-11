#include "io.h"

#include "log.h"
#include "modbus.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

void io_image_init(struct io_image *img, const struct site_config *cfg)
{
    memset(img, 0, sizeof *img);
    pthread_mutex_init(&img->lock, NULL);
    /* Physical 0 on every coil at start (ARCHITECTURE 4.1); inverted coils are logically on. */
    for (int i = 0; i < cfg->fw.n_coil; i++)
        img->coil_want[i] = cfg->fw.coil[i].inverted;
}

static int write_file(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    ssize_t n = write(fd, text, strlen(text));
    int e = errno;
    close(fd);
    errno = e;
    return n == (ssize_t)strlen(text) ? 0 : -1;
}

int gpio_open_out(int line)
{
    char path[64], num[16];
    snprintf(path, sizeof path, "/sys/class/gpio/gpio%d/direction", line);
    if (access(path, F_OK) != 0) {
        snprintf(num, sizeof num, "%d", line);
        if (write_file("/sys/class/gpio/export", num) < 0 && errno != EBUSY)
            return -1;
    }
    /* udev may take a moment to make the new files writable */
    for (int i = 0; i < 50 && write_file(path, "low") < 0; i++) {
        struct timespec ts = { 0, 20 * 1000000L };
        nanosleep(&ts, NULL);
        if (i == 49)
            return -1;
    }
    /* "low" = output, driven low, with no glitch high */
    snprintf(path, sizeof path, "/sys/class/gpio/gpio%d/value", line);
    return open(path, O_WRONLY | O_CLOEXEC);
}

int gpio_write(int fd, int on)
{
    return pwrite(fd, on ? "1" : "0", 1, 0) == 1 ? 0 : -1;
}

int outputs_all_off(const struct site_config *cfg)
{
    int rc = 0;
    for (int i = 0; i < cfg->n_out; i++) {
        int fd = gpio_open_out(cfg->out[i].gpio);
        if (fd < 0 || gpio_write(fd, 0) < 0) {
            log_err("%s (gpio %d): %s", cfg->out[i].name, cfg->out[i].gpio, strerror(errno));
            rc = -1;
        } else {
            log_info("%s off", cfg->out[i].name);
        }
        if (fd >= 0)
            close(fd);
    }

    if (cfg->fw.n_coil > 0) {
        int fd = mb_serial_open(cfg->fw.port, cfg->fw.baud);
        if (fd < 0) {
            log_err("FreeWave %s: %s", cfg->fw.port, strerror(errno));
            return -1;
        }
        for (int i = 0; i < cfg->fw.n_coil; i++) {
            int r = mb_transact(fd, cfg->fw.unit, MB_WRITE_COIL, cfg->fw.coil[i].coil, 0,
                                cfg->fw.timeout_ms, NULL, NULL);
            if (r != MB_OK) {
                log_err("coil %d (%s): modbus error %d", cfg->fw.coil[i].coil, cfg->fw.coil[i].role, r);
                rc = -1;
            }
        }
        close(fd);
        if (rc == 0)
            log_info("%d FreeWave coils written 0", cfg->fw.n_coil);
    }
    return rc;
}
