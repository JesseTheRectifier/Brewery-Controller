/* Receive buffer for newline-delimited messages (the brew-iod <-> brewd protocol).
 *
 * Usage:   p = linebuf_space(lb, &n);  r = read(fd, p, n);  linebuf_commit(lb, r);
 *          while ((line = linebuf_next(lb))) handle(line);
 * A line longer than LINEBUF_MAX is dropped whole and counted in `overflows`. */
#ifndef BREWERY_LINEBUF_H
#define BREWERY_LINEBUF_H

#include <stddef.h>

#define LINEBUF_MAX 65536

struct linebuf {
    char buf[LINEBUF_MAX];
    size_t start;      /* first unconsumed byte */
    size_t len;        /* bytes in buf */
    int discarding;    /* dropping the rest of an over-long line */
    unsigned overflows;
};

void linebuf_init(struct linebuf *lb);
char *linebuf_space(struct linebuf *lb, size_t *avail);
void linebuf_commit(struct linebuf *lb, size_t n);
/* Next complete line, NUL-terminated, without "\n" or "\r\n"; valid until the next call.
 * NULL when no complete line is buffered. */
char *linebuf_next(struct linebuf *lb);

#endif
