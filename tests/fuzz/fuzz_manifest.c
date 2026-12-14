/* SPDX-License-Identifier: MIT */
#include <stddef.h>
#include <stdint.h>
#include "../../src/lib/manifest.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct pkos_manifest m;
    char err[128];
    pkos_manifest_parse((const char *)data, size, &m, err, sizeof err);
    return 0;
}
