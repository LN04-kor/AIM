/* SPDX-License-Identifier: MIT */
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
    return CHECK_DONE();
}
