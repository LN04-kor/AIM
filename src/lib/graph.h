/* SPDX-License-Identifier: MIT */
#ifndef PKOS_GRAPH_H
#define PKOS_GRAPH_H

#include "catalog.h"

/* Feature-level dependency operations. Feature sets use catalog feature indexes,
 * component sets use catalog component indexes. Error strings are user-facing
 * (Korean) and are printed by the CLI as-is. On error the out parameters are
 * left unchanged. Sets with bits beyond the catalog are rejected. */

/* *out_added = features pulled in by dependencies (excluding `feature`). */
int pkos_graph_add(const struct pkos_catalog *, pkos_set enabled, const char *feature,
                   pkos_set *out_new, pkos_set *out_added, char *err, size_t errlen);

/* *out_impacted = features that transitively depend on `feature` and must be
 * removed with it. Features that were already unsatisfied are not counted. */
int pkos_graph_remove(const struct pkos_catalog *, pkos_set enabled, const char *feature,
                      pkos_set *out_new, pkos_set *out_impacted, char *err, size_t errlen);

/* 0 if every requirement of every enabled component has an enabled provider. */
int pkos_graph_check(const struct pkos_catalog *, pkos_set enabled, char *err, size_t errlen);

pkos_set pkos_graph_components(const struct pkos_catalog *, pkos_set features);

/* Topological start order of `comps` (providers inside the set first; ready
 * components taken in name order). Returns the count, or -1 on a cycle or when
 * max is too small. Requirements whose provider is outside the set are ignored. */
int pkos_graph_start_order(const struct pkos_catalog *, pkos_set comps, int *order, int max);

#endif
