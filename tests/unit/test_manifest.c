/* SPDX-License-Identifier: MIT */
#include <signal.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include "check.h"
#include "../../src/lib/manifest.h"

static struct pkos_manifest m;
static char err[256];

static int parse(const char *s)
{
    err[0] = '\0';
    return pkos_manifest_parse(s, strlen(s), &m, err, sizeof err);
}

static int starts_with(const char *s, const char *prefix)
{
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

static void test_component_ok(void)
{
    CHECK_EQ(parse("kind = component\n"
                   "name = clockd\n"
                   "version = 1\n"
                   "exec = /pkos/bin/clockd\n"
                   "provides = time.now@1\n"
                   "requires = log.write@1\n"
                   "limits.memory = 8M\n"), 0);
    CHECK_EQ(m.kind, PKOS_KIND_COMPONENT);
    CHECK_STREQ(m.name, "clockd");
    CHECK_EQ(m.version, 1);
    CHECK_STREQ(m.exec, "/pkos/bin/clockd");
    CHECK_EQ(m.n_provides, 1);
    CHECK_STREQ(m.provides[0], "time.now@1");
    CHECK_EQ(m.n_requires, 1);
    CHECK_STREQ(m.requires[0], "log.write@1");
    CHECK_EQ(m.memory_max, 8ULL * 1024 * 1024);
    CHECK_EQ(m.net, 0);
}

static void test_feature_ok(void)
{
    CHECK_EQ(parse("kind = feature\nname = core\ntitle = 시스템 핵심\ncomponents =\nlocked = yes"), 0);
    CHECK_EQ(m.kind, PKOS_KIND_FEATURE);
    CHECK_EQ(m.locked, 1);
    CHECK_EQ(m.n_components, 0);
    CHECK_STREQ(m.title, "시스템 핵심");
}

static void test_list_values(void)
{
    CHECK_EQ(parse("kind = feature\nname = net\ntitle = Net\ncomponents = a  b\tc\n"), 0);
    CHECK_EQ(m.n_components, 3);
    CHECK_STREQ(m.components[2], "c");
}

static void test_comments_and_blank_lines(void)
{
    CHECK_EQ(parse("# header\n\nkind = component\n  # indented comment\nname = x\nversion = 2\nexec = /x\n"), 0);
    CHECK_EQ(m.version, 2);
}

static void test_reject_crlf(void)
{
    CHECK_EQ(parse("kind = component\nname = x\r\nversion = 1\nexec = /x\n"), -1);
    CHECK(starts_with(err, "line 2:"));
}

static void test_reject_long_line(void)
{
    char buf[400];
    memset(buf, 'a', sizeof buf);
    memcpy(buf, "name = ", 7);
    buf[300] = '\n';
    buf[301] = '\0';
    CHECK_EQ(parse(buf), -1);
    CHECK(starts_with(err, "line 1:"));
}

static void test_reject_duplicate_key(void)
{
    CHECK_EQ(parse("kind = component\nname = x\nname = y\nversion = 1\nexec = /x\n"), -1);
    CHECK(starts_with(err, "line 3:"));
}

static void test_reject_unknown_key(void)
{
    CHECK_EQ(parse("kind = component\nname = x\ncolour = red\n"), -1);
    CHECK(starts_with(err, "line 3:"));
}

static void test_reject_feature_key_in_component(void)
{
    CHECK_EQ(parse("kind = component\nname = x\nversion = 1\nexec = /x\nlocked = yes\n"), -1);
    CHECK(starts_with(err, "line 5:"));
}

static void test_reject_oversized(void)
{
    static char buf[5001];
    size_t i;
    for (i = 0; i < 5000; i++)
        buf[i] = (i % 50 == 49) ? '\n' : '#';
    CHECK_EQ(pkos_manifest_parse(buf, 5000, &m, err, sizeof err), -1);
}

static void test_reject_bad_iface(void)
{
    CHECK_EQ(parse("kind = component\nname = x\nversion = 1\nexec = /x\nprovides = Time@0\n"), -1);
    CHECK(starts_with(err, "line 5:"));
}

static void test_reject_missing_required(void)
{
    CHECK_EQ(parse("kind = component\nname = x\nversion = 1\n"), -1);
    CHECK(strstr(err, "exec") != NULL);
}

static void test_reject_kind_not_first(void)
{
    CHECK_EQ(parse("name = x\nkind = component\n"), -1);
    CHECK(starts_with(err, "line 1:"));
}

static void test_reject_bad_name(void)
{
    CHECK_EQ(parse("kind = component\nname = Bad_Name\nversion = 1\nexec = /x\n"), -1);
    CHECK(starts_with(err, "line 2:"));
}

static void test_reject_relative_exec(void)
{
    CHECK_EQ(parse("kind = component\nname = x\nversion = 1\nexec = bin/x\n"), -1);
    CHECK(starts_with(err, "line 4:"));
}

static void test_reject_nul_byte(void)
{
    static const char buf[] = "kind = component\nname = x\0y\nversion = 1\nexec = /x\n";
    CHECK_EQ(pkos_manifest_parse(buf, sizeof buf - 1, &m, err, sizeof err), -1);
}

static void test_reject_too_many_list_items(void)
{
    CHECK_EQ(parse("kind = feature\nname = f\ntitle = F\n"
                   "components = a b c d e f g h i j k l m n o p q\n"), -1);
    CHECK(starts_with(err, "line 4:"));
}

static void test_no_trailing_newline_ok(void)
{
    CHECK_EQ(parse("kind = component\nname = x\nversion = 1\nexec = /x"), 0);
    CHECK_STREQ(m.exec, "/x");
}

static int title_parse(const char *title)
{
    char buf[256];
    snprintf(buf, sizeof buf, "kind = feature\nname = f\ntitle = %s\ncomponents =\n", title);
    return parse(buf);
}

static void test_reject_invalid_utf8_byte(void)
{
    CHECK_EQ(title_parse("bad\xff"), -1);
    CHECK(starts_with(err, "line 3:"));
    CHECK(strstr(err, "UTF-8") != NULL);
}

static void test_reject_overlong_utf8(void)
{
    CHECK_EQ(title_parse("\xc0\xaf"), -1);
    CHECK_EQ(title_parse("\xe0\x80\xaf"), -1);
}

static void test_reject_utf8_surrogate(void)
{
    CHECK_EQ(title_parse("\xed\xa0\x80"), -1);
}

static void test_reject_utf8_above_max(void)
{
    CHECK_EQ(title_parse("\xf4\x90\x80\x80"), -1);
}

static void test_reject_truncated_utf8(void)
{
    CHECK_EQ(title_parse("\xe0\xa4"), -1);
    CHECK(starts_with(err, "line 3:"));
}

static void test_reject_invalid_utf8_in_comment(void)
{
    CHECK_EQ(parse("# \xfe\nkind = component\nname = x\nversion = 1\nexec = /x\n"), -1);
    CHECK(starts_with(err, "line 1:"));
}

static void test_reject_escape_sequence(void)
{
    CHECK_EQ(title_parse("\x1b[2Kfake"), -1);
    CHECK(strstr(err, "control character") != NULL);
}

static void test_reject_c1_control(void)
{
    CHECK_EQ(title_parse("a\xc2\x9b" "2K"), -1);
    CHECK(strstr(err, "control character") != NULL);
}

static void test_reject_del(void)
{
    CHECK_EQ(title_parse("a\x7f"), -1);
}

static void test_accept_multibyte_utf8(void)
{
    CHECK_EQ(title_parse("시계 \xf0\x9f\x95\x90"), 0);
    CHECK_STREQ(m.title, "시계 \xf0\x9f\x95\x90");
}

static void test_reject_exec_with_whitespace(void)
{
    CHECK_EQ(parse("kind = component\nname = x\nversion = 1\nexec = /pkos/bin/a b\n"), -1);
    CHECK(starts_with(err, "line 4:"));
    CHECK_EQ(parse("kind = component\nname = x\nversion = 1\nexec = /pkos/bin/a\tb\n"), -1);
}

static void test_accept_tab_in_title(void)
{
    CHECK_EQ(title_parse("a\tb"), 0);
}

/* A component manifest whose exec line is exactly line_len bytes (without '\n'). */
static int parse_with_line_len(size_t line_len)
{
    static char buf[600];
    const char *head = "kind = component\nname = x\nversion = 1\nexec = /";
    size_t h = strlen(head), prefix = strlen("exec = /");
    memcpy(buf, head, h);
    memset(buf + h, 'a', line_len - prefix);
    buf[h + line_len - prefix] = '\n';
    return pkos_manifest_parse(buf, h + line_len - prefix + 1, &m, err, sizeof err);
}

static void test_line_255_bytes_accepted(void)
{
    CHECK_EQ(parse_with_line_len(255), 0);
}

static void test_line_256_bytes_rejected(void)
{
    CHECK_EQ(parse_with_line_len(256), -1);
    CHECK(starts_with(err, "line 4:"));
}

/* Valid manifest padded with comment lines to exactly total bytes. */
static size_t padded_manifest(char *buf, size_t total)
{
    const char *head = "kind = component\nname = x\nversion = 1\nexec = /x\n";
    size_t n = strlen(head);
    memcpy(buf, head, n);
    while (n < total) {
        size_t chunk = total - n > 200 ? 200 : total - n;
        memset(buf + n, '#', chunk);
        buf[n + chunk - 1] = '\n';
        n += chunk;
    }
    return n;
}

static void test_file_4096_bytes_accepted(void)
{
    static char buf[4200];
    CHECK_EQ(pkos_manifest_parse(buf, padded_manifest(buf, 4096), &m, err, sizeof err), 0);
}

static void test_file_4097_bytes_rejected(void)
{
    static char buf[4200];
    CHECK_EQ(pkos_manifest_parse(buf, padded_manifest(buf, 4097), &m, err, sizeof err), -1);
    CHECK(starts_with(err, "line 0:"));
}

static int load_from_temp(const char *data, size_t len)
{
    char path[] = "/tmp/pkos-manifest-XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0)
        return -2;
    if (write(fd, data, len) != (ssize_t)len) {
        close(fd);
        unlink(path);
        return -2;
    }
    close(fd);
    int r = pkos_manifest_load(path, &m, err, sizeof err);
    unlink(path);
    return r;
}

static void test_load_size_boundary(void)
{
    static char buf[4200];
    CHECK_EQ(load_from_temp(buf, padded_manifest(buf, 4096)), 0);
    CHECK_EQ(load_from_temp(buf, padded_manifest(buf, 4097)), -1);
}

static void test_reject_cr_mid_line(void)
{
    CHECK_EQ(parse("kind = component\nname = x\nversion = 1\nexec = /a\rb\n"), -1);
    CHECK(starts_with(err, "line 4:"));
    CHECK(strstr(err, "CR not allowed") != NULL);
}

#define COMP_HEAD "kind = component\nname = x\nversion = 1\nexec = /x\n"
#define FEAT_HEAD "kind = feature\nname = f\ntitle = F\ncomponents =\n"

static void test_error_leaves_output_untouched(void)
{
    struct pkos_manifest before;
    memset(&m, 0xa5, sizeof m);
    memcpy(&before, &m, sizeof m);
    CHECK_EQ(parse(COMP_HEAD "colour = red\n"), -1);
    CHECK(memcmp(&before, &m, sizeof m) == 0);
}

static void test_exact_length_buffer_no_overread(void)
{
    /* No NUL terminator after the data: ASan reports any read past len. */
    static const char text[] = "kind = component\nname = x\nversion = 1\nexec = /pkos/bin/x";
    size_t n = sizeof text - 1;
    char *buf = malloc(n);
    memcpy(buf, text, n);
    CHECK_EQ(pkos_manifest_parse(buf, n, &m, err, sizeof err), 0);
    CHECK_STREQ(m.exec, "/pkos/bin/x");
    free(buf);
}

static void test_err_buffer_null_and_small(void)
{
    char small[8];
    CHECK_EQ(pkos_manifest_parse("bogus", 5, &m, NULL, 0), -1);
    memset(small, 'z', sizeof small);
    CHECK_EQ(pkos_manifest_parse("bogus", 5, &m, small, sizeof small), -1);
    CHECK(memchr(small, '\0', sizeof small) != NULL);
}

static void test_empty_input(void)
{
    CHECK_EQ(pkos_manifest_parse("", 0, &m, err, sizeof err), -1);
    CHECK(starts_with(err, "line 0:"));
    CHECK(strstr(err, "kind") != NULL);
}

static void test_component_defaults(void)
{
    CHECK_EQ(parse(COMP_HEAD), 0);
    CHECK_EQ(m.n_provides, 0);
    CHECK_EQ(m.n_requires, 0);
    CHECK_EQ(m.n_ro_paths, 0);
    CHECK_EQ(m.net, 0);
    CHECK_EQ(m.memory_max, 0);
}

static void test_feature_defaults(void)
{
    CHECK_EQ(parse(FEAT_HEAD), 0);
    CHECK_EQ(m.locked, 0);
}

static void test_sandbox_keys(void)
{
    CHECK_EQ(parse(COMP_HEAD "sandbox.ro_paths = /pkos/bin /usr/share\nsandbox.net = yes\n"), 0);
    CHECK_EQ(m.n_ro_paths, 2);
    CHECK_STREQ(m.ro_paths[1], "/usr/share");
    CHECK_EQ(m.net, 1);
    CHECK_EQ(parse(COMP_HEAD "sandbox.ro_paths = relative\n"), -1);
    CHECK_EQ(parse(COMP_HEAD "sandbox.net = true\n"), -1);
}

static void test_memory_values(void)
{
    CHECK_EQ(parse(COMP_HEAD "limits.memory = 4K\n"), 0);
    CHECK_EQ(m.memory_max, 4096);
    CHECK_EQ(parse(COMP_HEAD "limits.memory = 2G\n"), 0);
    CHECK_EQ(m.memory_max, 2ULL << 30);
    /* Omitting the key means "no limit"; an explicit 0 is ambiguous and refused. */
    CHECK_EQ(parse(COMP_HEAD "limits.memory = 0\n"), -1);
    CHECK(strstr(err, "invalid size") != NULL);
    CHECK_EQ(parse(COMP_HEAD "limits.memory = 0K\n"), -1);
    CHECK_EQ(parse(COMP_HEAD "limits.memory = 0G\n"), -1);
    CHECK_EQ(parse(COMP_HEAD "limits.memory = 1\n"), 0);
    CHECK_EQ(m.memory_max, 1);
    CHECK_EQ(parse(COMP_HEAD "limits.memory = 1234\n"), 0);
    CHECK_EQ(m.memory_max, 1234);
    CHECK_EQ(parse(COMP_HEAD "limits.memory = 8m\n"), -1);
    CHECK_EQ(parse(COMP_HEAD "limits.memory = M\n"), -1);
    CHECK_EQ(parse(COMP_HEAD "limits.memory = -1\n"), -1);
    CHECK_EQ(parse(COMP_HEAD "limits.memory = 18446744073709551615\n"), 0);
    CHECK_EQ(parse(COMP_HEAD "limits.memory = 18446744073709551616\n"), -1);
    CHECK_EQ(parse(COMP_HEAD "limits.memory = 17179869184G\n"), -1);
}

static void test_version_bounds(void)
{
    CHECK_EQ(parse("kind = component\nname = x\nversion = 1000000\nexec = /x\n"), 0);
    CHECK_EQ(m.version, 1000000);
    CHECK_EQ(parse("kind = component\nname = x\nversion = 1000001\nexec = /x\n"), -1);
    CHECK_EQ(parse("kind = component\nname = x\nversion = 0\nexec = /x\n"), -1);
    CHECK_EQ(parse("kind = component\nname = x\nversion = 1.0\nexec = /x\n"), -1);
}

static void test_reject_leading_zero_numbers(void)
{
    CHECK_EQ(parse("kind = component\nname = x\nversion = 01\nexec = /x\n"), -1);
    CHECK(starts_with(err, "line 3:"));
    CHECK_EQ(parse(COMP_HEAD "limits.memory = 08M\n"), -1);
}

static void fill(char *dst, char c, size_t n) { memset(dst, c, n); dst[n] = '\0'; }

static void test_name_length_boundary(void)
{
    char name[80], buf[200];
    fill(name, 'n', 63);
    snprintf(buf, sizeof buf, "kind = component\nname = %s\nversion = 1\nexec = /x\n", name);
    CHECK_EQ(parse(buf), 0);
    fill(name, 'n', 64);
    snprintf(buf, sizeof buf, "kind = component\nname = %s\nversion = 1\nexec = /x\n", name);
    CHECK_EQ(parse(buf), -1);
}

static void test_iface_length_boundary(void)
{
    char iface[80], buf[200];
    fill(iface, 'i', 61);
    strcat(iface, "@1");                      /* 63 bytes */
    snprintf(buf, sizeof buf, COMP_HEAD "provides = %s\n", iface);
    CHECK_EQ(parse(buf), 0);
    fill(iface, 'i', 62);
    strcat(iface, "@1");                      /* 64 bytes */
    snprintf(buf, sizeof buf, COMP_HEAD "provides = %s\n", iface);
    CHECK_EQ(parse(buf), -1);
}

static void test_iface_forms(void)
{
    CHECK_EQ(parse(COMP_HEAD "provides = a@1 a.b.c@10 x9@123\n"), 0);
    CHECK_EQ(m.n_provides, 3);
    CHECK_EQ(parse(COMP_HEAD "provides = a@\n"), -1);
    CHECK_EQ(parse(COMP_HEAD "provides = @1\n"), -1);
    CHECK_EQ(parse(COMP_HEAD "provides = a@01\n"), -1);
    CHECK_EQ(parse(COMP_HEAD "provides = a@1x\n"), -1);
    CHECK_EQ(parse(COMP_HEAD "provides = a\n"), -1);
    CHECK_EQ(parse(COMP_HEAD "provides = a-b@1\n"), -1);
    CHECK_EQ(parse(COMP_HEAD "provides = 1a@1\n"), -1);
}

static void test_title_length_boundary(void)
{
    char title[200];
    fill(title, 't', 127);
    CHECK_EQ(title_parse(title), 0);
    fill(title, 't', 128);
    CHECK_EQ(title_parse(title), -1);
    CHECK_EQ(parse("kind = feature\nname = f\ntitle =\ncomponents =\n"), -1);
}

static void test_feature_rejects_component_keys(void)
{
    CHECK_EQ(parse(FEAT_HEAD "exec = /x\n"), -1);
    CHECK(starts_with(err, "line 5:"));
    CHECK_EQ(parse(FEAT_HEAD "provides = a@1\n"), -1);
}

static void test_feature_missing_required(void)
{
    CHECK_EQ(parse("kind = feature\nname = f\ncomponents =\n"), -1);
    CHECK(strstr(err, "title") != NULL);
    CHECK_EQ(parse("kind = feature\nname = f\ntitle = F\n"), -1);
    CHECK(strstr(err, "components") != NULL);
}

static void test_reject_duplicate_kind(void)
{
    CHECK_EQ(parse("kind = component\nkind = component\nname = x\nversion = 1\nexec = /x\n"), -1);
    CHECK(starts_with(err, "line 2:"));
}

static void test_reject_empty_name_and_key(void)
{
    CHECK_EQ(parse("kind = component\nname =\nversion = 1\nexec = /x\n"), -1);
    CHECK(starts_with(err, "line 2:"));
    CHECK_EQ(parse("kind = component\n = x\n"), -1);
    CHECK(starts_with(err, "line 2:"));
    CHECK_EQ(parse("kind = component\njustakey\n"), -1);
    CHECK(starts_with(err, "line 2:"));
}

static void test_reject_bad_kind_value(void)
{
    CHECK_EQ(parse("kind = service\n"), -1);
    CHECK(starts_with(err, "line 1:"));
}

static void test_reject_duplicate_list_item(void)
{
    CHECK_EQ(parse("kind = feature\nname = f\ntitle = F\ncomponents = a b a\n"), -1);
    CHECK(starts_with(err, "line 4:"));
    CHECK_EQ(parse(COMP_HEAD "provides = x@1 x@1\n"), -1);
    CHECK_EQ(parse(COMP_HEAD "sandbox.ro_paths = /a /a\n"), -1);
}

static void test_line_numbers_count_skipped_lines(void)
{
    CHECK_EQ(parse("# c\n\n   \n\t\nkind = component\nbogus = 1\n"), -1);
    CHECK(starts_with(err, "line 6:"));
}

static void test_load_missing_file(void)
{
    CHECK_EQ(pkos_manifest_load("/nonexistent/pkos/x.comp", &m, err, sizeof err), -1);
    CHECK(strstr(err, "/nonexistent/pkos/x.comp") != NULL);
}

static void test_values_and_keys_are_trimmed(void)
{
    CHECK_EQ(parse("  kind\t=  component \t\n\tname=x  \nversion =1\t\nexec= /x \n"), 0);
    CHECK_STREQ(m.name, "x");
    CHECK_STREQ(m.exec, "/x");
    CHECK_EQ(title_parse("  spaced title \t"), 0);
    CHECK_STREQ(m.title, "spaced title");
}

static void on_alarm(int sig)
{
    (void)sig;
    static const char msg[] = "test_load_rejects_fifo: pkos_manifest_load blocked on a FIFO\n";
    if (write(2, msg, sizeof msg - 1) < 0) { /* nothing else to do */ }
    _exit(1);
}

static void test_load_rejects_fifo(void)
{
    /* open() on a FIFO blocks until a writer appears; a FIFO named *.comp in
     * the catalog must fail fast instead of hanging boot. */
    char dir[] = "/tmp/pkos-fifo-XXXXXX", path[64];
    CHECK(mkdtemp(dir) != NULL);
    snprintf(path, sizeof path, "%s/x.comp", dir);
    CHECK_EQ(mkfifo(path, 0644), 0);
    signal(SIGALRM, on_alarm);
    alarm(5);
    CHECK_EQ(pkos_manifest_load(path, &m, err, sizeof err), -1);
    alarm(0);
    CHECK(strstr(err, "not a regular file") != NULL);
    unlink(path);
    rmdir(dir);
}

static void test_load_rejects_directory(void)
{
    char dir[] = "/tmp/pkos-dir-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    CHECK_EQ(pkos_manifest_load(dir, &m, err, sizeof err), -1);
    CHECK(strstr(err, "not a regular file") != NULL);
    rmdir(dir);
}

int main(void)
{
    RUN(test_component_ok);
    RUN(test_feature_ok);
    RUN(test_list_values);
    RUN(test_comments_and_blank_lines);
    RUN(test_reject_crlf);
    RUN(test_reject_long_line);
    RUN(test_reject_duplicate_key);
    RUN(test_reject_unknown_key);
    RUN(test_reject_feature_key_in_component);
    RUN(test_reject_oversized);
    RUN(test_reject_bad_iface);
    RUN(test_reject_missing_required);
    RUN(test_reject_kind_not_first);
    RUN(test_reject_bad_name);
    RUN(test_reject_relative_exec);
    RUN(test_reject_nul_byte);
    RUN(test_reject_too_many_list_items);
    RUN(test_no_trailing_newline_ok);
    RUN(test_reject_invalid_utf8_byte);
    RUN(test_reject_overlong_utf8);
    RUN(test_reject_utf8_surrogate);
    RUN(test_reject_utf8_above_max);
    RUN(test_reject_truncated_utf8);
    RUN(test_reject_invalid_utf8_in_comment);
    RUN(test_reject_escape_sequence);
    RUN(test_reject_c1_control);
    RUN(test_reject_del);
    RUN(test_accept_multibyte_utf8);
    RUN(test_reject_exec_with_whitespace);
    RUN(test_accept_tab_in_title);
    RUN(test_line_255_bytes_accepted);
    RUN(test_line_256_bytes_rejected);
    RUN(test_file_4096_bytes_accepted);
    RUN(test_file_4097_bytes_rejected);
    RUN(test_load_size_boundary);
    RUN(test_reject_cr_mid_line);
    RUN(test_error_leaves_output_untouched);
    RUN(test_exact_length_buffer_no_overread);
    RUN(test_err_buffer_null_and_small);
    RUN(test_empty_input);
    RUN(test_component_defaults);
    RUN(test_feature_defaults);
    RUN(test_sandbox_keys);
    RUN(test_memory_values);
    RUN(test_version_bounds);
    RUN(test_reject_leading_zero_numbers);
    RUN(test_name_length_boundary);
    RUN(test_iface_length_boundary);
    RUN(test_iface_forms);
    RUN(test_title_length_boundary);
    RUN(test_feature_rejects_component_keys);
    RUN(test_feature_missing_required);
    RUN(test_reject_duplicate_kind);
    RUN(test_reject_empty_name_and_key);
    RUN(test_reject_bad_kind_value);
    RUN(test_reject_duplicate_list_item);
    RUN(test_line_numbers_count_skipped_lines);
    RUN(test_load_missing_file);
    RUN(test_values_and_keys_are_trimmed);
    RUN(test_load_rejects_fifo);
    RUN(test_load_rejects_directory);
    return CHECK_DONE();
}
