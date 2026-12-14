/* SPDX-License-Identifier: MIT */
#ifndef PKOS_MANIFEST_H
#define PKOS_MANIFEST_H

#include <stddef.h>

#define PKOS_NAME_MAX 64
#define PKOS_PATH_MAX 256
#define PKOS_LIST_MAX 16

enum pkos_kind { PKOS_KIND_COMPONENT = 1, PKOS_KIND_FEATURE = 2 };

struct pkos_manifest {
    enum pkos_kind kind;
    char name[PKOS_NAME_MAX];
    char title[128];                 /* feature only */
    unsigned version;                /* component only, >= 1 */
    char exec[PKOS_PATH_MAX];        /* component only, absolute path */
    int locked;                      /* feature only */
    int n_provides; char provides[PKOS_LIST_MAX][PKOS_NAME_MAX];
    int n_requires; char requires[PKOS_LIST_MAX][PKOS_NAME_MAX];
    int n_components; char components[PKOS_LIST_MAX][PKOS_NAME_MAX]; /* feature only */
    int n_ro_paths; char ro_paths[PKOS_LIST_MAX][PKOS_PATH_MAX];
    int net;                         /* 0/1, default 0 */
    unsigned long long memory_max;   /* bytes; 0 = key omitted = unlimited (an explicit 0 is rejected) */
};

/* 0 on success, -1 on error; err receives "line N: <reason>". */
int pkos_manifest_parse(const char *buf, size_t len, struct pkos_manifest *out, char *err, size_t errlen);
int pkos_manifest_load(const char *path, struct pkos_manifest *out, char *err, size_t errlen);
/* Like pkos_manifest_load, relative to an open directory (openat semantics). */
int pkos_manifest_loadat(int dirfd, const char *name, struct pkos_manifest *out, char *err, size_t errlen);

#endif
