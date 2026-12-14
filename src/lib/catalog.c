/* SPDX-License-Identifier: MIT */
#include "catalog.h"
#include "graph.h"
#include "util.h"

#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fail(char *err, size_t errlen, const char *fmt, ...)
{
    if (err && errlen) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(err, errlen, fmt, ap);
        va_end(ap);
    }
    return -1;
}

/* Orders file names by their stem (the part before the extension), which is the
 * manifest name. Comparing whole file names is wrong: '-' (0x2d) sorts before
 * '.' (0x2e), so "log-agent.comp" < "log.comp" although "log" < "log-agent". */
static int cmp_stems(const void *a, const void *b)
{
    const char *x = *(char *const *)a, *y = *(char *const *)b;
    size_t nx = strcspn(x, "."), ny = strcspn(y, ".");
    int r = memcmp(x, y, nx < ny ? nx : ny);
    if (r != 0)
        return r;
    return (nx > ny) - (nx < ny);
}

/* Reads every "<stem><ext>" file in <root>/<sub>, sorted by name. Paths are
 * never concatenated for file system access (openat from `rootfd`), so long
 * paths cannot be silently truncated; `dir` is used for messages only. */
static int load_kind(int rootfd, const char *dir, const char *sub, const char *ext,
                     enum pkos_kind kind, struct pkos_manifest *arr, int *count,
                     char *err, size_t errlen)
{
    char shortbuf[PKOS_SHORT_PATH + 1];
    const char *shown = pkos_short_path(dir, shortbuf, sizeof shortbuf);
    char *names[PKOS_CATALOG_MAX + 1];
    int n = 0, rc = -1;
    size_t extlen = strlen(ext);
    struct dirent *de;

    int subfd = openat(rootfd, sub, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (subfd < 0)
        return fail(err, errlen, "%s/%s: %s", shown, sub, strerror(errno));
    DIR *d = fdopendir(subfd);
    if (!d) {
        int e = errno;
        close(subfd);
        return fail(err, errlen, "%s/%s: %s", shown, sub, strerror(e));
    }

    /* readdir() returns NULL both at the end and on error; only errno tells
     * them apart, so clear it before every call and check it afterwards. */
    for (;;) {
        errno = 0;
        if ((de = readdir(d)) == NULL) {
            if (errno != 0) {
                fail(err, errlen, "%s/%s: %s", shown, sub, strerror(errno));
                goto out;
            }
            break;
        }
        size_t len = strlen(de->d_name);
        if (de->d_name[0] == '.' || len <= extlen || strcmp(de->d_name + len - extlen, ext) != 0)
            continue;
        if (n == PKOS_CATALOG_MAX) {
            fail(err, errlen, "%s/%s: more than %d manifests", shown, sub, PKOS_CATALOG_MAX);
            goto out;
        }
        if (!(names[n] = strdup(de->d_name))) {
            fail(err, errlen, "%s/%s: out of memory", shown, sub);
            goto out;
        }
        n++;
    }
    qsort(names, (size_t)n, sizeof names[0], cmp_stems);

    for (int i = 0; i < n; i++) {
        char merr[256];
        size_t stem = strlen(names[i]) - extlen;
        if (pkos_manifest_loadat(dirfd(d), names[i], &arr[i], merr, sizeof merr) != 0) {
            fail(err, errlen, "%s/%s/%s: %s", shown, sub, names[i], merr);
            goto out;
        }
        if (arr[i].kind != kind) {
            fail(err, errlen, "%s/%s/%s: kind must be '%s'", shown, sub, names[i],
                 kind == PKOS_KIND_COMPONENT ? "component" : "feature");
            goto out;
        }
        if (strlen(arr[i].name) != stem || strncmp(arr[i].name, names[i], stem) != 0) {
            fail(err, errlen, "%s/%s/%s: name '%s' does not match file name", shown, sub, names[i],
                 arr[i].name);
            goto out;
        }
    }
    *count = n;
    rc = 0;
out:
    for (int i = 0; i < n; i++)
        free(names[i]);
    closedir(d);   /* also closes subfd */
    return rc;
}

static int validate(const struct pkos_catalog *c, char *err, size_t errlen)
{
    int owners[PKOS_CATALOG_MAX] = { 0 };

    for (int f = 0; f < c->n_feat; f++) {
        for (int k = 0; k < c->feat[f].n_components; k++) {
            int ci = pkos_catalog_comp_index(c, c->feat[f].components[k]);
            if (ci < 0)
                return fail(err, errlen, "feature '%s': unknown component '%s'",
                            c->feat[f].name, c->feat[f].components[k]);
            owners[ci]++;
        }
    }
    for (int i = 0; i < c->n_comp; i++) {
        if (owners[i] == 0)
            return fail(err, errlen, "component '%s' belongs to no feature", c->comp[i].name);
        if (owners[i] > 1)
            return fail(err, errlen, "component '%s' belongs to more than one feature", c->comp[i].name);
    }
    for (int i = 0; i < c->n_comp; i++)
        for (int p = 0; p < c->comp[i].n_provides; p++)
            for (int j = i + 1; j < c->n_comp; j++)
                for (int q = 0; q < c->comp[j].n_provides; q++)
                    if (strcmp(c->comp[i].provides[p], c->comp[j].provides[q]) == 0)
                        return fail(err, errlen, "interface '%s' provided by both '%s' and '%s'",
                                    c->comp[i].provides[p], c->comp[i].name, c->comp[j].name);

    pkos_set required;
    char why[256];
    if (pkos_graph_required(c, &required, why, sizeof why) != 0)
        return fail(err, errlen, "locked features cannot be satisfied: %s", why);

    int order[PKOS_CATALOG_MAX];
    pkos_set all = c->n_comp == 64 ? ~0ULL : (1ULL << c->n_comp) - 1;
    if (pkos_graph_start_order(c, all, order, NULL, PKOS_CATALOG_MAX) < 0)
        return fail(err, errlen, "dependency cycle between components");
    return 0;
}

int pkos_catalog_load(const char *system_dir, struct pkos_catalog *cat, char *err, size_t errlen)
{
    struct pkos_catalog *tmp = calloc(1, sizeof *tmp);
    int rc = -1;

    char shortbuf[PKOS_SHORT_PATH + 1];

    if (!tmp)
        return fail(err, errlen, "out of memory");
    int rootfd = open(system_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (rootfd < 0) {
        int e = errno;
        free(tmp);
        return fail(err, errlen, "%s: %s", pkos_short_path(system_dir, shortbuf, sizeof shortbuf),
                    strerror(e));
    }
    if (load_kind(rootfd, system_dir, "components", ".comp", PKOS_KIND_COMPONENT, tmp->comp,
                  &tmp->n_comp, err, errlen) == 0 &&
        load_kind(rootfd, system_dir, "features", ".feat", PKOS_KIND_FEATURE, tmp->feat,
                  &tmp->n_feat, err, errlen) == 0 &&
        validate(tmp, err, errlen) == 0) {
        memcpy(cat, tmp, sizeof *cat);
        rc = 0;
    }
    close(rootfd);
    free(tmp);
    return rc;
}

int pkos_catalog_comp_index(const struct pkos_catalog *c, const char *name)
{
    for (int i = 0; i < c->n_comp; i++)
        if (strcmp(c->comp[i].name, name) == 0)
            return i;
    return -1;
}

int pkos_catalog_feat_index(const struct pkos_catalog *c, const char *name)
{
    for (int i = 0; i < c->n_feat; i++)
        if (strcmp(c->feat[i].name, name) == 0)
            return i;
    return -1;
}

int pkos_catalog_feature_of(const struct pkos_catalog *c, int comp_index)
{
    if (comp_index < 0 || comp_index >= c->n_comp)
        return -1;
    for (int f = 0; f < c->n_feat; f++)
        for (int k = 0; k < c->feat[f].n_components; k++)
            if (strcmp(c->feat[f].components[k], c->comp[comp_index].name) == 0)
                return f;
    return -1;
}

int pkos_catalog_provider(const struct pkos_catalog *c, const char *iface)
{
    for (int i = 0; i < c->n_comp; i++)
        for (int p = 0; p < c->comp[i].n_provides; p++)
            if (strcmp(c->comp[i].provides[p], iface) == 0)
                return i;
    return -1;
}
