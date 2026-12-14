/* SPDX-License-Identifier: MIT */
#include "generation.h"
#include "graph.h"
#include "util.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#define GEN_DIR "generations"
#define CUR_LINK "current"
#define CUR_TMP "current.tmp"
#define ID_MAX 4294967295UL

struct ctx {
    int statefd;
    const char *shown;            /* state_dir, shortened, for messages only */
    char shortbuf[PKOS_SHORT_PATH + 1];
    char *err;
    size_t errlen;
    char reason[512];             /* last message without the state_dir prefix */
};

static void report(struct ctx *c, const char *fmt, va_list ap)
{
    vsnprintf(c->reason, sizeof c->reason, fmt, ap);
    if (c->err && c->errlen)
        snprintf(c->err, c->errlen, "%s: %s", c->shown, c->reason);
}

/* Operation failed (I/O, missing object, bad argument): returns -1. */
static int fail(struct ctx *c, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    report(c, fmt, ap);
    va_end(ap);
    return -1;
}

/* The generation exists but its content is not usable: returns 1. Callers that
 * search for a usable generation skip these; they never skip a -1. */
static int invalid(struct ctx *c, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    report(c, fmt, ap);
    va_end(ap);
    return 1;
}

/* Opens state_dir; with `lock`, takes an exclusive flock that serializes writers. */
static int ctx_open(struct ctx *c, const char *state_dir, int lock, char *err, size_t errlen)
{
    c->err = err;
    c->errlen = errlen;
    c->shown = pkos_short_path(state_dir, c->shortbuf, sizeof c->shortbuf);
    c->statefd = open(state_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (c->statefd < 0)
        return fail(c, "%s", strerror(errno));
    if (lock) {
        int r;
        while ((r = flock(c->statefd, LOCK_EX)) < 0 && errno == EINTR)
            ;
        if (r < 0) {
            int e = errno;
            close(c->statefd);
            return fail(c, "lock: %s", strerror(e));
        }
    }
    return 0;
}

static void ctx_close(struct ctx *c)
{
    close(c->statefd);   /* also releases the flock */
}

/* Canonical id: 1..4294967295 in decimal, no sign, no leading zeros. */
static int parse_id(const char *s, unsigned *out)
{
    unsigned long v = 0;
    if (s[0] < '1' || s[0] > '9')
        return -1;
    for (const char *p = s; *p; p++) {
        if (*p < '0' || *p > '9' || p - s >= 10)
            return -1;
        v = v * 10 + (unsigned long)(*p - '0');
    }
    if (v > ID_MAX)
        return -1;
    *out = (unsigned)v;
    return 0;
}

static int cmp_uint(const void *a, const void *b)
{
    unsigned x = *(const unsigned *)a, y = *(const unsigned *)b;
    return (x > y) - (x < y);
}

/* Opens generations/ without following a symlink: the store holds no symlinks
 * except `current`. 0 with *fd; 1 if it does not exist; -1 on errors (a
 * symlink or non-directory there is a damaged store, reported as an error). */
static int open_gen_root(struct ctx *c, int *fd)
{
    int r = openat(c->statefd, GEN_DIR, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (r >= 0) {
        *fd = r;
        return 0;
    }
    if (errno == ENOENT)
        return 1;
    if (errno == ELOOP || errno == ENOTDIR)
        return fail(c, GEN_DIR " is not a directory");
    return fail(c, GEN_DIR ": %s", strerror(errno));
}

/* All canonical ids in generations/, ascending, in a malloc'ed array.
 * A missing generations/ directory is an empty store. */
static int collect_ids(struct ctx *c, unsigned **out, size_t *count)
{
    size_t n = 0, cap = 0;
    unsigned *ids = NULL;
    struct dirent *de;

    int fd;
    int rr = open_gen_root(c, &fd);
    if (rr == 1) {
        *out = NULL;
        *count = 0;
        return 0;
    }
    if (rr != 0)
        return -1;
    DIR *d = fdopendir(fd);
    if (!d) {
        int e = errno;
        close(fd);
        return fail(c, GEN_DIR ": %s", strerror(e));
    }
    for (;;) {
        errno = 0;
        de = readdir(d);
        if (!de) {
            if (errno != 0) {
                int e = errno;
                free(ids);
                closedir(d);
                return fail(c, GEN_DIR ": %s", strerror(e));
            }
            break;
        }
        unsigned id;
        if (parse_id(de->d_name, &id) != 0)
            continue;
        if (n == cap) {
            size_t ncap = cap ? cap * 2 : 64;
            unsigned *t = realloc(ids, ncap * sizeof *ids);
            if (!t) {
                free(ids);
                closedir(d);
                return fail(c, "out of memory");
            }
            ids = t;
            cap = ncap;
        }
        ids[n++] = id;
    }
    closedir(d);
    if (n > 1)
        qsort(ids, n, sizeof *ids, cmp_uint);
    *out = ids;
    *count = n;
    return 0;
}

/* Opens generations/<id>/features as a regular file (no blocking on FIFOs).
 * 0 with *out_fd set; 1 if the generation entry exists but has no usable
 * features file; -1 if id is not a generation id, the generation does not
 * exist, or on I/O errors. */
static int open_features(struct ctx *c, unsigned id, int *out_fd)
{
    char name[16];
    struct stat sb;
    int root, gen, fd;
    if (id == 0)   /* same id space as list and current: 1..4294967295 */
        return fail(c, "invalid generation id 0");
    int r = open_gen_root(c, &root);
    if (r == 1)
        return fail(c, "generation %u does not exist", id);
    if (r != 0)
        return -1;
    snprintf(name, sizeof name, "%u", id);
    gen = openat(root, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    int e = errno;
    close(root);
    if (gen < 0) {
        if (e == ENOENT)
            return fail(c, "generation %u does not exist", id);
        if (e == ELOOP || e == ENOTDIR)
            return invalid(c, "generation %u: not a directory", id);
        return fail(c, "generation %u: %s", id, strerror(e));
    }
    fd = openat(gen, "features", O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY | O_NOFOLLOW);
    e = errno;
    close(gen);
    if (fd < 0) {
        if (e == ENOENT)
            return invalid(c, "generation %u: features file missing", id);
        if (e == ELOOP)
            return invalid(c, "generation %u: features is a symbolic link", id);
        return fail(c, "generation %u: %s", id, strerror(e));
    }
    if (fstat(fd, &sb) != 0) {
        e = errno;
        close(fd);
        return fail(c, "generation %u: %s", id, strerror(e));
    }
    if (!S_ISREG(sb.st_mode)) {
        close(fd);
        return invalid(c, "generation %u: features is not a regular file", id);
    }
    *out_fd = fd;
    return 0;
}

static int valid_feature_name(const char *s, size_t n)
{
    if (n == 0 || n > 63 || s[0] < 'a' || s[0] > 'z')
        return 0;
    for (size_t i = 1; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '-'))
            return 0;
    return 1;
}

static int read_gen(struct ctx *c, unsigned id, const struct pkos_catalog *cat, pkos_set *out)
{
    static char buf[PKOS_GEN_FILE_MAX + 1];   /* not reentrant; the library is single-threaded */
    size_t len = 0;
    int fd;
    int r0 = open_features(c, id, &fd);
    if (r0 != 0)
        return r0;
    for (;;) {
        ssize_t r = read(fd, buf + len, sizeof buf - len);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            int e = errno;
            close(fd);
            return fail(c, "generation %u: %s", id, strerror(e));
        }
        if (r == 0)
            break;
        len += (size_t)r;
        if (len == sizeof buf)
            break;
    }
    close(fd);
    if (len > PKOS_GEN_FILE_MAX)
        return invalid(c, "generation %u: file larger than %d bytes", id, PKOS_GEN_FILE_MAX);

    pkos_set set = 0;
    char prev[64] = "";
    size_t pos = 0;
    int line = 0;
    while (pos < len) {
        line++;
        char *nl = memchr(buf + pos, '\n', len - pos);
        if (!nl)
            return invalid(c, "generation %u: line %d: missing final newline", id, line);
        size_t n = (size_t)(nl - (buf + pos));
        const char *name = buf + pos;
        if (!valid_feature_name(name, n))
            return invalid(c, "generation %u: line %d: invalid feature name", id, line);
        char cur[64];
        memcpy(cur, name, n);
        cur[n] = '\0';
        if (line > 1 && strcmp(prev, cur) >= 0)
            return invalid(c, "generation %u: line %d: '%s' not in ascending order or duplicated",
                        id, line, cur);
        int fi = pkos_catalog_feat_index(cat, cur);
        if (fi < 0)
            return invalid(c, "generation %u: line %d: unknown feature '%s'", id, line, cur);
        set |= 1ULL << fi;
        memcpy(prev, cur, n + 1);
        pos += n + 1;
    }
    *out = set;
    return 0;
}

/* 0 valid, 1 invalid (content or dependencies), -1 error. Dependencies are
 * judged on the running set: the stored set plus pkos_graph_required(). */
static int valid_gen(struct ctx *c, unsigned id, const struct pkos_catalog *cat)
{
    pkos_set set, required;
    char why[256];
    int r = read_gen(c, id, cat, &set);
    if (r != 0)
        return r;
    if (pkos_graph_required(cat, &required, why, sizeof why) != 0)
        return fail(c, "catalog: %s", why);
    if (pkos_graph_check(cat, set | required, why, sizeof why) != 0)
        return invalid(c, "generation %u: %s", id, why);
    return 0;
}

/* 0 with *out; 1 no `current` entry; 2 `current` exists but is broken (not a
 * symlink, target not exactly "generations/<id>", or the target is not an
 * existing directory); -1 I/O error. */
static int broken(struct ctx *c, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    report(c, fmt, ap);
    va_end(ap);
    return 2;
}

static int read_current(struct ctx *c, unsigned *out)
{
    char target[64];
    ssize_t n = readlinkat(c->statefd, CUR_LINK, target, sizeof target);
    if (n < 0) {
        if (errno == ENOENT)
            return 1;
        if (errno == EINVAL)
            return broken(c, CUR_LINK " is not a symbolic link");
        return fail(c, CUR_LINK ": %s", strerror(errno));
    }
    if ((size_t)n >= sizeof target)
        return broken(c, CUR_LINK ": target too long");
    target[n] = '\0';
    unsigned id;
    const char *prefix = GEN_DIR "/";
    size_t pl = strlen(prefix);
    if (strncmp(target, prefix, pl) != 0 || parse_id(target + pl, &id) != 0)
        return broken(c, CUR_LINK ": unexpected target '%s'", target);
    struct stat sb;
    int root;
    int r = open_gen_root(c, &root);
    if (r == 1)
        return broken(c, CUR_LINK ": generation %u does not exist", id);
    if (r != 0)
        return -1;
    r = fstatat(root, target + pl, &sb, AT_SYMLINK_NOFOLLOW);
    int e = errno;
    close(root);
    if (r != 0) {
        if (e == ENOENT || e == ENOTDIR)
            return broken(c, CUR_LINK ": generation %u does not exist", id);
        return fail(c, CUR_LINK ": generation %u: %s", id, strerror(e));
    }
    if (!S_ISDIR(sb.st_mode))
        return broken(c, CUR_LINK ": generation %u is not a directory", id);
    *out = id;
    return 0;
}

static int write_all(int fd, const char *p, size_t n)
{
    while (n > 0) {
        ssize_t w = write(fd, p, n);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (w == 0) {
            errno = EIO;
            return -1;
        }
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

/* Atomically points `current` at generations/<id> and makes it durable.
 * -1: `current` unchanged. -2: `current` replaced, but the fsync that makes it
 * durable failed (cannot be undone; the caller must not remove the target). */
static int set_current(struct ctx *c, unsigned id)
{
    char target[64];
    snprintf(target, sizeof target, GEN_DIR "/%u", id);
    if (unlinkat(c->statefd, CUR_TMP, 0) != 0 && errno != ENOENT)
        return fail(c, CUR_TMP ": %s", strerror(errno));
    if (symlinkat(target, c->statefd, CUR_TMP) != 0)
        return fail(c, CUR_TMP ": %s", strerror(errno));
    if (renameat(c->statefd, CUR_TMP, c->statefd, CUR_LINK) != 0) {
        int e = errno;
        unlinkat(c->statefd, CUR_TMP, 0);
        return fail(c, CUR_LINK ": %s", strerror(e));
    }
    if (fsync(c->statefd) != 0) {
        fail(c, "fsync: %s", strerror(errno));
        return -2;
    }
    return 0;
}

/* Removes generations/<name> holding at most a features file (best effort). */
static void remove_gen_dir(int genfd, const char *name)
{
    char rel[64];
    snprintf(rel, sizeof rel, "%s/features", name);
    unlinkat(genfd, rel, 0);
    unlinkat(genfd, name, AT_REMOVEDIR);
}

/* Creates generations/<id> with the canonical file for `set`. */
static int write_gen(struct ctx *c, int genfd, unsigned id, const struct pkos_catalog *cat,
                     pkos_set set)
{
    static char buf[PKOS_CATALOG_MAX * 64];
    size_t len = 0;
    char tmp[32], final[32];
    snprintf(tmp, sizeof tmp, "%u.tmp", id);
    snprintf(final, sizeof final, "%u", id);

    /* Catalog features are sorted by name, so index order is canonical order. */
    for (int i = 0; i < cat->n_feat; i++)
        if (set & (1ULL << i)) {
            size_t n = strlen(cat->feat[i].name);
            memcpy(buf + len, cat->feat[i].name, n);
            buf[len + n] = '\n';
            len += n + 1;
        }

    /* A leftover from an interrupted commit holds at most a features file. */
    remove_gen_dir(genfd, tmp);
    if (mkdirat(genfd, tmp, 0755) != 0) {
        if (errno == EEXIST)
            return fail(c, "leftover " GEN_DIR "/%s holds unexpected files; remove it", tmp);
        return fail(c, GEN_DIR "/%s: %s", tmp, strerror(errno));
    }
    int tmpfd = openat(genfd, tmp, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (tmpfd < 0) {
        int e = errno;
        remove_gen_dir(genfd, tmp);
        return fail(c, GEN_DIR "/%s: %s", tmp, strerror(e));
    }
    int fd = openat(tmpfd, "features", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    const char *step = "create";
    int e = 0;
    if (fd < 0) {
        e = errno;
    } else {
        if (write_all(fd, buf, len) != 0) {
            e = errno; step = "write";
        } else if (fsync(fd) != 0) {
            e = errno; step = "fsync";
        }
        if (close(fd) != 0 && e == 0) {
            e = errno; step = "close";
        }
    }
    if (e == 0 && fsync(tmpfd) != 0) {
        e = errno; step = "fsync";
    }
    close(tmpfd);
    if (e == 0 && renameat(genfd, tmp, genfd, final) != 0) {
        e = errno; step = "rename";
    }
    if (e != 0) {
        remove_gen_dir(genfd, tmp);
        return fail(c, "generation %u: %s: %s", id, step, strerror(e));
    }
    if (fsync(genfd) != 0) {
        e = errno;
        remove_gen_dir(genfd, final);
        return fail(c, "generation %u: fsync: %s", id, strerror(e));
    }
    return 0;
}

/* ---- public API ---------------------------------------------------------- */

int pkos_gen_current(const char *state_dir, unsigned *out_id, char *err, size_t errlen)
{
    struct ctx c;
    if (ctx_open(&c, state_dir, 0, err, errlen) != 0)
        return -1;
    int r = read_current(&c, out_id);
    ctx_close(&c);
    return r;
}

int pkos_gen_read(const char *state_dir, unsigned id, const struct pkos_catalog *cat,
                  pkos_set *out, char *err, size_t errlen)
{
    struct ctx c;
    if (ctx_open(&c, state_dir, 0, err, errlen) != 0)
        return -1;
    int r = read_gen(&c, id, cat, out);
    ctx_close(&c);
    return r;
}

int pkos_gen_valid(const char *state_dir, unsigned id, const struct pkos_catalog *cat,
                   char *err, size_t errlen)
{
    struct ctx c;
    if (ctx_open(&c, state_dir, 0, err, errlen) != 0)
        return -1;
    int r = valid_gen(&c, id, cat);
    ctx_close(&c);
    return r;
}

int pkos_gen_commit(const char *state_dir, const struct pkos_catalog *cat, pkos_set features,
                    unsigned *out_id, char *err, size_t errlen)
{
    struct ctx c;
    char why[256];
    pkos_set required;
    if (ctx_open(&c, state_dir, 1, err, errlen) != 0)
        return -1;
    int rc = -1;
    if (pkos_graph_required(cat, &required, why, sizeof why) != 0) {
        fail(&c, "catalog: %s", why);
        goto out;
    }
    /* Locked features and their dependencies always run, so they are stored.
     * The check also rejects bits outside the catalog ("잘못된 기능 집합입니다"). */
    features |= required;
    if (pkos_graph_check(cat, features, why, sizeof why) != 0) {
        fail(&c, "%s", why);
        goto out;
    }
    if (mkdirat(c.statefd, GEN_DIR, 0755) == 0) {
        if (fsync(c.statefd) != 0) {
            fail(&c, "fsync: %s", strerror(errno));
            goto out;
        }
    } else if (errno != EEXIST) {
        fail(&c, GEN_DIR ": %s", strerror(errno));
        goto out;
    }

    unsigned *ids;
    size_t n;
    if (collect_ids(&c, &ids, &n) != 0)
        goto out;
    unsigned last = n ? ids[n - 1] : 0;
    free(ids);
    if (last == ID_MAX) {
        fail(&c, "generation id overflow");
        goto out;
    }
    unsigned id = last + 1;

    int genfd;
    int gr = open_gen_root(&c, &genfd);
    if (gr == 1)
        fail(&c, GEN_DIR " disappeared");
    if (gr != 0)
        goto out;
    if (write_gen(&c, genfd, id, cat, features) != 0) {
        close(genfd);
        goto out;
    }
    int sr = set_current(&c, id);
    if (sr == -2) {
        close(genfd);
        goto out;
    }
    if (sr != 0) {
        /* Not current; do not leave a generation nobody asked to keep. */
        char final[32];
        snprintf(final, sizeof final, "%u", id);
        remove_gen_dir(genfd, final);
        fsync(genfd);
        close(genfd);
        goto out;
    }
    close(genfd);
    *out_id = id;
    rc = 0;
out:
    ctx_close(&c);
    return rc;
}

int pkos_gen_switch(const char *state_dir, unsigned id, const struct pkos_catalog *cat,
                    char *err, size_t errlen)
{
    struct ctx c;
    if (ctx_open(&c, state_dir, 1, err, errlen) != 0)
        return -1;
    int rc = -1;
    /* Never point current at something boot would reject. */
    if (valid_gen(&c, id, cat) == 0)
        rc = set_current(&c, id) == 0 ? 0 : -1;
    ctx_close(&c);
    return rc;
}

int pkos_gen_rollback(const char *state_dir, const struct pkos_catalog *cat, unsigned *out_id,
                      char *err, size_t errlen)
{
    struct ctx c;
    if (ctx_open(&c, state_dir, 1, err, errlen) != 0)
        return -1;
    int rc = -1;
    unsigned cur, *ids = NULL;
    size_t n;
    int r = read_current(&c, &cur);
    if (r == 1)
        fail(&c, "현재 세대가 없습니다");
    else if (r == 2) {
        char why[sizeof c.reason];
        memcpy(why, c.reason, sizeof why);
        fail(&c, "현재 세대 링크가 손상되었습니다 (%s)", why);
    }
    if (r != 0 || collect_ids(&c, &ids, &n) != 0)
        goto out;
    for (size_t i = n; i-- > 0;) {
        if (ids[i] >= cur)
            continue;
        int v = valid_gen(&c, ids[i], cat);
        if (v == 1)
            continue;          /* invalid: skip */
        if (v != 0)
            goto out;          /* error: do not guess past it */
        if (set_current(&c, ids[i]) == 0) {
            *out_id = ids[i];
            rc = 0;
        }
        goto out;
    }
    if (err && errlen)
        snprintf(err, errlen, "되돌릴 이전 세대가 없습니다");
    rc = 1;
out:
    free(ids);
    ctx_close(&c);
    return rc;
}

int pkos_gen_list(const char *state_dir, unsigned *ids, int max, char *err, size_t errlen)
{
    struct ctx c;
    unsigned *all;
    size_t n;
    if (ctx_open(&c, state_dir, 0, err, errlen) != 0)
        return -1;
    int rc = -1;
    if (collect_ids(&c, &all, &n) == 0) {
        if (max < 0 || n > (size_t)max) {
            fail(&c, "more than %d generations", max);
        } else {
            if (n)
                memcpy(ids, all, n * sizeof *all);
            rc = (int)n;
        }
        free(all);
    }
    ctx_close(&c);
    return rc;
}

int pkos_gen_latest_valid(const char *state_dir, const struct pkos_catalog *cat, unsigned *out_id,
                          char *err, size_t errlen)
{
    struct ctx c;
    unsigned *ids;
    size_t n;
    if (ctx_open(&c, state_dir, 0, err, errlen) != 0)
        return -1;
    if (collect_ids(&c, &ids, &n) != 0) {
        ctx_close(&c);
        return -1;
    }
    int rc = 1;
    for (size_t i = n; i-- > 0;) {
        int v = valid_gen(&c, ids[i], cat);
        if (v == 1)
            continue;
        if (v == 0)
            *out_id = ids[i];
        rc = v;
        break;
    }
    if (rc == 1)
        fail(&c, "유효한 세대가 없습니다");
    free(ids);
    ctx_close(&c);
    return rc;
}
