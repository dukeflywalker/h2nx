/* log.c -- log_msg for the Vulkan core: "LEVEL [CAT] message" on stderr,
 * at or above RECOMP_LOG_LEVEL (trace|debug|info|warn|error|critical,
 * default info). */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "log.h"

static int threshold(void)
{
    static int level = -1;
    if (level < 0) {
        static const char *const names[] = { "trace", "debug", "info", "warn", "error", "critical" };
        const char *e = getenv("RECOMP_LOG_LEVEL");
        int i;
        level = LOG_INFO;
        for (i = 0; e && i < 6; i++)
            if (!strcmp(e, names[i]))
                level = i;
    }
    return level;
}

void log_msg(int level, const char *cat, const char *fmt, ...)
{
    static const char *const tags[] = { "TRACE", "DEBUG", "INFO", "WARN", "ERROR", "CRIT" };
    va_list ap;
    if (level < threshold())
        return;
    fprintf(stderr, "%s [%s] ", tags[level < 0 ? 0 : level > 5 ? 5 : level], cat ? cat : "-");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    if (!*fmt || fmt[strlen(fmt) - 1] != '\n')
        fputc('\n', stderr);
}
