/* brew-iod - I/O and safety daemon (ARCHITECTURE 3).
 *
 * Skeleton (phase 0): socket server for brewd, 1 s snapshots, and the brewd heartbeat watchdog
 * (interlock S6). Hardware drivers, the other interlocks and the plant model arrive in phase 1. */
#include "bclock.h"
#include "guard.h"
#include "ipc.h"
#include "linebuf.h"
#include "log.h"

#include <errno.h>
#include <getopt.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define TICK_MS 100      /* interlock evaluation period (ARCHITECTURE 3.3) */

static volatile sig_atomic_t stop_requested;

static void on_signal(int sig)
{
    (void)sig;
    stop_requested = 1;
}

struct opts {
    const char *socket_path;
    int sim;
    int read_only;
    int outputs_off;
    double time_scale;
    int verbose;
};

struct client {
    int fd;
    struct linebuf rx;
    int64_t last_heartbeat;  /* bclock_mono_ms, 0 = never */
};

struct iod {
    struct opts o;
    int listen_fd;
    struct client c;
    int heartbeat_ok;
    unsigned long snap_seq;
};

static void usage(FILE *f)
{
    fprintf(f,
        "usage: brew-iod [options]\n"
        "  --sim               simulated plant instead of hardware\n"
        "  --time-scale X      simulation speed-up (with --sim), default 1\n"
        "  --read-only         read inputs only, never drive outputs (bring-up beside Node-RED)\n"
        "  --socket PATH       control socket (default " IPC_DEFAULT_SOCKET ")\n"
        "  --outputs-off       drive every output off and exit (used by brewery-mode)\n"
        "  -v, --verbose       debug logging\n");
}

static int parse_opts(int argc, char **argv, struct opts *o)
{
    static const struct option longopts[] = {
        { "sim", no_argument, NULL, 's' },
        { "time-scale", required_argument, NULL, 't' },
        { "read-only", no_argument, NULL, 'r' },
        { "socket", required_argument, NULL, 'S' },
        { "outputs-off", no_argument, NULL, 'o' },
        { "verbose", no_argument, NULL, 'v' },
        { "help", no_argument, NULL, 'h' },
        { NULL, 0, NULL, 0 },
    };
    memset(o, 0, sizeof *o);
    o->socket_path = IPC_DEFAULT_SOCKET;
    o->time_scale = 1.0;

    int c;
    while ((c = getopt_long(argc, argv, "vh", longopts, NULL)) != -1) {
        switch (c) {
        case 's': o->sim = 1; break;
        case 't': o->time_scale = atof(optarg); break;
        case 'r': o->read_only = 1; break;
        case 'S': o->socket_path = optarg; break;
        case 'o': o->outputs_off = 1; break;
        case 'v': o->verbose = 1; break;
        case 'h': usage(stdout); exit(0);
        default: usage(stderr); return -1;
        }
    }
    if (optind < argc || o->time_scale <= 0 || (o->time_scale != 1.0 && !o->sim)) {
        usage(stderr);
        return -1;
    }
    return 0;
}

/* Phase 1: drive GPIO OUT1-5 low and every FreeWave coil off. */
static void heaters_force_off(const char *why)
{
    log_warn("heaters forced off: %s", why);
}

static void drop_client(struct iod *s, const char *why)
{
    if (s->c.fd < 0)
        return;
    log_info("brewd disconnected (%s)", why);
    close(s->c.fd);
    s->c.fd = -1;
}

static void send_or_drop(struct iod *s, cJSON *msg)
{
    if (s->c.fd >= 0 && ipc_send(s->c.fd, msg) < 0)
        drop_client(s, "send failed");
    cJSON_Delete(msg);
}

static void send_hello(struct iod *s)
{
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "type", "hello");
    cJSON_AddNumberToObject(m, "proto", IPC_PROTO);
    cJSON_AddStringToObject(m, "role", "brew-iod");
    cJSON_AddStringToObject(m, "mode", s->o.sim ? "sim" : "hw");
    cJSON_AddBoolToObject(m, "read_only", s->o.read_only);
    cJSON_AddNumberToObject(m, "time_scale", bclock_scale());
    send_or_drop(s, m);
}

static void send_snapshot(struct iod *s)
{
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "type", "snapshot");
    cJSON_AddNumberToObject(m, "seq", (double)++s->snap_seq);
    cJSON_AddNumberToObject(m, "t_ms", (double)bclock_now_ms());
    cJSON_AddBoolToObject(m, "heartbeat_ok", s->heartbeat_ok);
    /* Phase 1: temperatures, flows, counters, DI, output states, interlock flags. */
    send_or_drop(s, m);
}

static void send_event(struct iod *s, const char *event, const char *detail)
{
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "type", "event");
    cJSON_AddStringToObject(m, "event", event);
    if (detail)
        cJSON_AddStringToObject(m, "detail", detail);
    send_or_drop(s, m);
}

static void handle_line(struct iod *s, const char *line)
{
    cJSON *m = cJSON_Parse(line);
    if (!m) {
        log_warn("bad message from brewd: %.80s", line);
        return;
    }
    const char *type = ipc_type(m);
    if (strcmp(type, "heartbeat") == 0) {
        s->c.last_heartbeat = bclock_mono_ms();
    } else if (strcmp(type, "hello") == 0) {
        const cJSON *p = cJSON_GetObjectItemCaseSensitive(m, "proto");
        if (!cJSON_IsNumber(p) || p->valueint != IPC_PROTO) {
            log_err("brewd speaks a different protocol version");
            drop_client(s, "protocol mismatch");
        } else {
            log_info("brewd connected");
        }
    } else if (strcmp(type, "request") == 0) {
        log_debug("request ignored (outputs arrive in phase 1)");
    } else {
        log_warn("unknown message type '%s'", type);
    }
    cJSON_Delete(m);
}

static void read_client(struct iod *s)
{
    for (;;) {
        size_t avail;
        char *p = linebuf_space(&s->c.rx, &avail);
        ssize_t r = read(s->c.fd, p, avail);
        if (r > 0) {
            linebuf_commit(&s->c.rx, (size_t)r);
            char *line;
            while (s->c.fd >= 0 && (line = linebuf_next(&s->c.rx)))
                handle_line(s, line);
            if (s->c.fd < 0)
                return;
            continue;
        }
        if (r == 0)
            drop_client(s, "closed");
        else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
            drop_client(s, strerror(errno));
        return;
    }
}

static void accept_client(struct iod *s)
{
    int fd = ipc_accept(s->listen_fd);
    if (fd < 0)
        return;
    if (s->c.fd >= 0) {          /* exactly one brewd */
        log_warn("second control connection refused");
        close(fd);
        return;
    }
    s->c.fd = fd;
    s->c.last_heartbeat = 0;
    linebuf_init(&s->c.rx);
    send_hello(s);
}

/* Interlock S6: heaters need a brewd heartbeat within IPC_HEARTBEAT_TIMEOUT_MS. */
static void check_heartbeat(struct iod *s, int64_t now)
{
    int ok = s->c.fd >= 0 && s->c.last_heartbeat != 0 &&
             now - s->c.last_heartbeat < IPC_HEARTBEAT_TIMEOUT_MS;
    if (ok == s->heartbeat_ok)
        return;
    s->heartbeat_ok = ok;
    if (ok) {
        log_info("S6 brewd heartbeat ok");
    } else {
        log_warn("S6 brewd heartbeat lost");
        heaters_force_off("S6 brewd heartbeat lost");
        send_event(s, "interlock", "S6 heartbeat lost");
    }
}

int main(int argc, char **argv)
{
    struct iod s;
    memset(&s, 0, sizeof s);
    s.c.fd = -1;

    if (parse_opts(argc, argv, &s.o) < 0)
        return 2;
    log_init("brew-iod", s.o.verbose ? BLOG_DEBUG : BLOG_INFO);
    bclock_init(s.o.time_scale);

    if (s.o.outputs_off) {
        log_err("--outputs-off is not implemented yet (phase 1)");
        return 2;
    }

    if (!s.o.sim && !s.o.read_only) {
        long pid = guard_find_nodered("/proc");
        if (pid > 0) {
            log_err("Node-RED is running (pid %ld); refusing to drive outputs. "
                    "Use 'brewery-mode new' to switch systems.", pid);
            return 1;
        }
        if (pid < 0)
            log_warn("could not scan /proc for Node-RED");
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    s.listen_fd = ipc_listen(s.o.socket_path);
    if (s.listen_fd < 0) {
        log_err("cannot listen on %s: %s", s.o.socket_path, strerror(errno));
        return 1;
    }
    log_info("started (%s%s, time x%g), socket %s", s.o.sim ? "sim" : "hardware",
             s.o.read_only ? ", read-only" : "", bclock_scale(), s.o.socket_path);

    int64_t next_tick = bclock_mono_ms();
    int64_t next_snap = next_tick + IPC_SNAPSHOT_PERIOD_MS;

    while (!stop_requested) {
        int64_t now = bclock_mono_ms();
        int timeout = next_tick > now ? (int)(next_tick - now) : 0;

        struct pollfd pf[2] = {
            { .fd = s.listen_fd, .events = POLLIN },
            { .fd = s.c.fd, .events = POLLIN },   /* fd -1 is ignored by poll */
        };
        if (poll(pf, 2, timeout) < 0 && errno != EINTR) {
            log_err("poll: %s", strerror(errno));
            break;
        }
        if (pf[0].revents & POLLIN)
            accept_client(&s);
        if (s.c.fd >= 0 && pf[1].fd == s.c.fd && (pf[1].revents & (POLLIN | POLLHUP | POLLERR)))
            read_client(&s);

        now = bclock_mono_ms();
        if (now >= next_tick) {
            next_tick += TICK_MS;
            if (next_tick <= now)          /* fell behind: don't burst */
                next_tick = now + TICK_MS;
            check_heartbeat(&s, now);
            /* Phase 1: poll drivers, evaluate interlocks S1-S10, update heater PWM. */
        }
        if (now >= next_snap) {
            next_snap = now + IPC_SNAPSHOT_PERIOD_MS;
            if (s.c.fd >= 0)
                send_snapshot(&s);
        }
    }

    heaters_force_off("shutting down");
    drop_client(&s, "shutting down");
    close(s.listen_fd);
    unlink(s.o.socket_path);
    log_info("stopped");
    return 0;
}
