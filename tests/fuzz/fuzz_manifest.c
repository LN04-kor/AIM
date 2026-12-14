/* SPDX-License-Identifier: MIT */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../src/lib/manifest.h"

/* Oracles applied to every accepted manifest:
 * 1. every string field is NUL-terminated inside its buffer and every count is in range;
 * 2. text values contain no control characters (TAB allowed in title);
 * 3. independent spec check of every field (spec_check);
 * 4. round trip: writing the result back in canonical form ("key=value", single
 *    spaces, shortest size suffix) and parsing it again gives an identical struct.
 *    The canonical form is never longer than the input, so size limits cannot
 *    reject it legitimately. */

static void check_str(const char *s, size_t cap, int allow_tab)
{
    size_t n = strnlen(s, cap);
    if (n == cap)
        abort();
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((c < 0x20 && !(allow_tab && c == '\t')) || c == 0x7f)
            abort();
    }
}

static void put(char **p, size_t *left, const char *fmt, const char *a, unsigned long long b)
{
    int k = a ? snprintf(*p, *left, fmt, a) : snprintf(*p, *left, fmt, b);
    if (k < 0 || (size_t)k >= *left)
        abort();
    *p += k;
    *left -= (size_t)k;
}

static void put_list(char **p, size_t *left, const char *key, int n, const char *items, size_t size)
{
    if (n == 0)
        return;
    put(p, left, "%s=", key, 0);
    for (int i = 0; i < n; i++)
        put(p, left, i ? " %s" : "%s", items + (size_t)i * size, 0);
    put(p, left, "%s", "\n", 0);
}

/* Independent re-statement of docs/manifest.md section 3 (deliberately not shared
 * with the parser, so a loosened parser rule is caught here). */
static int is_lower(char c) { return c >= 'a' && c <= 'z'; }
static int is_digit(char c) { return c >= '0' && c <= '9'; }

static void spec_name(const char *s)
{
    size_t n = strlen(s);
    if (n == 0 || n > 63 || !is_lower(s[0]))
        abort();
    for (size_t i = 1; i < n; i++)
        if (!is_lower(s[i]) && !is_digit(s[i]) && s[i] != '-')
            abort();
}

static void spec_iface(const char *s)
{
    const char *at = strchr(s, '@');
    size_t n = strlen(s);
    if (n == 0 || n > 63 || !at || !is_lower(s[0]) || at[1] < '1' || at[1] > '9')
        abort();
    for (const char *p = s + 1; p < at; p++)
        if (!is_lower(*p) && !is_digit(*p) && *p != '.')
            abort();
    for (const char *p = at + 2; *p; p++)
        if (!is_digit(*p))
            abort();
}

static void spec_path(const char *s)
{
    size_t n = strlen(s);
    if (n == 0 || n > 255 || s[0] != '/' || strpbrk(s, " \t"))
        abort();
}

static void spec_check(const struct pkos_manifest *m)
{
    spec_name(m->name);
    if (m->kind == PKOS_KIND_COMPONENT) {
        if (m->version < 1 || m->version > 1000000 || m->title[0] || m->n_components || m->locked)
            abort();
        spec_path(m->exec);
        for (int i = 0; i < m->n_provides; i++) spec_iface(m->provides[i]);
        for (int i = 0; i < m->n_requires; i++) spec_iface(m->requires[i]);
        for (int i = 0; i < m->n_ro_paths; i++) spec_path(m->ro_paths[i]);
    } else {
        size_t t = strlen(m->title);
        if (t == 0 || t > 127 || m->exec[0] || m->version || m->n_provides || m->n_requires ||
            m->n_ro_paths || m->net || m->memory_max)
            abort();
        if (m->title[0] == ' ' || m->title[0] == '\t' || m->title[t - 1] == ' ' || m->title[t - 1] == '\t')
            abort();
        for (int i = 0; i < m->n_components; i++) spec_name(m->components[i]);
    }
}

static size_t serialize(const struct pkos_manifest *m, char *buf, size_t cap)
{
    char *p = buf;
    size_t left = cap;
    int comp = m->kind == PKOS_KIND_COMPONENT;

    put(&p, &left, "kind=%s\n", comp ? "component" : "feature", 0);
    put(&p, &left, "name=%s\n", m->name, 0);
    if (comp) {
        put(&p, &left, "version=%llu\n", NULL, m->version);
        put(&p, &left, "exec=%s\n", m->exec, 0);
        put_list(&p, &left, "provides", m->n_provides, &m->provides[0][0], sizeof m->provides[0]);
        put_list(&p, &left, "requires", m->n_requires, &m->requires[0][0], sizeof m->requires[0]);
        put_list(&p, &left, "sandbox.ro_paths", m->n_ro_paths, &m->ro_paths[0][0], sizeof m->ro_paths[0]);
        if (m->net)
            put(&p, &left, "%s", "sandbox.net=yes\n", 0);
        if (m->memory_max) {
            unsigned long long v = m->memory_max;
            const char *suffix = "";
            if (v % (1ULL << 30) == 0) { v >>= 30; suffix = "G"; }
            else if (v % (1ULL << 20) == 0) { v >>= 20; suffix = "M"; }
            else if (v % (1ULL << 10) == 0) { v >>= 10; suffix = "K"; }
            put(&p, &left, "limits.memory=%llu", NULL, v);
            put(&p, &left, "%s\n", suffix, 0);
        }
    } else {
        put(&p, &left, "title=%s\n", m->title, 0);
        put(&p, &left, "%s", "components=", 0);
        for (int i = 0; i < m->n_components; i++)
            put(&p, &left, i ? " %s" : "%s", m->components[i], 0);
        put(&p, &left, "%s", "\n", 0);
        if (m->locked)
            put(&p, &left, "%s", "locked=yes\n", 0);
    }
    return cap - left;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct pkos_manifest m, again;
    char err[128], text[8192];

    if (pkos_manifest_parse((const char *)data, size, &m, err, sizeof err) != 0)
        return 0;

    if (m.kind != PKOS_KIND_COMPONENT && m.kind != PKOS_KIND_FEATURE)
        abort();
    if (m.n_provides < 0 || m.n_provides > PKOS_LIST_MAX || m.n_requires < 0 ||
        m.n_requires > PKOS_LIST_MAX || m.n_components < 0 || m.n_components > PKOS_LIST_MAX ||
        m.n_ro_paths < 0 || m.n_ro_paths > PKOS_LIST_MAX)
        abort();
    check_str(m.name, sizeof m.name, 0);
    check_str(m.title, sizeof m.title, 1);
    check_str(m.exec, sizeof m.exec, 0);

    spec_check(&m);

    size_t n = serialize(&m, text, sizeof text);
    if (pkos_manifest_parse(text, n, &again, err, sizeof err) != 0) {
        fprintf(stderr, "round trip rejected: %s\n%.*s", err, (int)n, text);
        abort();
    }
    if (memcmp(&m, &again, sizeof m) != 0)
        abort();
    return 0;
}
