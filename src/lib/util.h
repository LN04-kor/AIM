/* SPDX-License-Identifier: MIT */
#ifndef PKOS_UTIL_H
#define PKOS_UTIL_H

#include <stdio.h>
#include <string.h>

/* For error messages only: keeps the last bytes of a long path ("...tail") so
 * that the reason after it still fits in the caller's error buffer. */
#define PKOS_SHORT_PATH 160

static inline const char *pkos_short_path(const char *path, char *buf, size_t cap)
{
    size_t n = strlen(path);
    if ((n < cap && n <= PKOS_SHORT_PATH) || cap < 8)
        return path;   /* short enough, or no room to shorten: callers truncate safely */
    size_t keep = (cap < PKOS_SHORT_PATH ? cap : PKOS_SHORT_PATH) - 4;
    snprintf(buf, cap, "...%s", path + n - keep);
    return buf;
}

#endif
