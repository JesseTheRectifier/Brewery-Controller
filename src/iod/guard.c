#include "guard.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int arg_is_nodered(const char *arg)
{
    const char *base = strrchr(arg, '/');
    base = base ? base + 1 : arg;
    return strcmp(base, "node-red") == 0 || strcmp(base, "node-red-pi") == 0 ||
           strstr(arg, "/node-red/red.js") != NULL;
}

int guard_is_nodered(const char *comm, const char *cmdline, size_t len)
{
    if (comm && strcmp(comm, "node-red") == 0)    /* Node-RED sets process.title */
        return 1;
    size_t i = 0;
    while (i < len) {
        const char *arg = cmdline + i;
        size_t n = strnlen(arg, len - i);
        if (n > 0 && n < len - i && arg_is_nodered(arg))  /* NUL-terminated within len */
            return 1;
        i += n + 1;
    }
    return 0;
}

static size_t read_file(const char *path, char *buf, size_t cap)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    size_t n = fread(buf, 1, cap - 1, f);
    fclose(f);
    buf[n] = '\0';
    return n;
}

long guard_find_nodered(const char *proc_root)
{
    DIR *d = opendir(proc_root);
    if (!d)
        return -1;

    long found = 0;
    struct dirent *de;
    while (!found && (de = readdir(d)) != NULL) {
        if (!isdigit((unsigned char)de->d_name[0]))
            continue;
        char path[512], comm[64], cmd[4096];
        snprintf(path, sizeof path, "%s/%s/comm", proc_root, de->d_name);
        size_t cn = read_file(path, comm, sizeof comm);
        if (cn > 0 && comm[cn - 1] == '\n')
            comm[cn - 1] = '\0';
        snprintf(path, sizeof path, "%s/%s/cmdline", proc_root, de->d_name);
        size_t n = read_file(path, cmd, sizeof cmd);
        if (guard_is_nodered(cn ? comm : NULL, cmd, n + (n > 0)))  /* include final NUL */
            found = strtol(de->d_name, NULL, 10);
    }
    closedir(d);
    return found;
}
