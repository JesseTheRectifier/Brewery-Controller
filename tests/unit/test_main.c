/* Unit tests: plain asserts, no framework. `make test` builds and runs them. */
#include "guard.h"
#include "ipc.h"
#include "linebuf.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(cond) do { \
        if (!(cond)) { fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
                       failures++; } \
    } while (0)

static void feed(struct linebuf *lb, const char *s)
{
    size_t avail;
    char *p = linebuf_space(lb, &avail);
    size_t n = strlen(s);
    if (n > avail)
        n = avail;
    memcpy(p, s, n);
    linebuf_commit(lb, n);
}

static void test_linebuf(void)
{
    static struct linebuf lb;   /* 64 KiB: keep off the stack */
    linebuf_init(&lb);

    CHECK(linebuf_next(&lb) == NULL);
    feed(&lb, "{\"a\":1}\n{\"b\"");
    char *l = linebuf_next(&lb);
    CHECK(l && strcmp(l, "{\"a\":1}") == 0);
    CHECK(linebuf_next(&lb) == NULL);          /* partial line stays buffered */
    feed(&lb, ":2}\r\n\n");
    l = linebuf_next(&lb);
    CHECK(l && strcmp(l, "{\"b\":2}") == 0);   /* CR stripped */
    l = linebuf_next(&lb);
    CHECK(l && strcmp(l, "") == 0);            /* empty line */
    CHECK(linebuf_next(&lb) == NULL);

    /* Over-long line is dropped whole; the next line survives. */
    linebuf_init(&lb);
    static char big[LINEBUF_MAX + 1];
    memset(big, 'x', LINEBUF_MAX);
    big[LINEBUF_MAX] = '\0';
    feed(&lb, big);                             /* fills the buffer exactly */
    CHECK(linebuf_next(&lb) == NULL);
    feed(&lb, "tail\nok\n");                    /* forces the overflow */
    CHECK(lb.overflows == 1);
    l = linebuf_next(&lb);
    CHECK(l && strcmp(l, "ok") == 0);
    CHECK(linebuf_next(&lb) == NULL);
}

static void test_guard(void)
{
    static const char a[] = "node-red\0";
    static const char b[] = "/usr/bin/node\0--max-old-space-size=256\0/usr/lib/node_modules/node-red/red.js\0";
    static const char c[] = "/bin/bash\0/usr/bin/node-red-pi\0--max-old-space-size=256\0";
    static const char d[] = "/usr/bin/node\0/opt/other/app.js\0";
    static const char e[] = "vim\0notes-about-node-red.txt\0";
    static const char f[] = "/usr/local/bin/brew-iod\0";

    CHECK(guard_is_nodered(NULL, a, sizeof a - 1));
    CHECK(guard_is_nodered(NULL, b, sizeof b - 1));
    CHECK(guard_is_nodered(NULL, c, sizeof c - 1));
    CHECK(!guard_is_nodered(NULL, d, sizeof d - 1));
    CHECK(!guard_is_nodered(NULL, e, sizeof e - 1));
    CHECK(!guard_is_nodered("brew-iod", f, sizeof f - 1));
    CHECK(guard_is_nodered("node-red", d, sizeof d - 1));   /* process.title */
    CHECK(!guard_is_nodered(NULL, "", 0));
    CHECK(guard_find_nodered("/nonexistent-proc") == -1);
}

static void test_ipc_type(void)
{
    cJSON *m = cJSON_Parse("{\"type\":\"heartbeat\",\"seq\":3}");
    CHECK(m && strcmp(ipc_type(m), "heartbeat") == 0);
    cJSON_Delete(m);
    m = cJSON_Parse("{\"seq\":3}");
    CHECK(m && strcmp(ipc_type(m), "") == 0);
    cJSON_Delete(m);
}

int main(void)
{
    test_linebuf();
    test_guard();
    test_ipc_type();
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("unit tests passed\n");
    return 0;
}
