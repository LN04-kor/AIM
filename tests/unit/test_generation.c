/* SPDX-License-Identifier: MIT */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "check.h"
#include "../../src/lib/catalog.h"
#include "../../src/lib/generation.h"

static struct pkos_catalog *cat;
static char err[512];
static char st[PATH_MAX];   /* state dir of the current test */

/* ---- fault injection (linked with --wrap=write,fsync,renameat,readdir) --- */

#include <dirent.h>

ssize_t __real_write(int, const void *, size_t);
int __real_fsync(int);
int __real_renameat(int, const char *, int, const char *);
struct dirent *__real_readdir(DIR *);
ssize_t __real_read(int, void *, size_t);
int __real_openat(int, const char *, int, ...);
ssize_t __real_readlinkat(int, const char *, char *, size_t);
int __real_fstatat(int, const char *, struct stat *, int);

static int short_writes;          /* write at most 1 byte per call */
static int write_fail_errno;      /* fail write() with this errno */
static int fsync_fail_errno;      /* fail fsync() with this errno */
static int fsync_fail_at;         /* if > 0: only the N-th fsync() from now fails */
static int fsync_calls;
static int readdir_fail_at;       /* if > 0: the N-th readdir() from now fails with EIO */
static int read_fail_at;          /* if > 0: the N-th read() from now fails with EIO */
static int open_features_errno;   /* fail openat() of ".../features" for reading */
static int readlinkat_errno;      /* fail readlinkat() */
static int fstatat_gen_errno;     /* fail fstatat() */
static const char *rename_fail_to; /* fail renameat() whose target name equals this */

ssize_t __wrap_write(int fd, const void *buf, size_t n)
{
    if (write_fail_errno) { errno = write_fail_errno; return -1; }
    if (short_writes && n > 1) n = 1;
    return __real_write(fd, buf, n);
}

int __wrap_fsync(int fd)
{
    fsync_calls++;
    if (fsync_fail_errno && (fsync_fail_at == 0 || fsync_calls == fsync_fail_at)) {
        errno = fsync_fail_errno;
        return -1;
    }
    return __real_fsync(fd);
}

ssize_t __wrap_read(int fd, void *buf, size_t n)
{
    if (read_fail_at > 0 && --read_fail_at == 0) { errno = EIO; return -1; }
    return __real_read(fd, buf, n);
}

#include <stdarg.h>
int __wrap_openat(int dfd, const char *path, int flags, ...)
{
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, mode_t);
        va_end(ap);
    }
    size_t n = strlen(path);
    if (open_features_errno && !(flags & O_CREAT) && n >= 8 && strcmp(path + n - 8, "features") == 0) {
        errno = open_features_errno;
        return -1;
    }
    return __real_openat(dfd, path, flags, mode);
}

ssize_t __wrap_readlinkat(int dfd, const char *path, char *buf, size_t n)
{
    if (readlinkat_errno) { errno = readlinkat_errno; return -1; }
    return __real_readlinkat(dfd, path, buf, n);
}

int __wrap_fstatat(int dfd, const char *path, struct stat *sb, int flags)
{
    if (fstatat_gen_errno) {
        errno = fstatat_gen_errno;
        return -1;
    }
    return __real_fstatat(dfd, path, sb, flags);
}

struct dirent *__wrap_readdir(DIR *d)
{
    if (readdir_fail_at > 0 && --readdir_fail_at == 0) { errno = EIO; return NULL; }
    return __real_readdir(d);
}

int __wrap_renameat(int ofd, const char *o, int nfd, const char *n)
{
    if (rename_fail_to && strcmp(n, rename_fail_to) == 0) { errno = EIO; return -1; }
    return __real_renameat(ofd, o, nfd, n);
}

static void no_faults(void)
{
    short_writes = 0;
    write_fail_errno = 0;
    fsync_fail_errno = 0;
    fsync_fail_at = 0;
    fsync_calls = 0;
    readdir_fail_at = 0;
    read_fail_at = 0;
    open_features_errno = 0;
    readlinkat_errno = 0;
    fstatat_gen_errno = 0;
    rename_fail_to = NULL;
}

/* ---- helpers ------------------------------------------------------------ */

static int fi(const char *n) { return pkos_catalog_feat_index(cat, n); }
static pkos_set F(const char *a, const char *b, const char *c, const char *d)
{
    pkos_set s = 0;
    const char *v[] = { a, b, c, d };
    for (int i = 0; i < 4; i++)
        if (v[i]) s |= 1ULL << fi(v[i]);
    return s;
}
#define ALL F("core", "logging", "time", "diagnostics")
#define CORE_LOG F("core", "logging", NULL, NULL)

static void new_state(void)
{
    strcpy(st, "/tmp/pkos-gen-XXXXXX");
    if (!mkdtemp(st)) abort();
    no_faults();
}

static void rm_rf(const char *dir)
{
    char cmd[PATH_MAX + 16];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd) != 0) abort();
}

static void put(const char *rel, const char *text)
{
    char path[PATH_MAX + 64];
    snprintf(path, sizeof path, "%s/%s", st, rel);
    FILE *f = fopen(path, "w");
    if (!f) { perror(path); abort(); }
    fputs(text, f);
    fclose(f);
}

static void mk(const char *rel)
{
    char path[PATH_MAX + 64];
    snprintf(path, sizeof path, "%s/%s", st, rel);
    if (mkdir(path, 0755) != 0) { perror(path); abort(); }
}

static void link_current(const char *target)
{
    char path[PATH_MAX + 64];
    snprintf(path, sizeof path, "%s/current", st);
    unlink(path);
    if (symlink(target, path) != 0) { perror("symlink"); abort(); }
}

/* Hand-written generation <id> with the given file content. */
static void raw_gen(const char *id, const char *content)
{
    char rel[64];
    struct stat sb;
    char gpath[PATH_MAX + 64];
    snprintf(gpath, sizeof gpath, "%s/generations", st);
    if (stat(gpath, &sb) != 0) mk("generations");
    snprintf(rel, sizeof rel, "generations/%s", id);
    mk(rel);
    snprintf(rel, sizeof rel, "generations/%s/features", id);
    put(rel, content);
}

static int read_file(const char *rel, char *buf, size_t cap)
{
    char path[PATH_MAX + 64];
    snprintf(path, sizeof path, "%s/%s", st, rel);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    size_t n = fread(buf, 1, cap - 1, f);
    buf[n] = '\0';
    fclose(f);
    return (int)n;
}

static int exists(const char *rel)
{
    char path[PATH_MAX + 64];
    struct stat sb;
    snprintf(path, sizeof path, "%s/%s", st, rel);
    return lstat(path, &sb) == 0;
}

static unsigned cur(void)
{
    unsigned id = 0;
    int r = pkos_gen_current(st, &id, err, sizeof err);
    return r == 0 ? id : (r == 1 ? 0 : 999999);
}

static unsigned commit(pkos_set s)
{
    unsigned id = 0;
    if (pkos_gen_commit(st, cat, s, &id, err, sizeof err) != 0) {
        fprintf(stderr, "commit failed: %s\n", err);
        return 0;
    }
    return id;
}

/* ---- basic behavior ----------------------------------------------------- */

static void test_no_current_initially(void)
{
    unsigned id = 77;
    new_state();
    CHECK_EQ(pkos_gen_current(st, &id, err, sizeof err), 1);
    CHECK_EQ(id, 77);
    rm_rf(st);
}

static void test_commit_and_read(void)
{
    char buf[256];
    pkos_set s = 0;
    new_state();
    CHECK_EQ(commit(CORE_LOG), 1);
    CHECK_EQ(cur(), 1);
    CHECK_EQ(pkos_gen_read(st, 1, cat, &s, err, sizeof err), 0);
    CHECK_EQ(s, CORE_LOG);
    CHECK(read_file("generations/1/features", buf, sizeof buf) >= 0);
    CHECK_STREQ(buf, "core\nlogging\n");          /* canonical: sorted, '\n'-terminated */
    CHECK_EQ(commit(ALL), 2);
    CHECK(read_file("generations/2/features", buf, sizeof buf) >= 0);
    CHECK_STREQ(buf, "core\ndiagnostics\nlogging\ntime\n");
    CHECK_EQ(cur(), 2);
    rm_rf(st);
}

/* An empty request still stores the required (locked) features. */
static void test_commit_empty_set(void)
{
    char buf[16];
    pkos_set s = 123;
    new_state();
    CHECK_EQ(commit(0), 1);
    CHECK(read_file("generations/1/features", buf, sizeof buf) >= 0);
    CHECK_STREQ(buf, "core\n");
    CHECK_EQ(pkos_gen_read(st, 1, cat, &s, err, sizeof err), 0);
    CHECK_EQ(s, F("core", NULL, NULL, NULL));
    rm_rf(st);
}

/* An empty file is a well-formed generation (the empty set). */
static void test_read_empty_file(void)
{
    pkos_set s = 123;
    new_state();
    raw_gen("1", "");
    CHECK_EQ(pkos_gen_read(st, 1, cat, &s, err, sizeof err), 0);
    CHECK_EQ(s, 0);
    CHECK_EQ(pkos_gen_valid(st, 1, cat, err, sizeof err), 0);
    rm_rf(st);
}

static void test_commit_rejects_bits_outside_catalog(void)
{
    unsigned id = 5;
    new_state();
    CHECK_EQ(pkos_gen_commit(st, cat, CORE_LOG | (1ULL << 50), &id, err, sizeof err), -1);
    CHECK(strstr(err, "잘못된 기능 집합입니다") != NULL);
    CHECK_EQ(id, 5);
    CHECK_EQ(cur(), 0);
    rm_rf(st);
}

static void test_commit_rejects_unsatisfied_set(void)
{
    unsigned id = 5;
    new_state();
    /* time's clockd requires log.write@1, provided by logging. */
    CHECK_EQ(pkos_gen_commit(st, cat, F("core", "time", NULL, NULL), &id, err, sizeof err), -1);
    CHECK(strstr(err, "log.write@1") != NULL);
    CHECK_EQ(id, 5);
    CHECK_EQ(cur(), 0);
    CHECK(!exists("generations/1"));
    rm_rf(st);
}

static void test_commit_leaves_no_temporaries(void)
{
    unsigned ids[4];
    new_state();
    commit(CORE_LOG);
    commit(ALL);
    CHECK(!exists("generations/1.tmp"));
    CHECK(!exists("generations/2.tmp"));
    CHECK(!exists("current.tmp"));
    CHECK_EQ(pkos_gen_list(st, ids, 4, err, sizeof err), 2);
    rm_rf(st);
}

static void test_current_link_is_relative(void)
{
    char path[PATH_MAX + 64], target[64];
    new_state();
    commit(CORE_LOG);
    snprintf(path, sizeof path, "%s/current", st);
    ssize_t n = readlink(path, target, sizeof target - 1);
    CHECK(n > 0);
    target[n > 0 ? n : 0] = '\0';
    CHECK_STREQ(target, "generations/1");
    rm_rf(st);
}

static void test_rollback(void)
{
    unsigned id = 0;
    new_state();
    commit(CORE_LOG);
    commit(ALL);
    CHECK_EQ(pkos_gen_rollback(st, cat, &id, err, sizeof err), 0);
    CHECK_EQ(id, 1);
    CHECK_EQ(cur(), 1);
    id = 42;
    CHECK_EQ(pkos_gen_rollback(st, cat, &id, err, sizeof err), 1);
    CHECK_STREQ(err, "되돌릴 이전 세대가 없습니다");
    CHECK_EQ(id, 42);
    CHECK_EQ(cur(), 1);
    /* Next commit after a rollback still gets a fresh id. */
    CHECK_EQ(commit(ALL), 3);
    rm_rf(st);
}

static void test_rollback_picks_nearest_previous(void)
{
    unsigned id = 0;
    new_state();
    commit(CORE_LOG);
    commit(ALL);
    commit(CORE_LOG);
    CHECK_EQ(pkos_gen_rollback(st, cat, &id, err, sizeof err), 0);
    CHECK_EQ(id, 2);
    CHECK_EQ(pkos_gen_rollback(st, cat, &id, err, sizeof err), 0);
    CHECK_EQ(id, 1);
    rm_rf(st);
}

static void test_rollback_skips_invalid_generations(void)
{
    unsigned id = 0;
    new_state();
    commit(CORE_LOG);                                 /* 1: valid */
    raw_gen("2", "core\nghost\n");                    /* 2: unknown feature */
    raw_gen("3", "core\ntime\n");                     /* 3: time needs logging (check fails) */
    raw_gen("4", "core\nlogging\ntime\n");            /* 4: valid, current */
    link_current("generations/4");
    CHECK_EQ(pkos_gen_rollback(st, cat, &id, err, sizeof err), 0);
    CHECK_EQ(id, 1);
    rm_rf(st);
}

static void test_rollback_without_current(void)
{
    unsigned id = 9;
    new_state();
    raw_gen("1", "core\n");
    CHECK_EQ(pkos_gen_rollback(st, cat, &id, err, sizeof err), -1);
    CHECK_EQ(id, 9);
    rm_rf(st);
}

static void test_valid(void)
{
    new_state();
    commit(CORE_LOG);
    raw_gen("2", "core\ntime\n");
    CHECK_EQ(pkos_gen_valid(st, 1, cat, err, sizeof err), 0);
    CHECK_EQ(pkos_gen_valid(st, 2, cat, err, sizeof err), 1);      /* unsatisfied */
    CHECK(strstr(err, "log.write@1") != NULL);
    raw_gen("3", "core\nghost\n");
    CHECK_EQ(pkos_gen_valid(st, 3, cat, err, sizeof err), 1);      /* unknown feature */
    CHECK_EQ(pkos_gen_valid(st, 4, cat, err, sizeof err), -1);     /* missing */
    rm_rf(st);
}

static void test_rollback_with_broken_current(void)
{
    unsigned id = 4;
    new_state();
    commit(CORE_LOG);
    commit(ALL);
    link_current("generations/9");
    CHECK_EQ(pkos_gen_rollback(st, cat, &id, err, sizeof err), -1);
    CHECK(strstr(err, "현재 세대 링크가 손상되었습니다") != NULL);
    CHECK_EQ(id, 4);
    rm_rf(st);
}

static void test_switch(void)
{
    new_state();
    commit(CORE_LOG);
    commit(ALL);
    CHECK_EQ(pkos_gen_switch(st, 1, cat, err, sizeof err), 0);
    CHECK_EQ(cur(), 1);
    CHECK_EQ(pkos_gen_switch(st, 7, cat, err, sizeof err), -1);   /* missing */
    CHECK_EQ(cur(), 1);
    rm_rf(st);
}

static void test_switch_refuses_invalid(void)
{
    new_state();
    commit(CORE_LOG);
    raw_gen("2", "core\nghost\n");
    raw_gen("3", "core\ntime\n");
    raw_gen("4", "logging\ncore\n");
    CHECK_EQ(pkos_gen_switch(st, 2, cat, err, sizeof err), -1);
    CHECK(strstr(err, "ghost") != NULL);
    CHECK_EQ(pkos_gen_switch(st, 3, cat, err, sizeof err), -1);
    CHECK(strstr(err, "log.write@1") != NULL);
    CHECK_EQ(pkos_gen_switch(st, 4, cat, err, sizeof err), -1);
    CHECK_EQ(cur(), 1);
    rm_rf(st);
}

static void test_latest_valid(void)
{
    unsigned id = 0;
    new_state();
    id = 8;
    CHECK_EQ(pkos_gen_latest_valid(st, cat, &id, err, sizeof err), 1);
    CHECK_EQ(id, 8);
    raw_gen("1", "core\ntime\n");                  /* unsatisfied: not valid */
    CHECK_EQ(pkos_gen_latest_valid(st, cat, &id, err, sizeof err), 1);
    CHECK_EQ(id, 8);
    rm_rf(st);
    new_state();
    commit(CORE_LOG);
    commit(ALL);
    raw_gen("3", "core\nbogus\n");
    CHECK_EQ(pkos_gen_latest_valid(st, cat, &id, err, sizeof err), 0);
    CHECK_EQ(id, 2);
    rm_rf(st);
}

/* ---- list and directory names -------------------------------------------- */

static void test_list_ignores_non_canonical_names(void)
{
    unsigned ids[16];
    new_state();
    commit(CORE_LOG);
    commit(CORE_LOG);
    mk("generations/7.tmp");
    mk("generations/007");
    mk("generations/abc");
    mk("generations/0");
    mk("generations/4294967296");
    mk("generations/12x");
    put("generations/notes", "x");
    CHECK_EQ(pkos_gen_list(st, ids, 16, err, sizeof err), 2);
    CHECK_EQ(ids[0], 1);
    CHECK_EQ(ids[1], 2);
    CHECK_EQ(commit(CORE_LOG), 3);      /* "7.tmp", "007" do not influence the next id */
    rm_rf(st);
}

static void test_list_sorted_numerically(void)
{
    unsigned ids[16];
    new_state();
    raw_gen("10", "core\n");
    raw_gen("9", "core\n");
    raw_gen("100", "core\n");
    CHECK_EQ(pkos_gen_list(st, ids, 16, err, sizeof err), 3);
    CHECK_EQ(ids[0], 9);
    CHECK_EQ(ids[1], 10);
    CHECK_EQ(ids[2], 100);
    CHECK_EQ(commit(CORE_LOG), 101);
    rm_rf(st);
}

static void test_list_max_too_small_is_error(void)
{
    unsigned ids[2];
    new_state();
    commit(CORE_LOG); commit(CORE_LOG); commit(CORE_LOG);
    CHECK_EQ(pkos_gen_list(st, ids, 2, err, sizeof err), -1);
    rm_rf(st);
}

static void test_list_without_generations_dir(void)
{
    unsigned ids[2];
    new_state();
    CHECK_EQ(pkos_gen_list(st, ids, 2, err, sizeof err), 0);
    rm_rf(st);
}

static void test_many_generations_beyond_small_buffers(void)
{
    /* rollback/latest_valid must not depend on a fixed-size id buffer. */
    unsigned id = 0;
    new_state();
    for (int i = 0; i < 300; i++)
        commit(i == 0 ? CORE_LOG : ALL);
    raw_gen("301", "core\nghost\n");
    CHECK_EQ(pkos_gen_latest_valid(st, cat, &id, err, sizeof err), 0);
    CHECK_EQ(id, 300);
    rm_rf(st);
}

static void test_id_overflow(void)
{
    unsigned id = 0;
    new_state();
    raw_gen("4294967295", "core\n");
    CHECK_EQ(pkos_gen_commit(st, cat, CORE_LOG, &id, err, sizeof err), -1);
    CHECK(strstr(err, "overflow") != NULL);
    rm_rf(st);
}

static void test_stale_tmp_with_next_id_is_replaced(void)
{
    char buf[64];
    new_state();
    commit(CORE_LOG);
    mk("generations/2.tmp");
    put("generations/2.tmp/features", "garbage from a crash\n");
    CHECK_EQ(commit(ALL), 2);
    CHECK(read_file("generations/2/features", buf, sizeof buf) >= 0);
    CHECK_STREQ(buf, "core\ndiagnostics\nlogging\ntime\n");
    CHECK(!exists("generations/2.tmp"));
    rm_rf(st);
}

/* ---- strict reading ------------------------------------------------------ */

static void expect_read_error(const char *content, const char *what)
{
    pkos_set s = 0xabc;
    new_state();
    raw_gen("1", content);
    if (pkos_gen_read(st, 1, cat, &s, err, sizeof err) != 1 || s != 0xabc)
        fprintf(stderr, "  accepted malformed generation: %s\n", what), check_failures++;
    rm_rf(st);
}

static void test_read_rejects_malformed(void)
{
    expect_read_error("core\nghost\n", "unknown feature");
    expect_read_error("logging\ncore\n", "unsorted");
    expect_read_error("core\ncore\n", "duplicate");
    expect_read_error("core\n\nlogging\n", "empty line");
    expect_read_error("core\nlogging", "missing final newline");
    expect_read_error("core\r\n", "CR");
    expect_read_error(" core\n", "leading space");
    expect_read_error("Core\n", "invalid name");
}

static void test_read_rejects_oversized(void)
{
    static char big[PKOS_GEN_FILE_MAX + 100];
    memset(big, 'a', sizeof big - 1);
    big[sizeof big - 2] = '\n';
    big[sizeof big - 1] = '\0';
    expect_read_error(big, "oversized");
}

static void test_read_size_boundary(void)
{
    static char text[PKOS_GEN_FILE_MAX + 2];
    pkos_set s = 0;
    /* Exactly PKOS_GEN_FILE_MAX bytes is within the limit (rejected later, by
     * the name check); one byte more is rejected for its size. */
    for (int extra = 0; extra <= 1; extra++) {
        size_t n = PKOS_GEN_FILE_MAX + (size_t)extra;
        memset(text, 'a', n - 1);
        text[n - 1] = '\n';
        text[n] = '\0';
        new_state();
        raw_gen("1", text);
        CHECK_EQ(pkos_gen_read(st, 1, cat, &s, err, sizeof err), 1);
        CHECK_EQ(strstr(err, "larger than") != NULL, extra == 1);
        rm_rf(st);
    }
}

static void on_alarm(int sig) { (void)sig; _exit(3); }

static void test_read_rejects_fifo_without_hanging(void)
{
    char path[PATH_MAX + 64];
    pkos_set s = 0;
    new_state();
    mk("generations");
    mk("generations/1");
    snprintf(path, sizeof path, "%s/generations/1/features", st);
    CHECK_EQ(mkfifo(path, 0644), 0);
    signal(SIGALRM, on_alarm);
    alarm(5);
    CHECK_EQ(pkos_gen_read(st, 1, cat, &s, err, sizeof err), 1);   /* exists, not usable */
    alarm(0);
    rm_rf(st);
}

static void test_read_missing_generation(void)
{
    pkos_set s = 0;
    new_state();
    CHECK_EQ(pkos_gen_read(st, 3, cat, &s, err, sizeof err), -1);   /* nothing to judge */
    commit(CORE_LOG);
    CHECK_EQ(pkos_gen_read(st, 3, cat, &s, err, sizeof err), -1);
    CHECK_EQ(pkos_gen_valid(st, 3, cat, err, sizeof err), -1);
    rm_rf(st);
}

/* A canonical generation entry whose content is broken is "invalid" (1), so
 * rollback can skip it; it is not an I/O error. */
static void test_read_broken_entry_is_invalid(void)
{
    pkos_set s = 0x55;
    new_state();
    commit(CORE_LOG);
    mk("generations/2");                               /* directory without features */
    put("generations/3", "core\n");                    /* regular file, not a directory */
    CHECK_EQ(pkos_gen_read(st, 2, cat, &s, err, sizeof err), 1);
    CHECK_EQ(pkos_gen_read(st, 3, cat, &s, err, sizeof err), 1);
    CHECK_EQ(pkos_gen_valid(st, 2, cat, err, sizeof err), 1);
    CHECK_EQ(s, 0x55);
    rm_rf(st);
}

/* Id 0 is not a generation id anywhere: list and current ignore/reject it, so
 * read, valid and switch must too, even if a directory "0" exists. */
static void test_id_zero_rejected_everywhere(void)
{
    pkos_set s = 0x55;
    new_state();
    commit(CORE_LOG);
    raw_gen("0", "core\nlogging\n");
    CHECK_EQ(pkos_gen_read(st, 0, cat, &s, err, sizeof err), -1);
    CHECK_EQ(s, 0x55);
    CHECK_EQ(pkos_gen_valid(st, 0, cat, err, sizeof err), -1);
    CHECK_EQ(pkos_gen_switch(st, 0, cat, err, sizeof err), -1);
    CHECK_EQ(cur(), 1);                                 /* current still readable */
    rm_rf(st);
}

static void test_read_io_error_is_error(void)
{
    pkos_set s = 0x55;
    new_state();
    commit(CORE_LOG);
    read_fail_at = 1;
    CHECK_EQ(pkos_gen_read(st, 1, cat, &s, err, sizeof err), -1);
    CHECK(strstr(err, strerror(EIO)) != NULL);
    read_fail_at = 1;
    CHECK_EQ(pkos_gen_valid(st, 1, cat, err, sizeof err), -1);
    no_faults();
    CHECK_EQ(s, 0x55);
    rm_rf(st);
}

static void test_open_error_is_error(void)
{
    unsigned id = 31;
    pkos_set s = 0x55;
    new_state();
    commit(CORE_LOG);
    commit(ALL);
    open_features_errno = EMFILE;
    CHECK_EQ(pkos_gen_read(st, 1, cat, &s, err, sizeof err), -1);
    CHECK(strstr(err, strerror(EMFILE)) != NULL);
    CHECK_EQ(pkos_gen_valid(st, 1, cat, err, sizeof err), -1);
    CHECK_EQ(pkos_gen_switch(st, 1, cat, err, sizeof err), -1);
    CHECK_EQ(pkos_gen_rollback(st, cat, &id, err, sizeof err), -1);
    CHECK_EQ(pkos_gen_latest_valid(st, cat, &id, err, sizeof err), -1);
    no_faults();
    CHECK_EQ(s, 0x55);
    CHECK_EQ(id, 31);
    CHECK_EQ(cur(), 2);
    rm_rf(st);
}

static void sym(const char *target, const char *rel)
{
    char p[PATH_MAX + 64];
    snprintf(p, sizeof p, "%s/%s", st, rel);
    if (symlink(target, p) != 0) { perror(p); abort(); }
}

/* The store holds no symlinks except `current`: a generation entry or its
 * features file that is a symlink is invalid everywhere (read, valid, switch,
 * rollback), matching pkos_gen_current, which refuses a symlinked target. */
static void test_symlinked_generation_is_invalid(void)
{
    unsigned id = 31;
    pkos_set s = 0x55;
    new_state();
    commit(CORE_LOG);                                   /* 1 */
    sym("1", "generations/2");                          /* entry is a symlink */
    mk("generations/3");
    sym("../1/features", "generations/3/features");     /* features is a symlink */
    commit(ALL);                                        /* 4, current */
    CHECK_EQ(pkos_gen_read(st, 2, cat, &s, err, sizeof err), 1);
    CHECK_EQ(pkos_gen_read(st, 3, cat, &s, err, sizeof err), 1);
    CHECK_EQ(s, 0x55);
    CHECK_EQ(pkos_gen_valid(st, 2, cat, err, sizeof err), 1);
    CHECK_EQ(pkos_gen_switch(st, 2, cat, err, sizeof err), -1);
    CHECK_EQ(pkos_gen_switch(st, 3, cat, err, sizeof err), -1);
    CHECK_EQ(cur(), 4);
    CHECK_EQ(pkos_gen_rollback(st, cat, &id, err, sizeof err), 0);
    CHECK_EQ(id, 1);
    rm_rf(st);
}

/* A symlinked generations/ directory is a damaged store: an error everywhere,
 * never silently followed. */
static void test_symlinked_generations_dir_is_error(void)
{
    unsigned ids[4], id = 31;
    pkos_set s = 0x55;
    char a[PATH_MAX + 64], b[PATH_MAX + 64];
    new_state();
    commit(CORE_LOG);
    snprintf(a, sizeof a, "%s/generations", st);
    snprintf(b, sizeof b, "%s/real", st);
    if (rename(a, b) != 0) abort();
    sym("real", "generations");
    CHECK_EQ(pkos_gen_list(st, ids, 4, err, sizeof err), -1);
    CHECK_EQ(pkos_gen_read(st, 1, cat, &s, err, sizeof err), -1);
    CHECK_EQ(pkos_gen_current(st, &id, err, sizeof err), -1);
    CHECK_EQ(pkos_gen_latest_valid(st, cat, &id, err, sizeof err), -1);
    CHECK_EQ(pkos_gen_commit(st, cat, ALL, &id, err, sizeof err), -1);
    CHECK_EQ(s, 0x55);
    CHECK_EQ(id, 31);
    CHECK(!exists("real/2"));
    rm_rf(st);
}

/* Locked features (and what they need) always run, so commit stores them even
 * when the caller's set omits them, and validity is judged with them added:
 * an old generation is never invalidated just because a catalog update made
 * another feature locked. */
static void test_commit_adds_required_features(void)
{
    char buf[128];
    new_state();
    CHECK_EQ(commit(F("logging", NULL, NULL, NULL)), 1);
    CHECK(read_file("generations/1/features", buf, sizeof buf) >= 0);
    CHECK_STREQ(buf, "core\nlogging\n");
    rm_rf(st);
}

static void test_generation_without_locked_feature_is_valid(void)
{
    new_state();
    raw_gen("1", "logging\n");
    CHECK_EQ(pkos_gen_valid(st, 1, cat, err, sizeof err), 0);
    rm_rf(st);
}

static void test_required_dependencies_count_for_validity(void)
{
    char buf[128];
    unsigned id = 0;
    struct pkos_catalog *lcat = malloc(sizeof *lcat);
    memcpy(lcat, cat, sizeof *lcat);
    lcat->feat[pkos_catalog_feat_index(lcat, "time")].locked = 1;   /* time needs logging */
    new_state();
    raw_gen("1", "diagnostics\n");                     /* probe needs time.now@1 */
    CHECK_EQ(pkos_gen_valid(st, 1, cat, err, sizeof err), 1);
    CHECK_EQ(pkos_gen_valid(st, 1, lcat, err, sizeof err), 0);
    CHECK_EQ(pkos_gen_commit(st, lcat, F("diagnostics", NULL, NULL, NULL), &id, err, sizeof err), 0);
    CHECK_EQ(id, 2);
    CHECK(read_file("generations/2/features", buf, sizeof buf) >= 0);
    CHECK_STREQ(buf, "core\ndiagnostics\nlogging\ntime\n");
    free(lcat);
    rm_rf(st);
}

/* A leftover <id>.tmp holding foreign files cannot be cleaned safely; the
 * error must name it so the user can remove it, and commits work again after. */
static void test_stale_tmp_with_foreign_files_reports_path(void)
{
    char p[PATH_MAX + 64];
    unsigned id = 31;
    new_state();
    commit(CORE_LOG);
    mk("generations/2.tmp");
    put("generations/2.tmp/junk", "x");
    CHECK_EQ(pkos_gen_commit(st, cat, ALL, &id, err, sizeof err), -1);
    CHECK(strstr(err, "generations/2.tmp") != NULL);
    CHECK(strstr(err, "remove it") != NULL);
    CHECK_EQ(id, 31);
    CHECK_EQ(cur(), 1);
    snprintf(p, sizeof p, "%s/generations/2.tmp", st);
    rm_rf(p);
    CHECK_EQ(commit(ALL), 2);
    rm_rf(st);
}

/* An I/O error while judging a candidate must stop rollback, not make it skip
 * to an older generation as if the candidate were invalid. */
static void test_rollback_io_error_does_not_skip(void)
{
    unsigned id = 31;
    new_state();
    commit(CORE_LOG);
    commit(ALL);
    commit(CORE_LOG);
    read_fail_at = 1;                                   /* reading generation 2 fails */
    CHECK_EQ(pkos_gen_rollback(st, cat, &id, err, sizeof err), -1);
    no_faults();
    CHECK_EQ(id, 31);
    CHECK_EQ(cur(), 3);
    rm_rf(st);
}

static void test_latest_valid_io_error_does_not_skip(void)
{
    unsigned id = 31;
    new_state();
    commit(CORE_LOG);
    commit(ALL);
    read_fail_at = 1;                                   /* reading generation 2 fails */
    CHECK_EQ(pkos_gen_latest_valid(st, cat, &id, err, sizeof err), -1);
    no_faults();
    CHECK_EQ(id, 31);
    read_fail_at = 3;   /* generation 2 takes 2 reads (data, EOF) and wins; 1 is never read */
    CHECK_EQ(pkos_gen_latest_valid(st, cat, &id, err, sizeof err), 0);
    no_faults();
    CHECK_EQ(id, 2);
    rm_rf(st);
}

/* ---- strict current link ------------------------------------------------- */

static void expect_current_error(void (*setup)(void), const char *what)
{
    unsigned id = 55;
    new_state();
    commit(CORE_LOG);
    setup();
    if (pkos_gen_current(st, &id, err, sizeof err) != 2 || id != 55)
        fprintf(stderr, "  bad current not reported as broken (2): %s\n", what), check_failures++;
    rm_rf(st);
}

static void cur_regular_file(void) { char p[PATH_MAX + 16]; snprintf(p, sizeof p, "%s/current", st); unlink(p); put("current", "generations/1\n"); }
static void cur_bad_number(void) { link_current("generations/abc"); }
static void cur_leading_zero(void) { link_current("generations/01"); }
static void cur_escape(void) { link_current("../generations/1"); }
static void cur_absolute(void) { char t[PATH_MAX + 64]; snprintf(t, sizeof t, "%s/generations/1", st); link_current(t); }
/* Same length as "generations/", so only the prefix comparison can reject it. */
static void cur_other_dir(void) { mk("Generations"); mk("Generations/1"); link_current("Generations/1"); }
static void cur_target_is_file(void) { put("generations/5", "core\n"); link_current("generations/5"); }
static void cur_target_is_symlink(void) { char p[PATH_MAX + 64]; snprintf(p, sizeof p, "%s/generations/6", st); if (symlink("1", p) != 0) abort(); link_current("generations/6"); }
static void cur_no_generations_dir(void) { char p[PATH_MAX + 64]; snprintf(p, sizeof p, "%s/generations", st); rm_rf(p); }
static void cur_dangling(void) { link_current("generations/9"); }
static void cur_long(void) { static char t[600]; memset(t, 'g', 599); t[599] = '\0'; link_current(t); }

static void test_current_rejects_malformed(void)
{
    expect_current_error(cur_regular_file, "regular file");
    expect_current_error(cur_bad_number, "non-numeric");
    expect_current_error(cur_leading_zero, "leading zero");
    expect_current_error(cur_escape, "../");
    expect_current_error(cur_absolute, "absolute path");
    expect_current_error(cur_other_dir, "other directory with same-length prefix");
    expect_current_error(cur_dangling, "dangling");
    expect_current_error(cur_no_generations_dir, "generations directory missing");
    expect_current_error(cur_long, "long target");
    expect_current_error(cur_target_is_file, "target is a regular file");
    expect_current_error(cur_target_is_symlink, "target is a symlink");
}

/* I/O errors while reading the link are errors (-1), not "broken" (2): the
 * boot fallback rewrites current only for 2. */
static void test_current_io_error_is_error(void)
{
    unsigned id = 55;
    new_state();
    commit(CORE_LOG);
    readlinkat_errno = EIO;
    CHECK_EQ(pkos_gen_current(st, &id, err, sizeof err), -1);
    CHECK(strstr(err, strerror(EIO)) != NULL);
    no_faults();
    fstatat_gen_errno = EIO;
    CHECK_EQ(pkos_gen_current(st, &id, err, sizeof err), -1);
    no_faults();
    readlinkat_errno = EIO;
    CHECK_EQ(pkos_gen_rollback(st, cat, &id, err, sizeof err), -1);
    no_faults();
    CHECK_EQ(id, 55);
    CHECK_EQ(cur(), 1);
    rm_rf(st);
}

/* ---- fault injection ----------------------------------------------------- */

static void test_commit_survives_short_writes(void)
{
    char buf[64];
    new_state();
    short_writes = 1;
    CHECK_EQ(commit(ALL), 1);
    no_faults();
    CHECK(read_file("generations/1/features", buf, sizeof buf) >= 0);
    CHECK_STREQ(buf, "core\ndiagnostics\nlogging\ntime\n");
    rm_rf(st);
}

static void check_failed_commit_keeps_state(const char *what)
{
    unsigned id = 31;
    int r = pkos_gen_commit(st, cat, ALL, &id, err, sizeof err);
    no_faults();
    if (r != -1) fprintf(stderr, "  %s: commit did not fail\n", what), check_failures++;
    CHECK_EQ(id, 31);
    CHECK_EQ(cur(), 1);
    CHECK(!exists("generations/2"));
    pkos_set s = 0;
    CHECK_EQ(pkos_gen_read(st, 1, cat, &s, err, sizeof err), 0);
    CHECK_EQ(s, CORE_LOG);
}

static void test_commit_write_error(void)
{
    new_state();
    commit(CORE_LOG);
    write_fail_errno = EIO;
    check_failed_commit_keeps_state("write EIO");
    rm_rf(st);
}

static void test_commit_fsync_error(void)
{
    new_state();
    commit(CORE_LOG);
    fsync_fail_errno = EIO;
    check_failed_commit_keeps_state("fsync EIO");
    rm_rf(st);
}

/* A commit on an existing store fsyncs: 1 file, 2 tmp dir, 3 generations/,
 * 4 state dir (after the link swap). A failure in 1..3 changes nothing. */
static void test_commit_fsync_error_each_step(void)
{
    for (int k = 1; k <= 3; k++) {
        new_state();
        commit(CORE_LOG);
        no_faults();
        fsync_fail_errno = EIO;
        fsync_fail_at = k;
        check_failed_commit_keeps_state("fsync step");
        rm_rf(st);
    }
}

/* Documented exception: once `current` has been renamed, a failing fsync of
 * the state dir cannot undo it. The call reports the error; current is new. */
static void test_commit_final_fsync_error_reports(void)
{
    unsigned id = 31;
    new_state();
    commit(CORE_LOG);
    no_faults();
    fsync_fail_errno = EIO;
    fsync_fail_at = 4;
    CHECK_EQ(pkos_gen_commit(st, cat, ALL, &id, err, sizeof err), -1);
    CHECK_EQ(fsync_calls, 4);
    no_faults();
    CHECK_EQ(id, 31);
    CHECK(strstr(err, "fsync") != NULL);
    CHECK_EQ(cur(), 2);
    rm_rf(st);
}

static void test_switch_and_rollback_final_fsync_error(void)
{
    unsigned id = 31;
    new_state();
    commit(CORE_LOG);
    commit(ALL);
    commit(CORE_LOG);
    no_faults();
    fsync_fail_errno = EIO;
    fsync_fail_at = 1;
    CHECK_EQ(pkos_gen_switch(st, 1, cat, err, sizeof err), -1);
    no_faults();
    CHECK_EQ(cur(), 1);                  /* documented exception: link replaced */
    CHECK(exists("generations/1/features"));
    pkos_gen_switch(st, 3, cat, err, sizeof err);
    no_faults();
    fsync_fail_errno = EIO;
    fsync_fail_at = 1;
    CHECK_EQ(pkos_gen_rollback(st, cat, &id, err, sizeof err), -1);
    no_faults();
    CHECK_EQ(id, 31);
    CHECK_EQ(cur(), 2);
    CHECK(exists("generations/2/features"));
    rm_rf(st);
}

static void test_readdir_error_is_error(void)
{
    unsigned ids[8], id = 3;
    new_state();
    commit(CORE_LOG);
    commit(ALL);
    readdir_fail_at = 2;
    CHECK_EQ(pkos_gen_list(st, ids, 8, err, sizeof err), -1);
    CHECK(strstr(err, strerror(EIO)) != NULL);
    no_faults();
    readdir_fail_at = 2;
    CHECK_EQ(pkos_gen_commit(st, cat, ALL, &id, err, sizeof err), -1);
    no_faults();
    CHECK_EQ(id, 3);
    CHECK_EQ(cur(), 2);
    readdir_fail_at = 2;
    CHECK_EQ(pkos_gen_latest_valid(st, cat, &id, err, sizeof err), -1);
    readdir_fail_at = 2;
    CHECK_EQ(pkos_gen_rollback(st, cat, &id, err, sizeof err), -1);
    no_faults();
    CHECK_EQ(id, 3);
    CHECK_EQ(cur(), 2);
    rm_rf(st);
}

static void test_commit_dir_rename_error(void)
{
    new_state();
    commit(CORE_LOG);
    rename_fail_to = "2";
    check_failed_commit_keeps_state("rename tmp dir");
    rm_rf(st);
}

static void test_commit_link_rename_error(void)
{
    unsigned id = 31;
    new_state();
    commit(CORE_LOG);
    rename_fail_to = "current";
    CHECK_EQ(pkos_gen_commit(st, cat, ALL, &id, err, sizeof err), -1);
    no_faults();
    CHECK_EQ(id, 31);
    CHECK_EQ(cur(), 1);
    CHECK(!exists("generations/2"));      /* not left behind as a stray generation */
    CHECK(!exists("current.tmp"));
    rm_rf(st);
}

static void test_switch_link_rename_error(void)
{
    new_state();
    commit(CORE_LOG);
    commit(ALL);
    rename_fail_to = "current";
    CHECK_EQ(pkos_gen_switch(st, 1, cat, err, sizeof err), -1);
    no_faults();
    CHECK_EQ(cur(), 2);
    rm_rf(st);
}

/* ---- paths and concurrency ----------------------------------------------- */

static void test_long_state_path(void)
{
    char base[] = "/tmp/pkos-genlong-XXXXXX";
    if (!mkdtemp(base)) abort();
    size_t n = (size_t)snprintf(st, sizeof st, "%s", base);
    while (n < 700) {
        st[n++] = '/';
        memset(st + n, 'd', 150);
        n += 150;
        st[n] = '\0';
        if (mkdir(st, 0755) != 0) abort();
    }
    no_faults();
    CHECK_EQ(commit(CORE_LOG), 1);
    CHECK_EQ(cur(), 1);
    rm_rf(base);
}

static void test_state_path_over_limit(void)
{
    static char p[PATH_MAX + 200];
    unsigned id;
    memset(p, 'x', PATH_MAX + 100);
    p[0] = '/';
    p[PATH_MAX + 100] = '\0';
    CHECK_EQ(pkos_gen_commit(p, cat, CORE_LOG, &id, err, sizeof err), -1);
    CHECK(strstr(err, strerror(ENAMETOOLONG)) != NULL);
}

static void test_concurrent_commits_get_distinct_ids(void)
{
    enum { WRITERS = 8, EACH = 10 };
    unsigned ids[WRITERS * EACH + 8];
    new_state();
    for (int w = 0; w < WRITERS; w++) {
        pid_t pid = fork();
        if (pid == 0) {
            for (int k = 0; k < EACH; k++)
                if (commit(ALL) == 0)
                    _exit(1);
            _exit(0);
        }
    }
    int ok = 1, status;
    while (wait(&status) > 0)
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
            ok = 0;
    CHECK(ok);
    CHECK_EQ(pkos_gen_list(st, ids, WRITERS * EACH + 8, err, sizeof err), WRITERS * EACH);
    for (int i = 0; i < WRITERS * EACH; i++)
        CHECK_EQ(ids[i], (unsigned)(i + 1));
    for (int i = 1; i <= WRITERS * EACH; i++) {
        pkos_set s = 0;
        CHECK_EQ(pkos_gen_read(st, (unsigned)i, cat, &s, err, sizeof err), 0);
        CHECK_EQ(s, ALL);
    }
    CHECK_EQ(cur(), WRITERS * EACH);
    rm_rf(st);
}

int main(void)
{
    cat = calloc(1, sizeof *cat);
    if (pkos_catalog_load("tests/fixtures/catalog-basic", cat, err, sizeof err) != 0) {
        fprintf(stderr, "fixture: %s\n", err);
        return 1;
    }
    RUN(test_no_current_initially);
    RUN(test_commit_and_read);
    RUN(test_commit_empty_set);
    RUN(test_read_empty_file);
    RUN(test_commit_rejects_bits_outside_catalog);
    RUN(test_commit_rejects_unsatisfied_set);
    RUN(test_commit_leaves_no_temporaries);
    RUN(test_current_link_is_relative);
    RUN(test_valid);
    RUN(test_rollback_with_broken_current);
    RUN(test_rollback);
    RUN(test_rollback_picks_nearest_previous);
    RUN(test_rollback_skips_invalid_generations);
    RUN(test_rollback_without_current);
    RUN(test_switch);
    RUN(test_switch_refuses_invalid);
    RUN(test_latest_valid);
    RUN(test_list_ignores_non_canonical_names);
    RUN(test_list_sorted_numerically);
    RUN(test_list_max_too_small_is_error);
    RUN(test_list_without_generations_dir);
    RUN(test_many_generations_beyond_small_buffers);
    RUN(test_id_overflow);
    RUN(test_stale_tmp_with_next_id_is_replaced);
    RUN(test_read_rejects_malformed);
    RUN(test_read_rejects_oversized);
    RUN(test_read_size_boundary);
    RUN(test_read_rejects_fifo_without_hanging);
    RUN(test_read_missing_generation);
    RUN(test_read_broken_entry_is_invalid);
    RUN(test_id_zero_rejected_everywhere);
    RUN(test_read_io_error_is_error);
    RUN(test_symlinked_generation_is_invalid);
    RUN(test_symlinked_generations_dir_is_error);
    RUN(test_open_error_is_error);
    RUN(test_commit_adds_required_features);
    RUN(test_generation_without_locked_feature_is_valid);
    RUN(test_required_dependencies_count_for_validity);
    RUN(test_stale_tmp_with_foreign_files_reports_path);
    RUN(test_rollback_io_error_does_not_skip);
    RUN(test_latest_valid_io_error_does_not_skip);
    RUN(test_current_rejects_malformed);
    RUN(test_current_io_error_is_error);
    RUN(test_commit_survives_short_writes);
    RUN(test_commit_write_error);
    RUN(test_commit_fsync_error);
    RUN(test_commit_fsync_error_each_step);
    RUN(test_commit_final_fsync_error_reports);
    RUN(test_switch_and_rollback_final_fsync_error);
    RUN(test_readdir_error_is_error);
    RUN(test_commit_dir_rename_error);
    RUN(test_commit_link_rename_error);
    RUN(test_switch_link_rename_error);
    RUN(test_long_state_path);
    RUN(test_state_path_over_limit);
    RUN(test_concurrent_commits_get_distinct_ids);
    free(cat);
    return CHECK_DONE();
}
