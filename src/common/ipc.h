/* brew-iod <-> brewd protocol: one Unix stream socket, newline-delimited JSON (ARCHITECTURE 3.5).
 *
 *   brewd -> iod   {"type":"hello","proto":1,"role":"brewd"}
 *                  {"type":"heartbeat","seq":N}                  every second (interlock S6)
 *                  {"type":"request",...}                        set outputs (phase 1/2)
 *   iod -> brewd   {"type":"hello","proto":1,"role":"brew-iod","mode":"hw|sim","read_only":bool}
 *                  {"type":"snapshot","seq":N,...}               every second
 *                  {"type":"event","event":"...",...}            interlocks, comms
 */
#ifndef BREWERY_IPC_H
#define BREWERY_IPC_H

#include "cJSON.h"

#define IPC_PROTO 1
#define IPC_DEFAULT_SOCKET "/run/brewery/iod.sock"
#define IPC_HEARTBEAT_PERIOD_MS 1000
#define IPC_HEARTBEAT_TIMEOUT_MS 5000   /* S6: no heartbeat for this long -> heaters off */
#define IPC_SNAPSHOT_PERIOD_MS 1000

/* Create a listening socket at path (a stale socket file is replaced). Non-blocking. -1 on error. */
int ipc_listen(const char *path);
/* Connect to path. The returned fd is non-blocking. -1 on error (errno set). */
int ipc_connect(const char *path);
/* Accept one pending connection on a listening fd; non-blocking. -1 if none/error. */
int ipc_accept(int listen_fd);
/* Send msg as one line. Messages are small, so a short write is treated as a dead peer. 0 / -1. */
int ipc_send(int fd, const cJSON *msg);
/* Type string of a parsed message, or "" if missing. */
const char *ipc_type(const cJSON *msg);

#endif
