/* SPDX-License-Identifier: MIT */
#include "manifest.h"
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define FILE_MAX 4096
#define LINE_MAX_LEN 255
#define TITLE_MAX 128

struct span { const char *p; size_t n; };

static int fail(char *err, size_t errlen, unsigned line, const char *fmt, ...)
{
    if (err && errlen) {
        int k = snprintf(err, errlen, "line %u: ", line);
        if (k >= 0 && (size_t)k < errlen) {
            va_list ap;
            va_start(ap, fmt);
            vsnprintf(err + k, errlen - (size_t)k, fmt, ap);
            va_end(ap);
        }
    }
    return -1;
}

static int is_ws(char c) { return c == ' ' || c == '\t'; }

static struct span trim(struct span s)
{
    while (s.n && is_ws(s.p[0])) { s.p++; s.n--; }
    while (s.n && is_ws(s.p[s.n - 1])) s.n--;
    return s;
}

static int span_eq(struct span s, const char *lit)
{
    size_t n = strlen(lit);
    return s.n == n && memcmp(s.p, lit, n) == 0;
}

static int copy_span(char *dst, size_t dstlen, struct span s)
{
    if (s.n >= dstlen)
        return -1;
    memcpy(dst, s.p, s.n);
    dst[s.n] = '\0';
    return 0;
}

static int valid_name(struct span s)
{
    if (s.n == 0 || s.n >= PKOS_NAME_MAX || s.p[0] < 'a' || s.p[0] > 'z')
        return 0;
    for (size_t i = 1; i < s.n; i++) {
        char c = s.p[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'))
            return 0;
    }
    return 1;
}

static int valid_iface(struct span s)
{
    size_t at = 0;
    if (s.n == 0 || s.n >= PKOS_NAME_MAX || s.p[0] < 'a' || s.p[0] > 'z')
        return 0;
    for (size_t i = 1; i < s.n; i++) {
        char c = s.p[i];
        if (c == '@') { at = i; break; }
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.'))
            return 0;
    }
    if (at == 0 || at + 1 >= s.n || s.p[at + 1] < '1' || s.p[at + 1] > '9')
        return 0;
    for (size_t i = at + 2; i < s.n; i++)
        if (s.p[i] < '0' || s.p[i] > '9')
            return 0;
    return 1;
}

/* Absolute path without whitespace (whitespace separates list items, so the same
 * rule applies to single paths and path lists). */
static int valid_abs_path(struct span s)
{
    if (s.n == 0 || s.n >= PKOS_PATH_MAX || s.p[0] != '/')
        return 0;
    for (size_t i = 0; i < s.n; i++)
        if (is_ws(s.p[i]))
            return 0;
    return 1;
}

static int parse_bool(struct span s, int *out)
{
    if (span_eq(s, "yes")) { *out = 1; return 0; }
    if (span_eq(s, "no")) { *out = 0; return 0; }
    return -1;
}

static int parse_uint(struct span s, unsigned long long max, unsigned long long *out)
{
    unsigned long long v = 0;
    if (s.n == 0 || (s.n > 1 && s.p[0] == '0'))   /* canonical form: no leading zeros */
        return -1;
    for (size_t i = 0; i < s.n; i++) {
        if (s.p[i] < '0' || s.p[i] > '9')
            return -1;
        unsigned d = (unsigned)(s.p[i] - '0');
        if (v > (max - d) / 10)
            return -1;
        v = v * 10 + d;
    }
    *out = v;
    return 0;
}

static int parse_size(struct span s, unsigned long long *out)
{
    unsigned long long mult = 1, v;
    if (s.n > 0) {
        char last = s.p[s.n - 1];
        if (last == 'K') mult = 1ULL << 10;
        else if (last == 'M') mult = 1ULL << 20;
        else if (last == 'G') mult = 1ULL << 30;
        if (mult != 1)
            s.n--;
    }
    if (parse_uint(s, ~0ULL / mult, &v) != 0 || v == 0)   /* 0 is ambiguous: omit the key instead */
        return -1;
    *out = v * mult;
    return 0;
}

/* Validates one raw line: strict UTF-8 (no overlong forms, surrogates or code points
 * above U+10FFFF) and no control characters other than TAB (C0, DEL and C1).
 * Returns NULL if valid, otherwise the reason. */
static const char *check_text(struct span s)
{
    const unsigned char *p = (const unsigned char *)s.p;
    size_t i = 0;

    while (i < s.n) {
        unsigned c = p[i];
        if (c < 0x80) {
            if (c == '\r')
                return "CR not allowed";
            if ((c < 0x20 && c != '\t') || c == 0x7f)
                return "control character not allowed";
            i++;
            continue;
        }

        unsigned need, cp, min;
        if (c >= 0xc2 && c <= 0xdf) { need = 1; cp = c & 0x1f; min = 0x80; }
        else if (c >= 0xe0 && c <= 0xef) { need = 2; cp = c & 0x0f; min = 0x800; }
        else if (c >= 0xf0 && c <= 0xf4) { need = 3; cp = c & 0x07; min = 0x10000; }
        else return "invalid UTF-8";
        if (need >= s.n - i)   /* sequence truncated at end of line */
            return "invalid UTF-8";
        for (unsigned k = 1; k <= need; k++) {
            if ((p[i + k] & 0xc0) != 0x80)
                return "invalid UTF-8";
            cp = (cp << 6) | (p[i + k] & 0x3f);
        }
        if (cp < min || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
            return "invalid UTF-8";
        if (cp >= 0x80 && cp <= 0x9f)
            return "control character not allowed";
        i += need + 1;
    }
    return NULL;
}

enum list_kind { L_NAME, L_IFACE, L_PATH };

/* Splits a whitespace-separated list into dst. Returns item count or -1. */
static int parse_list(struct span s, enum list_kind kind, char *dst, size_t item_size,
                      const char **why)
{
    int n = 0;
    size_t i = 0;
    while (i < s.n) {
        while (i < s.n && is_ws(s.p[i])) i++;
        if (i >= s.n)
            break;
        size_t start = i;
        while (i < s.n && !is_ws(s.p[i])) i++;
        struct span item = { s.p + start, i - start };
        if (n >= PKOS_LIST_MAX) { *why = "too many list items (max 16)"; return -1; }
        int ok = kind == L_NAME ? valid_name(item) : kind == L_IFACE ? valid_iface(item)
                                                                    : valid_abs_path(item);
        if (!ok) {
            *why = kind == L_NAME ? "invalid name in list"
                 : kind == L_IFACE ? "invalid interface in list" : "invalid path in list";
            return -1;
        }
        for (int j = 0; j < n; j++) {
            const char *prev = dst + (size_t)j * item_size;
            if (strlen(prev) == item.n && memcmp(prev, item.p, item.n) == 0) {
                *why = "duplicate list item";
                return -1;
            }
        }
        copy_span(dst + (size_t)n * item_size, item_size, item);
        n++;
    }
    return n;
}

enum key_id {
    K_KIND, K_NAME, K_VERSION, K_EXEC, K_PROVIDES, K_REQUIRES, K_RO_PATHS, K_NET, K_MEMORY,
    K_TITLE, K_COMPONENTS, K_LOCKED, K_COUNT
};

#define FOR_COMP 1
#define FOR_FEAT 2

static const struct { const char *key; int kinds; } keys[K_COUNT] = {
    [K_KIND]       = { "kind",             FOR_COMP | FOR_FEAT },
    [K_NAME]       = { "name",             FOR_COMP | FOR_FEAT },
    [K_VERSION]    = { "version",          FOR_COMP },
    [K_EXEC]       = { "exec",             FOR_COMP },
    [K_PROVIDES]   = { "provides",         FOR_COMP },
    [K_REQUIRES]   = { "requires",         FOR_COMP },
    [K_RO_PATHS]   = { "sandbox.ro_paths", FOR_COMP },
    [K_NET]        = { "sandbox.net",      FOR_COMP },
    [K_MEMORY]     = { "limits.memory",    FOR_COMP },
    [K_TITLE]      = { "title",            FOR_FEAT },
    [K_COMPONENTS] = { "components",       FOR_FEAT },
    [K_LOCKED]     = { "locked",           FOR_FEAT },
};

static int set_value(struct pkos_manifest *m, enum key_id k, struct span v, const char **why)
{
    unsigned long long n;
    int r;

    switch (k) {
    case K_KIND:
        if (span_eq(v, "component")) m->kind = PKOS_KIND_COMPONENT;
        else if (span_eq(v, "feature")) m->kind = PKOS_KIND_FEATURE;
        else { *why = "kind must be 'component' or 'feature'"; return -1; }
        return 0;
    case K_NAME:
        if (!valid_name(v)) { *why = "invalid name"; return -1; }
        return copy_span(m->name, sizeof m->name, v);
    case K_VERSION:
        if (parse_uint(v, 1000000, &n) != 0 || n == 0) { *why = "invalid version"; return -1; }
        m->version = (unsigned)n;
        return 0;
    case K_EXEC:
        if (!valid_abs_path(v)) { *why = "exec must be an absolute path"; return -1; }
        return copy_span(m->exec, sizeof m->exec, v);
    case K_PROVIDES:
        r = parse_list(v, L_IFACE, &m->provides[0][0], sizeof m->provides[0], why);
        if (r < 0) return -1;
        m->n_provides = r;
        return 0;
    case K_REQUIRES:
        r = parse_list(v, L_IFACE, &m->requires[0][0], sizeof m->requires[0], why);
        if (r < 0) return -1;
        m->n_requires = r;
        return 0;
    case K_RO_PATHS:
        r = parse_list(v, L_PATH, &m->ro_paths[0][0], sizeof m->ro_paths[0], why);
        if (r < 0) return -1;
        m->n_ro_paths = r;
        return 0;
    case K_COMPONENTS:
        r = parse_list(v, L_NAME, &m->components[0][0], sizeof m->components[0], why);
        if (r < 0) return -1;
        m->n_components = r;
        return 0;
    case K_NET:
        if (parse_bool(v, &m->net) != 0) { *why = "expected yes or no"; return -1; }
        return 0;
    case K_LOCKED:
        if (parse_bool(v, &m->locked) != 0) { *why = "expected yes or no"; return -1; }
        return 0;
    case K_MEMORY:
        if (parse_size(v, &m->memory_max) != 0) { *why = "invalid size"; return -1; }
        return 0;
    case K_TITLE:
        if (v.n == 0 || v.n >= TITLE_MAX) { *why = "title must be 1..127 bytes"; return -1; }
        return copy_span(m->title, sizeof m->title, v);
    case K_COUNT:
        break;
    }
    *why = "internal error";
    return -1;
}

int pkos_manifest_parse(const char *buf, size_t len, struct pkos_manifest *out,
                        char *err, size_t errlen)
{
    struct pkos_manifest m;
    unsigned seen = 0, line = 0;
    size_t pos = 0;

    memset(&m, 0, sizeof m);
    if (len > FILE_MAX)
        return fail(err, errlen, 0, "file exceeds %d bytes", FILE_MAX);

    while (pos < len) {
        const char *nl = memchr(buf + pos, '\n', len - pos);
        size_t end = nl ? (size_t)(nl - buf) : len;
        struct span raw = { buf + pos, end - pos };
        line++;
        pos = nl ? end + 1 : len;

        if (raw.n > LINE_MAX_LEN)
            return fail(err, errlen, line, "line exceeds %d bytes", LINE_MAX_LEN);
        const char *bad = check_text(raw);
        if (bad)
            return fail(err, errlen, line, "%s", bad);

        struct span s = trim(raw);
        if (s.n == 0 || s.p[0] == '#')
            continue;

        const char *eq = memchr(s.p, '=', s.n);
        if (!eq)
            return fail(err, errlen, line, "expected 'key = value'");
        struct span key = trim((struct span){ s.p, (size_t)(eq - s.p) });
        struct span val = trim((struct span){ eq + 1, s.n - (size_t)(eq - s.p) - 1 });

        int k;
        for (k = 0; k < K_COUNT; k++)
            if (span_eq(key, keys[k].key))
                break;
        if (k == K_COUNT)
            return fail(err, errlen, line, "unknown key '%.*s'", (int)key.n, key.p);
        if (seen == 0 && k != K_KIND)
            return fail(err, errlen, line, "first entry must be 'kind'");
        if (seen & (1u << k))
            return fail(err, errlen, line, "duplicate key '%s'", keys[k].key);
        if (k != K_KIND) {
            int allowed = m.kind == PKOS_KIND_COMPONENT ? FOR_COMP : FOR_FEAT;
            if (!(keys[k].kinds & allowed))
                return fail(err, errlen, line, "key '%s' not allowed for this kind", keys[k].key);
        }

        const char *why = "invalid value";
        if (set_value(&m, (enum key_id)k, val, &why) != 0)
            return fail(err, errlen, line, "%s", why);
        seen |= 1u << k;
    }

    if (!(seen & (1u << K_KIND)))
        return fail(err, errlen, 0, "missing required key 'kind'");
    static const enum key_id comp_req[] = { K_NAME, K_VERSION, K_EXEC };
    static const enum key_id feat_req[] = { K_NAME, K_TITLE, K_COMPONENTS };
    const enum key_id *req = m.kind == PKOS_KIND_COMPONENT ? comp_req : feat_req;
    for (int i = 0; i < 3; i++)
        if (!(seen & (1u << req[i])))
            return fail(err, errlen, 0, "missing required key '%s'", keys[req[i]].key);

    *out = m;
    return 0;
}

int pkos_manifest_loadat(int dirfd, const char *name, struct pkos_manifest *out,
                         char *err, size_t errlen)
{
    char buf[FILE_MAX + 1], shortbuf[PKOS_SHORT_PATH + 1];
    const char *shown = pkos_short_path(name, shortbuf, sizeof shortbuf);
    size_t len = 0;
    /* O_NONBLOCK: opening a FIFO must not block waiting for a writer. Only
     * regular files are manifests (FIFOs, devices and directories are refused). */
    int fd = openat(dirfd, name, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
    struct stat st;

    if (fd < 0)
        return fail(err, errlen, 0, "%s: %s", shown, strerror(errno));
    if (fstat(fd, &st) != 0) {
        int e = errno;
        close(fd);
        return fail(err, errlen, 0, "%s: %s", shown, strerror(e));
    }
    if (!S_ISREG(st.st_mode)) {
        close(fd);
        return fail(err, errlen, 0, "%s: not a regular file", shown);
    }
    while (len < sizeof buf) {
        ssize_t r = read(fd, buf + len, sizeof buf - len);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            int e = errno;
            close(fd);
            return fail(err, errlen, 0, "%s: %s", shown, strerror(e));
        }
        if (r == 0)
            break;
        len += (size_t)r;
    }
    close(fd);
    return pkos_manifest_parse(buf, len, out, err, errlen);
}

int pkos_manifest_load(const char *path, struct pkos_manifest *out, char *err, size_t errlen)
{
    return pkos_manifest_loadat(AT_FDCWD, path, out, err, errlen);
}
