/* Minimal levelled logging to stderr.
 *
 * Under systemd (JOURNAL_STREAM set) each line gets a "<N>" priority prefix so journald
 * records the right level; otherwise lines get a local timestamp. */
#ifndef BREWERY_LOG_H
#define BREWERY_LOG_H

enum blog_level { BLOG_ERR = 3, BLOG_WARN = 4, BLOG_INFO = 6, BLOG_DEBUG = 7 };

void log_init(const char *prog, int max_level);
void log_msg(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

#define log_err(...)   log_msg(BLOG_ERR, __VA_ARGS__)
#define log_warn(...)  log_msg(BLOG_WARN, __VA_ARGS__)
#define log_info(...)  log_msg(BLOG_INFO, __VA_ARGS__)
#define log_debug(...) log_msg(BLOG_DEBUG, __VA_ARGS__)

#endif
