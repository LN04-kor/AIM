/* SPDX-License-Identifier: MIT */
#include <dirent.h>
#include <limits.h>
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include "check.h"
#include "../../src/lib/catalog.h"
#include "../../src/lib/graph.h"

#define FIXTURE "tests/fixtures/catalog-basic"

static struct pkos_catalog *cat;
static char err[512];

/* ---- readdir fault injection (linked with -Wl,--wrap=readdir) ------------ */

struct dirent *__real_readdir(DIR *);
static int readdir_fail_after = -1;   /* -1: never fail */
static int readdir_calls;

struct dirent *__wrap_readdir(DIR *d)
{
    if (readdir_fail_after >= 0 && readdir_calls++ >= readdir_fail_after) {
        errno = EIO;
        return NULL;
    }
    return __real_readdir(d);
}

static void inject_readdir_failure(int after_calls)
{
    readdir_calls = 0;
    readdir_fail_after = after_calls;
}

/* ---- helpers ------------------------------------------------------------ */

static int fi(const char *name) { return pkos_catalog_feat_index(cat, name); }
static int ci(const char *name) { return pkos_catalog_comp_index(cat, name); }

/* Feature set from a NULL-terminated list of names. */
static pkos_set fset(const char *first, ...)
{
    pkos_set s = 0;
    va_list ap;
    va_start(ap, first);
    for (const char *n = first; n; n = va_arg(ap, const char *)) {
        int i = fi(n);
        if (i < 0) {
            fprintf(stderr, "fset: unknown feature %s\n", n);
            abort();
        }
        s |= 1ULL << i;
    }
    va_end(ap);
    return s;
}

static pkos_set cset(const char *first, ...)
{
    pkos_set s = 0;
    va_list ap;
    va_start(ap, first);
    for (const char *n = first; n; n = va_arg(ap, const char *)) {
        int i = ci(n);
        if (i < 0) {
            fprintf(stderr, "cset: unknown component %s\n", n);
            abort();
        }
        s |= 1ULL << i;
    }
    va_end(ap);
    return s;
}

/* Invariant promised by catalog.h: names strictly ascending in byte order. */
static void check_sorted(void)
{
    for (int i = 1; i < cat->n_comp; i++)
        CHECK(strcmp(cat->comp[i - 1].name, cat->comp[i].name) < 0);
    for (int i = 1; i < cat->n_feat; i++)
        CHECK(strcmp(cat->feat[i - 1].name, cat->feat[i].name) < 0);
}

static void load_fixture(void)
{
    err[0] = '\0';
    if (pkos_catalog_load(FIXTURE, cat, err, sizeof err) != 0) {
        fprintf(stderr, "cannot load fixture: %s\n", err);
        abort();
    }
    check_sorted();
}

static char tmpdir[64];

static void write_file(const char *rel, const char *text)
{
    char path[256];
    snprintf(path, sizeof path, "%s/%s", tmpdir, rel);
    FILE *f = fopen(path, "w");
    if (!f) { perror(path); abort(); }
    fputs(text, f);
    fclose(f);
}

static void new_tmp_catalog(void)
{
    char sub[128];
    strcpy(tmpdir, "/tmp/pkos-cat-XXXXXX");
    if (!mkdtemp(tmpdir)) { perror("mkdtemp"); abort(); }
    snprintf(sub, sizeof sub, "%s/components", tmpdir);
    mkdir(sub, 0755);
    snprintf(sub, sizeof sub, "%s/features", tmpdir);
    mkdir(sub, 0755);
}

static void comp(const char *name, const char *provides, const char *requires)
{
    char rel[128], text[512];
    snprintf(rel, sizeof rel, "components/%s.comp", name);
    snprintf(text, sizeof text,
             "kind = component\nname = %s\nversion = 1\nexec = /pkos/bin/%s\nprovides = %s\nrequires = %s\n",
             name, name, provides, requires);
    write_file(rel, text);
}

static void feat(const char *name, const char *components, int locked)
{
    char rel[128], text[512];
    snprintf(rel, sizeof rel, "features/%s.feat", name);
    snprintf(text, sizeof text, "kind = feature\nname = %s\ntitle = %s\ncomponents = %s\nlocked = %s\n",
             name, name, components, locked ? "yes" : "no");
    write_file(rel, text);
}

static int load_tmp(void)
{
    char cmd[128];
    err[0] = '\0';
    int r = pkos_catalog_load(tmpdir, cat, err, sizeof err);
    if (r == 0)
        check_sorted();
    snprintf(cmd, sizeof cmd, "rm -rf %s", tmpdir);
    if (system(cmd) != 0)
        abort();
    return r;
}

static void make_many_features(int n);

/* ---- catalog ------------------------------------------------------------ */

static void test_load_sorted(void)
{
    load_fixture();
    CHECK_EQ(cat->n_feat, 4);
    CHECK_STREQ(cat->feat[0].name, "core");
    CHECK_STREQ(cat->feat[1].name, "diagnostics");
    CHECK_STREQ(cat->feat[2].name, "logging");
    CHECK_STREQ(cat->feat[3].name, "time");
    CHECK_EQ(cat->n_comp, 3);
    CHECK_STREQ(cat->comp[0].name, "clockd");
    CHECK_STREQ(cat->comp[1].name, "logd");
    CHECK_STREQ(cat->comp[2].name, "probe");
    CHECK_EQ(pkos_catalog_provider(cat, "time.now@1"), ci("clockd"));
}

static void test_sorted_by_name_not_file_name(void)
{
    /* '-' (0x2d) sorts before '.' (0x2e): file order would be
     * log-agent.comp, log.comp, log1.comp but name order is log, log-agent, log1. */
    new_tmp_catalog();
    comp("log-agent", "", "");
    comp("log", "", "");
    comp("log1", "", "");
    feat("net-tools", "log-agent", 0);
    feat("net", "log", 0);
    feat("net1", "log1", 0);
    CHECK_EQ(load_tmp(), 0);
    CHECK_STREQ(cat->comp[0].name, "log");
    CHECK_STREQ(cat->comp[1].name, "log-agent");
    CHECK_STREQ(cat->comp[2].name, "log1");
    CHECK_STREQ(cat->feat[0].name, "net");
    CHECK_STREQ(cat->feat[1].name, "net-tools");
    CHECK_STREQ(cat->feat[2].name, "net1");
}

static void test_lookups(void)
{
    load_fixture();
    CHECK_EQ(ci("nope"), -1);
    CHECK_EQ(fi("nope"), -1);
    CHECK_EQ(pkos_catalog_feature_of(cat, ci("clockd")), fi("time"));
    CHECK_EQ(pkos_catalog_feature_of(cat, ci("probe")), fi("diagnostics"));
    CHECK_EQ(pkos_catalog_feature_of(cat, -1), -1);
    CHECK_EQ(pkos_catalog_feature_of(cat, cat->n_comp), -1);
    CHECK_EQ(pkos_catalog_provider(cat, "log.write@1"), ci("logd"));
    CHECK_EQ(pkos_catalog_provider(cat, "log.write@2"), -1);
}

static void test_system_catalog_matches_fixture(void)
{
    struct pkos_catalog *sys = calloc(1, sizeof *sys);
    load_fixture();
    CHECK_EQ(pkos_catalog_load("system", sys, err, sizeof err), 0);
    CHECK(memcmp(sys, cat, sizeof *sys) == 0);
    free(sys);
}

static void test_catalog_missing_dir(void)
{
    CHECK_EQ(pkos_catalog_load("/nonexistent/pkos", cat, err, sizeof err), -1);
    CHECK(strstr(err, "/nonexistent/pkos") != NULL);
}

static void test_catalog_readdir_error_is_an_error(void)
{
    /* readdir() returns NULL both at the end and on error; an error after the
     * first entries must not be mistaken for a complete (partial) listing. */
    struct pkos_catalog *before = malloc(sizeof *before);
    load_fixture();
    memcpy(before, cat, sizeof *cat);
    inject_readdir_failure(2);
    err[0] = '\0';
    CHECK_EQ(pkos_catalog_load(FIXTURE, cat, err, sizeof err), -1);
    inject_readdir_failure(-1);
    CHECK(strstr(err, FIXTURE "/components") != NULL);
    CHECK(strstr(err, strerror(EIO)) != NULL);
    CHECK(memcmp(before, cat, sizeof *cat) == 0);
    free(before);
}

static void test_catalog_readdir_error_in_features_dir(void)
{
    /* components/ has 5 entries (., .., 3 files) + end-of-dir; fail inside features/. */
    inject_readdir_failure(6 + 2);
    err[0] = '\0';
    CHECK_EQ(pkos_catalog_load(FIXTURE, cat, err, sizeof err), -1);
    inject_readdir_failure(-1);
    CHECK(strstr(err, FIXTURE "/features") != NULL);
}

static void test_catalog_readdir_error_with_valid_partial_listing(void)
{
    /* Worst case: every subset of these features is a valid catalog, so a
     * truncated listing would pass all other validation. components/ is empty
     * (".", "..", end = 3 calls); fail after 3 more calls inside features/. */
    make_many_features(5);
    inject_readdir_failure(3 + 3);
    int r = load_tmp();
    inject_readdir_failure(-1);
    CHECK_EQ(r, -1);
    CHECK(strstr(err, "/features") != NULL);
    CHECK(strstr(err, strerror(EIO)) != NULL);
}

/* Creates base/<segments of 'd'> so that the final path has exactly `len` bytes. */
static void make_long_dir(char *out, size_t cap, const char *base, size_t len)
{
    size_t n = (size_t)snprintf(out, cap, "%s", base);
    while (n < len) {
        size_t seg = len - n - 1;          /* "/" + name */
        if (seg > 200) seg = 200;
        if (seg == 0) { seg = 1; }
        out[n++] = '/';
        memset(out + n, 'd', seg);
        n += seg;
        out[n] = '\0';
        if (mkdir(out, 0755) != 0) { perror("mkdir long"); abort(); }
    }
}

static void write_at(const char *dir, const char *rel, const char *text)
{
    char path[PATH_MAX + 64];
    snprintf(path, sizeof path, "%s/%s", dir, rel);
    FILE *f = fopen(path, "w");
    if (!f) { perror(path); abort(); }
    fputs(text, f);
    fclose(f);
}

static void mkdir_at(const char *dir, const char *rel)
{
    char path[PATH_MAX + 64];
    snprintf(path, sizeof path, "%s/%s", dir, rel);
    if (mkdir(path, 0755) != 0) { perror(path); abort(); }
}

static void rm_rf(const char *dir)
{
    char cmd[64];
    snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
    if (system(cmd) != 0) abort();
}

static void small_catalog_at(const char *dir)
{
    mkdir_at(dir, "components");
    mkdir_at(dir, "features");
    write_at(dir, "components/real.comp", "kind = component\nname = real\nversion = 1\nexec = /x\n");
    write_at(dir, "features/realf.feat", "kind = feature\nname = realf\ntitle = R\ncomponents = real\n");
}

static void test_catalog_long_path_loads_correctly(void)
{
    static char dir[PATH_MAX];
    char base[] = "/tmp/pkos-long-XXXXXX";
    if (!mkdtemp(base)) abort();
    make_long_dir(dir, sizeof dir, base, 700);
    small_catalog_at(dir);
    err[0] = '\0';
    CHECK_EQ(pkos_catalog_load(dir, cat, err, sizeof err), 0);
    CHECK_EQ(cat->n_comp, 1);
    CHECK_STREQ(cat->comp[0].name, "real");
    rm_rf(base);
}

static void test_catalog_long_path_never_reads_truncated_path(void)
{
    /* Choose the length so that "<dir>/components" cut at 511 bytes ends in
     * "<dir>/compo", and plant a decoy catalog there. A loader that truncates
     * paths would read the decoy; a correct one reads the real files. */
    static char dir[PATH_MAX];
    char base[] = "/tmp/pkos-trunc-XXXXXX";
    if (!mkdtemp(base)) abort();
    make_long_dir(dir, sizeof dir, base, 511 - strlen("/compo"));
    small_catalog_at(dir);
    mkdir_at(dir, "compo");
    write_at(dir, "compo/decoy.comp", "kind = component\nname = decoy\nversion = 1\nexec = /x\n");
    mkdir_at(dir, "featu");
    write_at(dir, "featu/decoyf.feat", "kind = feature\nname = decoyf\ntitle = D\ncomponents = decoy\n");
    err[0] = '\0';
    CHECK_EQ(pkos_catalog_load(dir, cat, err, sizeof err), 0);
    CHECK_EQ(cat->n_comp, 1);
    CHECK_STREQ(cat->comp[0].name, "real");
    CHECK_STREQ(cat->feat[0].name, "realf");
    rm_rf(base);
}

static void test_catalog_path_over_kernel_limit_is_an_error(void)
{
    static char dir[PATH_MAX + 512];
    memset(dir, 'x', PATH_MAX + 100);
    dir[0] = '/';
    dir[PATH_MAX + 100] = '\0';
    CHECK_EQ(pkos_catalog_load(dir, cat, err, sizeof err), -1);
    CHECK(strstr(err, strerror(ENAMETOOLONG)) != NULL);
}

static void test_catalog_rejects_duplicate_provider(void)
{
    new_tmp_catalog();
    comp("a", "x@1", "");
    comp("b", "x@1", "");
    feat("f", "a b", 0);
    CHECK_EQ(load_tmp(), -1);
    CHECK(strstr(err, "x@1") != NULL);
}

static void test_catalog_rejects_orphan_component(void)
{
    new_tmp_catalog();
    comp("a", "", "");
    comp("lonely", "", "");
    feat("f", "a", 0);
    CHECK_EQ(load_tmp(), -1);
    CHECK(strstr(err, "lonely") != NULL);
}

static void test_catalog_rejects_component_in_two_features(void)
{
    new_tmp_catalog();
    comp("a", "", "");
    feat("f", "a", 0);
    feat("g", "a", 0);
    CHECK_EQ(load_tmp(), -1);
    CHECK(strstr(err, "'a'") != NULL);
}

static void test_catalog_rejects_unknown_component_in_feature(void)
{
    new_tmp_catalog();
    comp("a", "", "");
    feat("f", "a ghost", 0);
    CHECK_EQ(load_tmp(), -1);
    CHECK(strstr(err, "ghost") != NULL);
}

static void test_catalog_rejects_name_mismatch(void)
{
    new_tmp_catalog();
    write_file("components/a.comp", "kind = component\nname = b\nversion = 1\nexec = /x\n");
    feat("f", "b", 0);
    CHECK_EQ(load_tmp(), -1);
    CHECK(strstr(err, "a.comp") != NULL);
}

static void test_catalog_rejects_wrong_kind_in_dir(void)
{
    new_tmp_catalog();
    write_file("components/f.comp", "kind = feature\nname = f\ntitle = F\ncomponents =\n");
    CHECK_EQ(load_tmp(), -1);
    CHECK(strstr(err, "f.comp") != NULL);
}

static void test_catalog_reports_manifest_error_with_path(void)
{
    new_tmp_catalog();
    write_file("components/a.comp", "kind = component\nname = a\nbogus = 1\n");
    CHECK_EQ(load_tmp(), -1);
    CHECK(strstr(err, "components/a.comp") != NULL);
    CHECK(strstr(err, "line 3:") != NULL);
}

static void test_catalog_rejects_dependency_cycle(void)
{
    new_tmp_catalog();
    comp("a", "x@1", "y@1");
    comp("b", "y@1", "x@1");
    feat("f", "a", 0);
    feat("g", "b", 0);
    CHECK_EQ(load_tmp(), -1);
    CHECK(strstr(err, "cycle") != NULL);
}

static void test_catalog_rejects_self_dependency(void)
{
    new_tmp_catalog();
    comp("a", "x@1", "x@1");
    feat("f", "a", 0);
    CHECK_EQ(load_tmp(), -1);
    CHECK(strstr(err, "cycle") != NULL);
}

static void test_catalog_ignores_other_files(void)
{
    new_tmp_catalog();
    comp("a", "", "");
    feat("f", "a", 0);
    write_file("components/README", "not a manifest");
    write_file("components/a.comp~", "editor backup");
    write_file("components/.hidden.comp", "garbage");
    write_file("features/notes.txt", "garbage");
    CHECK_EQ(load_tmp(), 0);
    CHECK_EQ(cat->n_comp, 1);
    CHECK_EQ(cat->n_feat, 1);
}

static void test_catalog_allows_unprovided_requires(void)
{
    /* A missing provider is not a catalog error: only enabling it fails. */
    new_tmp_catalog();
    comp("a", "", "missing@1");
    feat("f", "a", 0);
    CHECK_EQ(load_tmp(), 0);
}

static void make_many_features(int n)
{
    char name[16];
    new_tmp_catalog();
    for (int i = 0; i < n; i++) {
        snprintf(name, sizeof name, "f%02d", i);
        feat(name, "", 0);
    }
}

static void test_catalog_64_features_ok_65_rejected(void)
{
    make_many_features(64);
    CHECK_EQ(load_tmp(), 0);
    CHECK_EQ(cat->n_feat, 64);
    make_many_features(65);
    CHECK_EQ(load_tmp(), -1);
    CHECK(strstr(err, "features: more than 64 manifests") != NULL);
}

static void make_many_components(int n)
{
    /* At most 16 components per feature (manifest list limit). */
    char name[16], list[5][256] = { "", "", "", "", "" }, fname[16];
    new_tmp_catalog();
    for (int i = 0; i < n; i++) {
        snprintf(name, sizeof name, "c%02d", i);
        comp(name, "", "");
        strcat(list[i / 16], name);
        strcat(list[i / 16], " ");
    }
    for (int k = 0; k <= (n - 1) / 16; k++) {
        snprintf(fname, sizeof fname, "g%d", k);
        feat(fname, list[k], 0);
    }
}

static void test_catalog_64_components_ok_65_rejected(void)
{
    make_many_components(64);
    CHECK_EQ(load_tmp(), 0);
    CHECK_EQ(cat->n_comp, 64);
    make_many_components(65);
    CHECK_EQ(load_tmp(), -1);
    CHECK(strstr(err, "components: more than 64 manifests") != NULL);
}

static void test_catalog_error_leaves_output_untouched(void)
{
    struct pkos_catalog *before = malloc(sizeof *before);
    load_fixture();
    memcpy(before, cat, sizeof *cat);
    new_tmp_catalog();
    comp("a", "", "");          /* orphan: load fails after reading files */
    CHECK_EQ(load_tmp(), -1);
    CHECK(memcmp(before, cat, sizeof *cat) == 0);
    free(before);
}

/* ---- graph: remove ------------------------------------------------------ */

static pkos_set all_features(void) { return fset("core", "logging", "time", "diagnostics", NULL); }

static void test_remove_transitive(void)
{
    pkos_set nw = 0, imp = 0;
    load_fixture();
    CHECK_EQ(pkos_graph_remove(cat, all_features(), "logging", &nw, &imp, err, sizeof err), 0);
    CHECK_EQ(imp, fset("time", "diagnostics", NULL));
    CHECK_EQ(nw, fset("core", NULL));
}

static void test_remove_leaf(void)
{
    pkos_set nw = 0, imp = 1;
    load_fixture();
    CHECK_EQ(pkos_graph_remove(cat, all_features(), "diagnostics", &nw, &imp, err, sizeof err), 0);
    CHECK_EQ(imp, 0);
    CHECK_EQ(nw, fset("core", "logging", "time", NULL));
}

static void test_remove_middle(void)
{
    pkos_set nw = 0, imp = 0;
    load_fixture();
    CHECK_EQ(pkos_graph_remove(cat, all_features(), "time", &nw, &imp, err, sizeof err), 0);
    CHECK_EQ(imp, fset("diagnostics", NULL));
    CHECK_EQ(nw, fset("core", "logging", NULL));
}

static void test_remove_locked(void)
{
    pkos_set nw = 0, imp = 0;
    load_fixture();
    CHECK_EQ(pkos_graph_remove(cat, all_features(), "core", &nw, &imp, err, sizeof err), -1);
    CHECK_STREQ(err, "'core' 기능은 잠겨 있어 제거할 수 없습니다");
}

static void test_remove_blocked_by_locked_dependent(void)
{
    pkos_set nw = 0, imp = 0;
    new_tmp_catalog();
    comp("store", "store.put@1", "");
    comp("shell", "", "store.put@1");
    feat("storage", "store", 0);
    feat("base", "shell", 1);
    CHECK_EQ(load_tmp(), 0);
    CHECK_EQ(pkos_graph_remove(cat, fset("storage", "base", NULL), "storage", &nw, &imp, err, sizeof err), -1);
    CHECK_STREQ(err, "잠긴 기능 'base'이(가) 이 기능에 의존합니다");
}

static void test_remove_unknown_and_inactive(void)
{
    pkos_set nw = 0, imp = 0;
    load_fixture();
    CHECK_EQ(pkos_graph_remove(cat, all_features(), "ghost", &nw, &imp, err, sizeof err), -1);
    CHECK_STREQ(err, "알 수 없는 기능: ghost");
    CHECK_EQ(pkos_graph_remove(cat, fset("core", NULL), "logging", &nw, &imp, err, sizeof err), -1);
    CHECK_STREQ(err, "활성화되지 않은 기능입니다: logging");
}

static void test_remove_ignores_preexisting_breakage(void)
{
    /* time is already broken (logging missing); removing diagnostics must not blame it. */
    pkos_set nw = 0, imp = 1;
    load_fixture();
    CHECK_EQ(pkos_graph_remove(cat, fset("core", "time", "diagnostics", NULL), "diagnostics",
                               &nw, &imp, err, sizeof err), 0);
    CHECK_EQ(imp, 0);
    CHECK_EQ(nw, fset("core", "time", NULL));
}

static void test_remove_error_leaves_outputs_untouched(void)
{
    pkos_set nw = 0x1234, imp = 0x5678;
    load_fixture();
    CHECK_EQ(pkos_graph_remove(cat, all_features(), "core", &nw, &imp, err, sizeof err), -1);
    CHECK_EQ(nw, 0x1234);
    CHECK_EQ(imp, 0x5678);
}

/* ---- graph: add --------------------------------------------------------- */

static void test_add_closure(void)
{
    pkos_set nw = 0, added = 0;
    load_fixture();
    CHECK_EQ(pkos_graph_add(cat, fset("core", NULL), "diagnostics", &nw, &added, err, sizeof err), 0);
    CHECK_EQ(added, fset("logging", "time", NULL));
    CHECK_EQ(nw, all_features());
}

static void test_add_without_extra(void)
{
    pkos_set nw = 0, added = 1;
    load_fixture();
    CHECK_EQ(pkos_graph_add(cat, fset("core", "logging", NULL), "time", &nw, &added, err, sizeof err), 0);
    CHECK_EQ(added, 0);
    CHECK_EQ(nw, fset("core", "logging", "time", NULL));
}

static void test_add_unknown_and_active(void)
{
    pkos_set nw = 0, added = 0;
    load_fixture();
    CHECK_EQ(pkos_graph_add(cat, fset("core", NULL), "ghost", &nw, &added, err, sizeof err), -1);
    CHECK_STREQ(err, "알 수 없는 기능: ghost");
    CHECK_EQ(pkos_graph_add(cat, all_features(), "time", &nw, &added, err, sizeof err), -1);
    CHECK_STREQ(err, "이미 활성화된 기능입니다: time");
}

static void test_add_missing_provider(void)
{
    pkos_set nw = 0x11, added = 0x22;
    new_tmp_catalog();
    comp("a", "", "missing@1");
    feat("f", "a", 0);
    CHECK_EQ(load_tmp(), 0);
    CHECK_EQ(pkos_graph_add(cat, 0, "f", &nw, &added, err, sizeof err), -1);
    CHECK_STREQ(err, "'a' 부품이 필요로 하는 'missing@1'을(를) 제공하는 부품이 없습니다");
    CHECK_EQ(nw, 0x11);
    CHECK_EQ(added, 0x22);
}

/* ---- graph: check, components, order ------------------------------------ */

static void test_check(void)
{
    load_fixture();
    CHECK_EQ(pkos_graph_check(cat, all_features(), err, sizeof err), 0);
    CHECK_EQ(pkos_graph_check(cat, 0, err, sizeof err), 0);
    CHECK_EQ(pkos_graph_check(cat, fset("core", "logging", NULL), err, sizeof err), 0);
    CHECK_EQ(pkos_graph_check(cat, fset("core", "time", NULL), err, sizeof err), -1);
    CHECK_STREQ(err, "'clockd' 부품이 필요로 하는 'log.write@1'을(를) 제공하는 기능이 활성화되어 있지 않습니다");
}

static void test_rejects_bits_outside_catalog(void)
{
    pkos_set nw, other, bogus = all_features() | (1ULL << 40);
    load_fixture();
    CHECK_EQ(pkos_graph_check(cat, bogus, err, sizeof err), -1);
    CHECK_EQ(pkos_graph_add(cat, fset("core", NULL) | (1ULL << 63), "time", &nw, &other, err, sizeof err), -1);
    CHECK_EQ(pkos_graph_remove(cat, bogus, "time", &nw, &other, err, sizeof err), -1);
}

static void test_components(void)
{
    load_fixture();
    CHECK_EQ(pkos_graph_components(cat, fset("time", "diagnostics", NULL)), cset("clockd", "probe", NULL));
    CHECK_EQ(pkos_graph_components(cat, fset("core", NULL)), 0);
    CHECK_EQ(pkos_graph_components(cat, 0), 0);
}

static void test_start_order(void)
{
    int order[8], level[8];
    load_fixture();
    CHECK_EQ(pkos_graph_start_order(cat, cset("clockd", "logd", "probe", NULL), order, level, 8), 3);
    CHECK_EQ(order[0], ci("logd"));   CHECK_EQ(level[0], 0);
    CHECK_EQ(order[1], ci("clockd")); CHECK_EQ(level[1], 1);
    CHECK_EQ(order[2], ci("probe"));  CHECK_EQ(level[2], 2);
}

static void test_start_order_levels_not_greedy(void)
{
    /* a, c have no dependencies; b needs a. Levels give a, c | b.
     * (A greedy "smallest ready name" order would give a, b, c.) */
    int order[8], level[8];
    new_tmp_catalog();
    comp("a", "pa@1", "");
    comp("b", "", "pa@1");
    comp("c", "", "");
    feat("f", "a b c", 0);
    CHECK_EQ(load_tmp(), 0);
    CHECK_EQ(pkos_graph_start_order(cat, cset("a", "b", "c", NULL), order, level, 8), 3);
    CHECK_EQ(order[0], ci("a")); CHECK_EQ(level[0], 0);
    CHECK_EQ(order[1], ci("c")); CHECK_EQ(level[1], 0);
    CHECK_EQ(order[2], ci("b")); CHECK_EQ(level[2], 1);
}

static void test_start_order_longest_path(void)
{
    /* t needs r directly and through m: its level is 2 (longest path), not 1. */
    int order[8], level[8];
    new_tmp_catalog();
    comp("r", "x@1", "");
    comp("m", "y@1", "x@1");
    comp("t", "", "x@1 y@1");
    comp("s", "", "");
    feat("f", "m r s t", 0);
    CHECK_EQ(load_tmp(), 0);
    CHECK_EQ(pkos_graph_start_order(cat, cset("m", "r", "s", "t", NULL), order, level, 8), 4);
    CHECK_EQ(order[0], ci("r")); CHECK_EQ(level[0], 0);
    CHECK_EQ(order[1], ci("s")); CHECK_EQ(level[1], 0);
    CHECK_EQ(order[2], ci("m")); CHECK_EQ(level[2], 1);
    CHECK_EQ(order[3], ci("t")); CHECK_EQ(level[3], 2);
}

static void test_start_order_subset(void)
{
    /* logd is outside the set (assumed already running): clockd becomes level 0. */
    int order[8], level[8];
    load_fixture();
    CHECK_EQ(pkos_graph_start_order(cat, cset("probe", "clockd", NULL), order, level, 8), 2);
    CHECK_EQ(order[0], ci("clockd")); CHECK_EQ(level[0], 0);
    CHECK_EQ(order[1], ci("probe"));  CHECK_EQ(level[1], 1);
}

static void test_start_order_ties_by_name(void)
{
    int order[8], level[8];
    new_tmp_catalog();
    comp("z", "p@1", "");
    comp("a", "", "p@1");
    comp("m", "", "");
    feat("f", "a m z", 0);
    CHECK_EQ(load_tmp(), 0);
    CHECK_EQ(pkos_graph_start_order(cat, cset("a", "m", "z", NULL), order, level, 8), 3);
    CHECK_EQ(order[0], ci("m")); CHECK_EQ(level[0], 0);
    CHECK_EQ(order[1], ci("z")); CHECK_EQ(level[1], 0);
    CHECK_EQ(order[2], ci("a")); CHECK_EQ(level[2], 1);
}

static void test_start_order_level_optional(void)
{
    int order[8];
    load_fixture();
    CHECK_EQ(pkos_graph_start_order(cat, cset("clockd", "logd", "probe", NULL), order, NULL, 8), 3);
    CHECK_EQ(order[2], ci("probe"));
}

static void test_start_order_empty_set(void)
{
    int order[1];
    load_fixture();
    CHECK_EQ(pkos_graph_start_order(cat, 0, order, NULL, 0), 0);
}

static void test_start_order_max_too_small(void)
{
    int order[2], level[2];
    load_fixture();
    CHECK_EQ(pkos_graph_start_order(cat, cset("clockd", "logd", "probe", NULL), order, level, 2), -1);
}

static void test_start_order_rejects_bits_outside_catalog(void)
{
    int order[64];
    load_fixture();
    CHECK_EQ(pkos_graph_start_order(cat, 1ULL << 10, order, NULL, 64), -1);
}

/* ---- property test over random dependency graphs ------------------------ */

static unsigned rng_state = 12345;
static unsigned rnd(unsigned n)
{
    rng_state = rng_state * 1103515245u + 12345u;
    return (rng_state >> 16) % n;
}

/* Reference level: 0 without in-set providers, else 1 + max provider level. */
static int ref_level(const int *prov, const int *nprov, int dep[][64], pkos_set set, int i, int *memo)
{
    if (memo[i] >= 0)
        return memo[i];
    int lv = 0;
    for (int k = 0; k < nprov[i]; k++) {
        int p = dep[i][k];
        if (set & (1ULL << p)) {
            int l = ref_level(prov, nprov, dep, set, p, memo) + 1;
            if (l > lv)
                lv = l;
        }
    }
    return memo[i] = lv;
}

static void test_required_fixture(void)
{
    pkos_set r = 0;
    load_fixture();
    CHECK_EQ(pkos_graph_required(cat, &r, err, sizeof err), 0);
    CHECK_EQ(r, fset("core", NULL));
}

/* Locked features and everything they depend on are always part of the
 * running set. */
static void test_required_includes_dependencies_of_locked(void)
{
    pkos_set r = 0;
    new_tmp_catalog();
    comp("shell", "", "log@1");
    comp("logd", "log@1", "");
    comp("x", "", "");
    feat("base", "shell", 1);
    feat("logging", "logd", 0);
    feat("extra", "x", 0);
    CHECK_EQ(load_tmp(), 0);
    CHECK_EQ(pkos_graph_required(cat, &r, err, sizeof err), 0);
    CHECK_EQ(r, fset("base", "logging", NULL));
    load_fixture();
}

static void test_catalog_rejects_unsatisfiable_locked(void)
{
    new_tmp_catalog();
    comp("shell", "", "missing@1");
    feat("base", "shell", 1);
    CHECK_EQ(load_tmp(), -1);
    CHECK(strstr(err, "missing@1") != NULL);
    CHECK(strstr(err, "locked") != NULL);
    load_fixture();
}

static void test_required_error_leaves_output_untouched(void)
{
    pkos_set r = 0x55;
    load_fixture();
    cat->feat[pkos_catalog_feat_index(cat, "time")].locked = 1;
    cat->comp[pkos_catalog_comp_index(cat, "logd")].n_provides = 0;   /* clockd's log.write@1 gone */
    CHECK_EQ(pkos_graph_required(cat, &r, err, sizeof err), -1);
    CHECK(strstr(err, "log.write@1") != NULL);
    CHECK_EQ(r, 0x55);
    load_fixture();
}

/* Catalogs reject cycles at load, but start_order is public: on a cycle found
 * after some layers were already placed, the outputs must stay untouched. */
static void test_start_order_cycle_leaves_outputs_untouched(void)
{
    int order[8], level[8];
    load_fixture();
    int logd = pkos_catalog_comp_index(cat, "logd");
    int probe = pkos_catalog_comp_index(cat, "probe");
    cat->comp[logd].n_requires = 1;                       /* logd <-> clockd */
    snprintf(cat->comp[logd].requires[0], sizeof cat->comp[logd].requires[0], "time.now@1");
    cat->comp[probe].n_requires = 0;                      /* probe: level 0, placed first */
    for (int i = 0; i < 8; i++) order[i] = level[i] = -7;
    CHECK_EQ(pkos_graph_start_order(cat, cset("clockd", "logd", "probe", NULL), order, level, 8), -1);
    for (int i = 0; i < 8; i++) {
        CHECK_EQ(order[i], -7);
        CHECK_EQ(level[i], -7);
    }
    load_fixture();
}

static void test_start_order_properties_random(void)
{
    static struct pkos_catalog rc;
    int dep[64][64], nprov[64], memo[64], order[64], level[64], perm[64];

    for (int iter = 0; iter < 500; iter++) {
        int n = 1 + (int)rnd(24);
        memset(&rc, 0, sizeof rc);
        rc.n_comp = n;
        /* Random topological rank, unrelated to the (name) index order. */
        for (int i = 0; i < n; i++) perm[i] = i;
        for (int i = n - 1; i > 0; i--) { int j = (int)rnd((unsigned)i + 1); int t = perm[i]; perm[i] = perm[j]; perm[j] = t; }
        for (int i = 0; i < n; i++) {
            snprintf(rc.comp[i].name, PKOS_NAME_MAX, "c%02d", i);
            snprintf(rc.comp[i].provides[0], PKOS_NAME_MAX, "p%02d@1", i);
            rc.comp[i].n_provides = 1;
            nprov[i] = 0;
        }
        /* i may depend on j only if perm[j] < perm[i] (acyclic). */
        for (int i = 0; i < n; i++)
            for (int j = 0; j < n; j++)
                if (perm[j] < perm[i] && rnd(4) == 0 && rc.comp[i].n_requires < PKOS_LIST_MAX) {
                    snprintf(rc.comp[i].requires[rc.comp[i].n_requires++], PKOS_NAME_MAX, "p%02d@1", j);
                    dep[i][nprov[i]++] = j;
                }
        pkos_set set = 0;
        for (int i = 0; i < n; i++)
            if (rnd(3) != 0)
                set |= 1ULL << i;

        int cnt = pkos_graph_start_order(&rc, set, order, level, 64);
        CHECK_EQ(cnt, __builtin_popcountll(set));
        if (cnt != __builtin_popcountll(set))
            return;
        for (int i = 0; i < n; i++) memo[i] = -1;
        pkos_set seen = 0;
        for (int k = 0; k < cnt; k++) {
            int i = order[k];
            CHECK(set & (1ULL << i));
            CHECK(!(seen & (1ULL << i)));
            seen |= 1ULL << i;
            CHECK_EQ(level[k], ref_level(NULL, nprov, dep, set, i, memo));
            if (k > 0)  /* sorted by (level, name) */
                CHECK(level[k - 1] < level[k] || (level[k - 1] == level[k] && order[k - 1] < order[k]));
        }
        if (check_failures)
            return;
    }
}

int main(void)
{
    cat = calloc(1, sizeof *cat);
    RUN(test_load_sorted);
    RUN(test_sorted_by_name_not_file_name);
    RUN(test_lookups);
    RUN(test_system_catalog_matches_fixture);
    RUN(test_catalog_missing_dir);
    RUN(test_catalog_readdir_error_is_an_error);
    RUN(test_catalog_readdir_error_in_features_dir);
    RUN(test_catalog_readdir_error_with_valid_partial_listing);
    RUN(test_catalog_long_path_loads_correctly);
    RUN(test_catalog_long_path_never_reads_truncated_path);
    RUN(test_catalog_path_over_kernel_limit_is_an_error);
    RUN(test_catalog_rejects_duplicate_provider);
    RUN(test_catalog_rejects_orphan_component);
    RUN(test_catalog_rejects_component_in_two_features);
    RUN(test_catalog_rejects_unknown_component_in_feature);
    RUN(test_catalog_rejects_name_mismatch);
    RUN(test_catalog_rejects_wrong_kind_in_dir);
    RUN(test_catalog_reports_manifest_error_with_path);
    RUN(test_catalog_rejects_dependency_cycle);
    RUN(test_catalog_rejects_self_dependency);
    RUN(test_catalog_ignores_other_files);
    RUN(test_catalog_allows_unprovided_requires);
    RUN(test_catalog_64_features_ok_65_rejected);
    RUN(test_catalog_64_components_ok_65_rejected);
    RUN(test_catalog_error_leaves_output_untouched);
    RUN(test_remove_transitive);
    RUN(test_remove_leaf);
    RUN(test_remove_middle);
    RUN(test_remove_locked);
    RUN(test_remove_blocked_by_locked_dependent);
    RUN(test_remove_unknown_and_inactive);
    RUN(test_remove_ignores_preexisting_breakage);
    RUN(test_remove_error_leaves_outputs_untouched);
    RUN(test_add_closure);
    RUN(test_add_without_extra);
    RUN(test_add_unknown_and_active);
    RUN(test_add_missing_provider);
    RUN(test_check);
    RUN(test_rejects_bits_outside_catalog);
    RUN(test_components);
    RUN(test_start_order);
    RUN(test_start_order_subset);
    RUN(test_start_order_levels_not_greedy);
    RUN(test_start_order_longest_path);
    RUN(test_start_order_ties_by_name);
    RUN(test_start_order_level_optional);
    RUN(test_start_order_empty_set);
    RUN(test_start_order_max_too_small);
    RUN(test_start_order_rejects_bits_outside_catalog);
    RUN(test_start_order_cycle_leaves_outputs_untouched);
    RUN(test_required_fixture);
    RUN(test_required_includes_dependencies_of_locked);
    RUN(test_catalog_rejects_unsatisfiable_locked);
    RUN(test_required_error_leaves_output_untouched);
    RUN(test_start_order_properties_random);
    free(cat);
    return CHECK_DONE();
}
