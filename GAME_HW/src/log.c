#include <stdarg.h>
#include <stdio.h>
#include <time.h>

#include "log.h"
#include "sync.h"

static int log_enabled = 0;
static sem_t log_mutex;

void log_init(int verbose)
{
    if ((log_enabled = (verbose != 0))) Sem_init(&log_mutex, 0, 1);
}

void log_msg(const char *fmt, ...)
{
    if (!log_enabled) return;
    P(&log_mutex);
    time_t now = time(NULL);
    struct tm tm_info;
    char timestamp[9] = "00:00:00";
    if (localtime_r(&now, &tm_info)) strftime(timestamp, sizeof(timestamp), "%H:%M:%S", &tm_info);
    printf("[%s] ", timestamp);
    va_list args; 
    va_start(args, fmt);
    vprintf(fmt, args);
    va_end(args);
    putchar('\n');
    fflush(stdout);
    V(&log_mutex);
}
