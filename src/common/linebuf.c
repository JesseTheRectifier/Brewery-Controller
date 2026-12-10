#include "linebuf.h"

#include <string.h>

void linebuf_init(struct linebuf *lb)
{
    lb->start = lb->len = 0;
    lb->discarding = 0;
    lb->overflows = 0;
}

char *linebuf_space(struct linebuf *lb, size_t *avail)
{
    if (lb->start > 0) {
        memmove(lb->buf, lb->buf + lb->start, lb->len - lb->start);
        lb->len -= lb->start;
        lb->start = 0;
    }
    if (lb->len == LINEBUF_MAX) {
        /* Full with no newline (callers drain linebuf_next first): drop the partial line. */
        lb->len = 0;
        lb->discarding = 1;
        lb->overflows++;
    }
    *avail = LINEBUF_MAX - lb->len;
    return lb->buf + lb->len;
}

void linebuf_commit(struct linebuf *lb, size_t n)
{
    lb->len += n;
}

char *linebuf_next(struct linebuf *lb)
{
    for (;;) {
        char *s = lb->buf + lb->start;
        char *nl = memchr(s, '\n', lb->len - lb->start);
        if (!nl)
            return NULL;
        *nl = '\0';
        lb->start = (size_t)(nl - lb->buf) + 1;
        if (lb->discarding) {      /* tail of an over-long line */
            lb->discarding = 0;
            continue;
        }
        if (nl > s && nl[-1] == '\r')
            nl[-1] = '\0';
        return s;
    }
}
