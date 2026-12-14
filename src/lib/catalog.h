/* SPDX-License-Identifier: MIT */
#ifndef PKOS_CATALOG_H
#define PKOS_CATALOG_H

#include "manifest.h"

#define PKOS_CATALOG_MAX 64

struct pkos_catalog {
    /* Both arrays are sorted by manifest name in ascending byte (ASCII) order:
     * '-' < '0'..'9' < 'a'..'z'. Indexes into them are the bits of pkos_set. */
    int n_comp; struct pkos_manifest comp[PKOS_CATALOG_MAX];
    int n_feat; struct pkos_manifest feat[PKOS_CATALOG_MAX];
};

typedef unsigned long long pkos_set;   /* bit i = catalog index i */

/* Loads system_dir/components/<name>.comp and system_dir/features/<name>.feat.
 * Files whose name starts with '.' or lacks the extension are ignored.
 * Rejects: more than 64 entries per kind, file name != manifest name, wrong kind
 * for the directory, unknown component in a feature, a component in zero or
 * several features, an interface provided by more than one component, and
 * dependency cycles between components. On error *cat is left unchanged. */
int pkos_catalog_load(const char *system_dir, struct pkos_catalog *cat, char *err, size_t errlen);

int pkos_catalog_comp_index(const struct pkos_catalog *, const char *name);   /* -1 if unknown */
int pkos_catalog_feat_index(const struct pkos_catalog *, const char *name);   /* -1 if unknown */
int pkos_catalog_feature_of(const struct pkos_catalog *, int comp_index);     /* -1 if out of range */
int pkos_catalog_provider(const struct pkos_catalog *, const char *iface);    /* comp index or -1 */

#endif
