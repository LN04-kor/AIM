/* SPDX-License-Identifier: MIT */
#ifndef PKOS_TEXT_H
#define PKOS_TEXT_H

#include <stddef.h>

/* Shared spelling rules of docs/manifest.md and docs/protocol.md: one
 * implementation for every place that accepts names, interfaces or text. */

#define PKOS_NAME_MAX 64   /* names and interfaces: at most 63 bytes + NUL */

/* ^[a-z][a-z0-9-]*$, 1..63 bytes. */
int pkos_name_valid(const char *s, size_t n);

/* ^[a-z][a-z0-9.]*@[1-9][0-9]*$, 1..63 bytes. */
int pkos_iface_valid(const char *s, size_t n);

/* Strict UTF-8 (no overlong forms, surrogates or code points above U+10FFFF)
 * with no control characters (C0, DEL, C1) except TAB, and LF if allow_lf.
 * NULL if valid, otherwise the reason ("CR not allowed", "invalid UTF-8",
 * "control character not allowed"). */
const char *pkos_text_check(const char *s, size_t n, int allow_lf);

#endif
