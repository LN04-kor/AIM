/* SPDX-License-Identifier: MIT */
#include "graph.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define BIT(i) (1ULL << (i))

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

static pkos_set mask(int n)
{
    return n >= 64 ? ~0ULL : BIT(n) - 1;
}

static int in_range(pkos_set s, int n)
{
    return (s & ~mask(n)) == 0;
}

/* Feature index providing `iface`, or -1 if no component provides it. */
static int provider_feature(const struct pkos_catalog *c, const char *iface)
{
    return pkos_catalog_feature_of(c, pkos_catalog_provider(c, iface));
}

pkos_set pkos_graph_components(const struct pkos_catalog *c, pkos_set features)
{
    pkos_set comps = 0;
    for (int f = 0; f < c->n_feat; f++) {
        if (!(features & BIT(f)))
            continue;
        for (int k = 0; k < c->feat[f].n_components; k++) {
            int ci = pkos_catalog_comp_index(c, c->feat[f].components[k]);
            if (ci >= 0)
                comps |= BIT(ci);
        }
    }
    return comps;
}

/* Smallest superset of `s` whose components' requirements are all provided
 * by features in the set. -1 if some requirement has no provider at all. */
static int close_deps(const struct pkos_catalog *c, pkos_set s, pkos_set *out, char *err, size_t errlen)
{
    pkos_set before;
    do {
        before = s;
        pkos_set comps = pkos_graph_components(c, s);
        for (int i = 0; i < c->n_comp; i++) {
            if (!(comps & BIT(i)))
                continue;
            for (int r = 0; r < c->comp[i].n_requires; r++) {
                int pf = provider_feature(c, c->comp[i].requires[r]);
                if (pf < 0)
                    return fail(err, errlen, "'%s' 부품이 필요로 하는 '%s'을(를) 제공하는 부품이 없습니다",
                                c->comp[i].name, c->comp[i].requires[r]);
                s |= BIT(pf);
            }
        }
    } while (s != before);
    *out = s;
    return 0;
}

int pkos_graph_required(const struct pkos_catalog *c, pkos_set *out, char *err, size_t errlen)
{
    pkos_set locked = 0;
    for (int f = 0; f < c->n_feat; f++)
        if (c->feat[f].locked)
            locked |= BIT(f);
    return close_deps(c, locked, out, err, errlen);
}

int pkos_graph_add(const struct pkos_catalog *c, pkos_set enabled, const char *feature,
                   pkos_set *out_new, pkos_set *out_added, char *err, size_t errlen)
{
    if (!in_range(enabled, c->n_feat))
        return fail(err, errlen, "잘못된 기능 집합입니다");
    int f = pkos_catalog_feat_index(c, feature);
    if (f < 0)
        return fail(err, errlen, "알 수 없는 기능: %s", feature);
    if (enabled & BIT(f))
        return fail(err, errlen, "이미 활성화된 기능입니다: %s", feature);

    pkos_set s;
    if (close_deps(c, enabled | BIT(f), &s, err, errlen) != 0)
        return -1;

    *out_new = s;
    *out_added = s & ~enabled & ~BIT(f);
    return 0;
}

/* Does feature g use an interface provided by a feature in `removed`? */
static int depends_on(const struct pkos_catalog *c, int g, pkos_set removed)
{
    for (int k = 0; k < c->feat[g].n_components; k++) {
        int ci = pkos_catalog_comp_index(c, c->feat[g].components[k]);
        if (ci < 0)
            continue;
        for (int r = 0; r < c->comp[ci].n_requires; r++) {
            int pf = provider_feature(c, c->comp[ci].requires[r]);
            if (pf >= 0 && pf != g && (removed & BIT(pf)))
                return 1;
        }
    }
    return 0;
}

int pkos_graph_remove(const struct pkos_catalog *c, pkos_set enabled, const char *feature,
                      pkos_set *out_new, pkos_set *out_impacted, char *err, size_t errlen)
{
    if (!in_range(enabled, c->n_feat))
        return fail(err, errlen, "잘못된 기능 집합입니다");
    int f = pkos_catalog_feat_index(c, feature);
    if (f < 0)
        return fail(err, errlen, "알 수 없는 기능: %s", feature);
    if (!(enabled & BIT(f)))
        return fail(err, errlen, "활성화되지 않은 기능입니다: %s", feature);
    if (c->feat[f].locked)
        return fail(err, errlen, "'%s' 기능은 잠겨 있어 제거할 수 없습니다", feature);

    pkos_set removed = BIT(f), s = enabled & ~BIT(f);
    int changed;
    do {
        changed = 0;
        for (int g = 0; g < c->n_feat; g++) {
            if ((s & BIT(g)) && depends_on(c, g, removed)) {
                s &= ~BIT(g);
                removed |= BIT(g);
                changed = 1;
            }
        }
    } while (changed);

    pkos_set impacted = removed & ~BIT(f);
    for (int g = 0; g < c->n_feat; g++)
        if ((impacted & BIT(g)) && c->feat[g].locked)
            return fail(err, errlen, "잠긴 기능 '%s'이(가) 이 기능에 의존합니다", c->feat[g].name);

    *out_new = s;
    *out_impacted = impacted;
    return 0;
}

int pkos_graph_check(const struct pkos_catalog *c, pkos_set enabled, char *err, size_t errlen)
{
    if (!in_range(enabled, c->n_feat))
        return fail(err, errlen, "잘못된 기능 집합입니다");
    pkos_set comps = pkos_graph_components(c, enabled);
    for (int i = 0; i < c->n_comp; i++) {
        if (!(comps & BIT(i)))
            continue;
        for (int r = 0; r < c->comp[i].n_requires; r++) {
            int p = pkos_catalog_provider(c, c->comp[i].requires[r]);
            if (p < 0 || !(comps & BIT(p)))
                return fail(err, errlen,
                            "'%s' 부품이 필요로 하는 '%s'을(를) 제공하는 기능이 활성화되어 있지 않습니다",
                            c->comp[i].name, c->comp[i].requires[r]);
        }
    }
    return 0;
}

int pkos_graph_start_order(const struct pkos_catalog *c, pkos_set comps, int *order, int *level, int max)
{
    if (!in_range(comps, c->n_comp) || __builtin_popcountll(comps) > max)
        return -1;

    /* Peel the set in layers: a component joins the current layer once all of
     * its in-set providers sit in earlier layers. This yields the longest-path
     * level; each layer is emitted in index (= name) order. */
    int tmp_order[64], tmp_level[64];   /* outputs are written only on success */
    pkos_set remaining = comps;
    int count = 0;
    for (int lv = 0; remaining; lv++) {
        pkos_set layer = 0;
        for (int i = 0; i < c->n_comp; i++) {
            if (!(remaining & BIT(i)))
                continue;
            int ready = 1;
            for (int r = 0; r < c->comp[i].n_requires && ready; r++) {
                int p = pkos_catalog_provider(c, c->comp[i].requires[r]);
                if (p >= 0 && (remaining & BIT(p)))
                    ready = 0;   /* provider not placed in an earlier layer (or itself) */
            }
            if (ready)
                layer |= BIT(i);
        }
        if (!layer)
            return -1;   /* cycle */
        for (int i = 0; i < c->n_comp; i++) {
            if (!(layer & BIT(i)))
                continue;
            tmp_order[count] = i;
            tmp_level[count] = lv;
            count++;
        }
        remaining &= ~layer;
    }
    memcpy(order, tmp_order, (size_t)count * sizeof *order);
    if (level)
        memcpy(level, tmp_level, (size_t)count * sizeof *level);
    return count;
}
