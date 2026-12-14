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
 * The store holds no symlinks except `current`: generations/ itself, a
 * generation entry or its features file is never followed through a symlink
 * (a symlinked entry or file is an invalid generation; a symlinked
 * generations/ is a damaged store, reported as an error everywhere).
 * Mutating calls (commit, switch, rollback) hold an exclusive flock on
 * state_dir, so concurrent writers are serialized.
 *
 * Return convention: 0 = success; 1 = nothing usable there (no current link,
 * no valid generation, or for read/valid: the generation exists but is
 * invalid); -1 = error with a message in err (I/O error, missing generation,
 * id 0). "Invalid" is a property of the stored data and is skipped by
 * searches; an error is never treated as invalid, so a transient I/O error
 * cannot make rollback or the boot fallback silently pick an older generation. On error output
 * parameters are untouched and the current generation is unchanged, with one
 * exception: if fsync of state_dir fails after `current` was replaced (the last
 * step of commit, switch and rollback), the new link is already visible and
 * cannot be undone; the call still returns -1 ("fsync: ...") because the change
 * may not survive a crash. Callers re-read pkos_gen_current() after an error.
 *
 * A generation is valid for a catalog when its file is well formed, every
 * feature exists in the catalog and pkos_graph_check() accepts the running
 * set: the stored set plus pkos_graph_required() (locked features and their
 * dependencies always run, so an old generation that lacks a feature locked
 * later is not invalid). Callers run `stored | required`. */

#define PKOS_GEN_FILE_MAX 8192

/* 0 with *out_id; 1 if there is no `current` entry (fresh store); 2 if
 * `current` exists but is broken: not a symlink, target not exactly
 * "generations/<id>", or the target is not an existing directory (reason in
 * err); -1 on I/O errors. Only 2 justifies repairing current (boot fallback);
 * -1 must not be treated as broken. */
int pkos_gen_current(const char *state_dir, unsigned *out_id, char *err, size_t errlen);

/* Reads generation `id`. 1 if it exists but is invalid: malformed file, unknown
 * feature, oversized, not a regular file, missing features file, or the entry
 * is not a directory (the dependency check is not run; see pkos_gen_valid).
 * -1 for id 0, a generation that does not exist, or I/O errors. */
int pkos_gen_read(const char *state_dir, unsigned id, const struct pkos_catalog *,
                  pkos_set *out, char *err, size_t errlen);

/* 0 if generation `id` is valid for the catalog (pkos_gen_read succeeds and
 * pkos_graph_check accepts the set), 1 if invalid, -1 on error (reason in err). */
int pkos_gen_valid(const char *state_dir, unsigned id, const struct pkos_catalog *,
                   char *err, size_t errlen);

/* Writes `features | pkos_graph_required()` as a new generation (largest
 * existing id + 1) and makes it current. The result must lie within the
 * catalog and pass pkos_graph_check(). A leftover "<id>.tmp" that holds files
 * other than a features file is not removed; the error names it. Durable: file, directories and the link are fsync'ed before return. */
int pkos_gen_commit(const char *state_dir, const struct pkos_catalog *, pkos_set features,
                    unsigned *out_id, char *err, size_t errlen);

/* Makes generation `id` current. Refused (-1) unless it is valid for the
 * catalog: current never points at a generation boot would reject. */
int pkos_gen_switch(const char *state_dir, unsigned id, const struct pkos_catalog *,
                    char *err, size_t errlen);

/* Switches to the largest valid generation below the current one, skipping
 * invalid ones. Returns 1 (with the user-facing message "되돌릴 이전 세대가
 * 없습니다") if there is none; -1 if there is no readable current generation or
 * an error occurs while judging a candidate (no older generation is tried).
 * A broken current (see pkos_gen_current) gives -1 with "현재 세대 링크가
 * 손상되었습니다 (...)". */
int pkos_gen_rollback(const char *state_dir, const struct pkos_catalog *, unsigned *out_id,
                      char *err, size_t errlen);

/* Generation ids in ascending order. Returns the count, or -1 on error or when
 * there are more than `max` (never a silently truncated list). */
int pkos_gen_list(const char *state_dir, unsigned *ids, int max, char *err, size_t errlen);

/* Largest valid generation, skipping invalid ones. Returns 1 if there is none,
 * -1 if an error occurs before a valid one is found. */
int pkos_gen_latest_valid(const char *state_dir, const struct pkos_catalog *, unsigned *out_id,
                          char *err, size_t errlen);

#endif
