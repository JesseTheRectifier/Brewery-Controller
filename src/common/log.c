#include "log.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static const char *log_prog = "brewery";
static int log_max = BLOG_INFO;
static int log_journal;

void log_init(const char *prog, int max_level)
{
    log_prog = prog;
    log_max = max_level;
    log_journal = getenv("JOURNAL_STREAM") != NULL;
}

void log_msg(int level, const char *fmt, ...)
{
    if (level > log_max)
        return;

    if (log_journal) {
        fprintf(stderr, "<%d>", level);
    } else {
        static const char *names[] = { "", "", "", "ERROR", "WARN", "", "INFO", "DEBUG" };
        char stamp[32];
        time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        strftime(stamp, sizeof stamp, "%Y-%m-%d %H:%M:%S", &tm);
        fprintf(stderr, "%s %s %s: ", stamp, log_prog, names[level & 7]);
    }

    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}
