#ifndef GE_LOG_H
#define GE_LOG_H

void log_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int log_flush(const char *path);
void log_freeze(void);

#endif
