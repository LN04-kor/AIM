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

/* Features that always run: every locked feature plus everything they depend
 * on (dependency closure). The catalog loader guarantees this succeeds; -1 with
 * a reason if a requirement has no provider. *out is untouched on error. */
int pkos_graph_required(const struct pkos_catalog *, pkos_set *out, char *err, size_t errlen);

/* Level-based start order of `comps`.
 *
 * level(i) = 0 if none of i's providers is in `comps`, otherwise
 *            1 + max(level(p)) over i's providers p in `comps` (longest path).
 * order[] lists the components sorted by (level, name in byte order); level[k]
 * is the level of order[k] (level may be NULL). Components of the same level do
 * not depend on each other and may be started in parallel. Stop in reverse
 * order (highest level first).
 *
 * Contract:
 * - The order only guarantees that a provider is started (registered with the
 *   broker) before its dependents; it does not wait for the provider to be ready.
 * - Providers outside `comps` are assumed to be running already and are ignored;
 *   checking that they really are is the caller's job (pkos_graph_check).
 *
 * Returns the number of components, or -1 on a dependency cycle, when max is
 * smaller than the set, or when the set has bits beyond the catalog. On -1,
 * order and level are untouched. */
int pkos_graph_start_order(const struct pkos_catalog *, pkos_set comps, int *order, int *level, int max);

#endif
