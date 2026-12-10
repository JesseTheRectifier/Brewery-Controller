/* brewd - control and data daemon (ARCHITECTURE 5).
 *
 * Skeleton (phase 0): connects to brew-iod, sends the 1 s heartbeat (interlock S6), receives
 * snapshots and events, reconnects when brew-iod restarts. Process image, PID loops, sequencer,
 * storage, MQTT and the HTTP/WebSocket API arrive in phases 2-3. */
#include "bclock.h"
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

#define RECONNECT_MS 1000

static volatile sig_atomic_t stop_requested;

static void on_signal(int sig)
{
    (void)sig;
    stop_requested = 1;
}

struct brewd {
    const char *socket_path;
    int verbose;
    int fd;
    struct linebuf rx;
    unsigned long hb_seq;
    unsigned long snapshots;
};

static void usage(FILE *f)
{
    fprintf(f,
        "usage: brewd [options]\n"
        "  --socket PATH       brew-iod control socket (default " IPC_DEFAULT_SOCKET ")\n"
        "  -v, --verbose       debug logging\n");
}

static int parse_opts(int argc, char **argv, struct brewd *b)
{
    static const struct option longopts[] = {
        { "socket", required_argument, NULL, 'S' },
        { "verbose", no_argument, NULL, 'v' },
        { "help", no_argument, NULL, 'h' },
        { NULL, 0, NULL, 0 },
    };
    b->socket_path = IPC_DEFAULT_SOCKET;
    int c;
    while ((c = getopt_long(argc, argv, "vh", longopts, NULL)) != -1) {
        switch (c) {
        case 'S': b->socket_path = optarg; break;
        case 'v': b->verbose = 1; break;
        case 'h': usage(stdout); exit(0);
        default: usage(stderr); return -1;
        }
    }
    if (optind < argc) {
        usage(stderr);
        return -1;
    }
    return 0;
}

static void disconnect(struct brewd *b, const char *why)
{
    if (b->fd < 0)
        return;
    log_warn("lost brew-iod (%s); reconnecting", why);
    close(b->fd);
    b->fd = -1;
}

static void send_msg(struct brewd *b, cJSON *m)
{
    if (b->fd >= 0 && ipc_send(b->fd, m) < 0)
        disconnect(b, "send failed");
    cJSON_Delete(m);
}

static void try_connect(struct brewd *b)
{
    b->fd = ipc_connect(b->socket_path);
    if (b->fd < 0) {
        log_debug("connect %s: %s", b->socket_path, strerror(errno));
        return;
    }
    linebuf_init(&b->rx);
    log_info("connected to brew-iod at %s", b->socket_path);

    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "type", "hello");
    cJSON_AddNumberToObject(m, "proto", IPC_PROTO);
    cJSON_AddStringToObject(m, "role", "brewd");
    send_msg(b, m);
}

static void send_heartbeat(struct brewd *b)
{
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "type", "heartbeat");
    cJSON_AddNumberToObject(m, "seq", (double)++b->hb_seq);
    send_msg(b, m);
}

static void handle_line(struct brewd *b, const char *line)
{
    cJSON *m = cJSON_Parse(line);
    if (!m) {
        log_warn("bad message from brew-iod: %.80s", line);
        return;
    }
    const char *type = ipc_type(m);
    if (strcmp(type, "snapshot") == 0) {
        b->snapshots++;
        log_debug("snapshot %lu", b->snapshots);
        /* Phase 2: update the process image. */
    } else if (strcmp(type, "hello") == 0) {
        const cJSON *mode = cJSON_GetObjectItemCaseSensitive(m, "mode");
        const cJSON *ro = cJSON_GetObjectItemCaseSensitive(m, "read_only");
        log_info("brew-iod mode %s%s", cJSON_IsString(mode) ? mode->valuestring : "?",
                 cJSON_IsTrue(ro) ? " (read-only)" : "");
    } else if (strcmp(type, "event") == 0) {
        const cJSON *ev = cJSON_GetObjectItemCaseSensitive(m, "event");
        const cJSON *d = cJSON_GetObjectItemCaseSensitive(m, "detail");
        log_warn("brew-iod event: %s %s", cJSON_IsString(ev) ? ev->valuestring : "?",
                 cJSON_IsString(d) ? d->valuestring : "");
    } else {
        log_warn("unknown message type '%s'", type);
    }
    cJSON_Delete(m);
}

static void read_iod(struct brewd *b)
{
    for (;;) {
        size_t avail;
        char *p = linebuf_space(&b->rx, &avail);
        ssize_t r = read(b->fd, p, avail);
        if (r > 0) {
            linebuf_commit(&b->rx, (size_t)r);
            char *line;
            while (b->fd >= 0 && (line = linebuf_next(&b->rx)))
                handle_line(b, line);
            if (b->fd < 0)
                return;
            continue;
        }
        if (r == 0)
            disconnect(b, "closed");
        else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
            disconnect(b, strerror(errno));
        return;
    }
}

int main(int argc, char **argv)
{
    struct brewd b;
    memset(&b, 0, sizeof b);
    b.fd = -1;

    if (parse_opts(argc, argv, &b) < 0)
        return 2;
    log_init("brewd", b.verbose ? BLOG_DEBUG : BLOG_INFO);
    bclock_init(1.0);

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    log_info("started");
    int64_t next_hb = bclock_mono_ms();
    int64_t next_connect = next_hb;

    while (!stop_requested) {
        int64_t now = bclock_mono_ms();
        if (b.fd < 0 && now >= next_connect) {
            try_connect(&b);
            next_connect = now + RECONNECT_MS;
            next_hb = now;
        }
        if (b.fd >= 0 && now >= next_hb) {
            send_heartbeat(&b);
            next_hb = now + IPC_HEARTBEAT_PERIOD_MS;
        }

        int64_t wake = b.fd >= 0 ? next_hb : next_connect;
        int timeout = wake > now ? (int)(wake - now) : 0;
        struct pollfd pf = { .fd = b.fd, .events = POLLIN };
        if (poll(&pf, 1, timeout) < 0 && errno != EINTR) {
            log_err("poll: %s", strerror(errno));
            break;
        }
        if (b.fd >= 0 && (pf.revents & (POLLIN | POLLHUP | POLLERR)))
            read_iod(&b);
    }

    if (b.fd >= 0)
        close(b.fd);
    log_info("stopped");
    return 0;
}
