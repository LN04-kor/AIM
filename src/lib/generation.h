/* SPDX-License-Identifier: MIT */
#ifndef PKOS_GENERATION_H
#define PKOS_GENERATION_H

#include "catalog.h"

/* Generation store under state_dir:
 *
 *   state_dir/generations/<id>/features   enabled feature names, one per line,
 *                                         ascending byte order, each ending in '\n'
 *   state_dir/current                     symlink "generations/<id>"
 *
 * <id> is a decimal number 1..4294967295 without leading zeros; other entries
 * in generations/ (e.g. "<id>.tmp" left by an interrupted commit) are ignored.
 * File system access is relative to directory fds (no path concatenation).
 * Mutating calls (commit, switch, rollback) hold an exclusive flock on
 * state_dir, so concurrent writers are serialized.
 *
 * Return convention: 0 = success, 1 = nothing there (no current generation,
 * no valid generation), -1 = error with a message in err. On error output
 * parameters are untouched and the current generation is unchanged, with one
 * exception: if fsync of state_dir fails after `current` was replaced (the last
 * step of commit, switch and rollback), the new link is already visible and
 * cannot be undone; the call still returns -1 ("fsync: ...") because the change
 * may not survive a crash. Callers re-read pkos_gen_current() after an error.
 *
 * A generation is valid for a catalog when its file is well formed, every
 * feature exists in the catalog and pkos_graph_check() accepts the set. */

#define PKOS_GEN_FILE_MAX 8192

int pkos_gen_current(const char *state_dir, unsigned *out_id, char *err, size_t errlen);

/* Reads generation `id`: fails on malformed files and unknown features (it does
 * not run the dependency check; see pkos_gen_valid). */
int pkos_gen_read(const char *state_dir, unsigned id, const struct pkos_catalog *,
                  pkos_set *out, char *err, size_t errlen);

/* 0 if generation `id` is valid for the catalog, -1 otherwise (reason in err). */
int pkos_gen_valid(const char *state_dir, unsigned id, const struct pkos_catalog *,
                   char *err, size_t errlen);

/* Writes `features` as a new generation (largest existing id + 1) and makes it
 * current. The set must lie within the catalog and pass pkos_graph_check(). Durable: file, directories and the link are fsync'ed before return. */
int pkos_gen_commit(const char *state_dir, const struct pkos_catalog *, pkos_set features,
                    unsigned *out_id, char *err, size_t errlen);

/* Makes existing generation `id` current (the generation must have a features file). */
int pkos_gen_switch(const char *state_dir, unsigned id, char *err, size_t errlen);

/* Switches to the largest valid generation below the current one. Returns 1
 * (with the user-facing message "되돌릴 이전 세대가 없습니다") if there is none. */
int pkos_gen_rollback(const char *state_dir, const struct pkos_catalog *, unsigned *out_id,
                      char *err, size_t errlen);

/* Generation ids in ascending order. Returns the count, or -1 on error or when
 * there are more than `max` (never a silently truncated list). */
int pkos_gen_list(const char *state_dir, unsigned *ids, int max, char *err, size_t errlen);

/* Largest valid generation. Returns 1 if there is none. */
int pkos_gen_latest_valid(const char *state_dir, const struct pkos_catalog *, unsigned *out_id,
                          char *err, size_t errlen);

#endif
