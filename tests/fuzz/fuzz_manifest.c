/* SPDX-License-Identifier: MIT */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include "../../src/lib/manifest.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct pkos_manifest m;
    char err[128];
    if (pkos_manifest_parse((const char *)data, size, &m, err, sizeof err) == 0) {
        /* Invariant: accepted text values never contain control characters. */
        for (const unsigned char *p = (const unsigned char *)m.title; *p; p++)
            if ((*p < 0x20 && *p != '\t') || *p == 0x7f)
                abort();
        for (const unsigned char *p = (const unsigned char *)m.exec; *p; p++)
            if (*p <= 0x20 || *p == 0x7f)
                abort();
    }
    return 0;
}
