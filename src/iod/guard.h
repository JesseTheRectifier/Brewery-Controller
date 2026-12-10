/* Refuse to drive outputs while Node-RED is running (ARCHITECTURE 9, belt and braces on top of
 * the systemd Conflicts= lines). */
#ifndef BREWERY_GUARD_H
#define BREWERY_GUARD_H

#include <stddef.h>

/* cmdline: a /proc/<pid>/cmdline image (NUL-separated args), len bytes. comm may be NULL. */
int guard_is_nodered(const char *comm, const char *cmdline, size_t len);
/* Scan proc_root (normally "/proc"). Returns the pid of a Node-RED process, 0 if none, -1 on error. */
long guard_find_nodered(const char *proc_root);

#endif
