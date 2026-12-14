/* SPDX-License-Identifier: MIT */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include "check.h"
#include "../../src/lib/proto.h"

/* ---- raw wire builder (independent of the codec) ------------------------- */

struct raw { uint8_t b[PKOS_MSG_MAX + 256]; size_t n; };

static void w16(struct raw *r, unsigned v) { r->b[r->n++] = v & 0xff; r->b[r->n++] = (v >> 8) & 0xff; }
static void w32(struct raw *r, unsigned long v) { w16(r, v & 0xffff); w16(r, (v >> 16) & 0xffff); }
static void wbytes(struct raw *r, const void *p, size_t n) { memcpy(r->b + r->n, p, n); r->n += n; }

static void hdr(struct raw *r, unsigned ver, unsigned type) { r->n = 0; w16(r, ver); w16(r, type); w32(r, 0); }
static void tlv(struct raw *r, unsigned tag, const void *v, size_t n) { w16(r, tag); w16(r, (unsigned)n); wbytes(r, v, n); }
static void tlvs(struct raw *r, unsigned tag, const char *s) { tlv(r, tag, s, strlen(s)); }
static void tlvu(struct raw *r, unsigned tag, unsigned long v) { uint8_t b[4] = { v & 0xff, (v >> 8) & 0xff, (v >> 16) & 0xff, (v >> 24) & 0xff }; tlv(r, tag, b, 4); }
/* Fix up body_len to match the bytes written. */
static void fin(struct raw *r) { unsigned long n = r->n - 8; r->b[4] = n & 0xff; r->b[5] = (n >> 8) & 0xff; r->b[6] = (n >> 16) & 0xff; r->b[7] = (n >> 24) & 0xff; }

static struct pkos_msg m, m2;

/* Decodes from an exact-size heap copy so that ASan catches any overread. */
static int dec(struct raw *r)
{
    uint8_t *copy = malloc(r->n ? r->n : 1);
    memcpy(copy, r->b, r->n);
    int ret = pkos_msg_decode(copy, r->n, &m);
    free(copy);
    return ret;
}

/* ---- encode / decode ------------------------------------------------------ */

static void test_golden_connect(void)
{
    static const uint8_t want[] = {
        0x01, 0x00, 0x03, 0x00, 0x0e, 0x00, 0x00, 0x00,
        0x02, 0x00, 0x0a, 0x00, 't', 'i', 'm', 'e', '.', 'n', 'o', 'w', '@', '1',
    };
    uint8_t out[64];
    char s[32];
    pkos_msg_init(&m, PKOS_MSG_CONNECT);
    CHECK_EQ(pkos_msg_put_str(&m, PKOS_TAG_IFACE, "time.now@1"), 0);
    CHECK_EQ(pkos_msg_encode(&m, out, sizeof out), (ssize_t)sizeof want);
    CHECK(memcmp(out, want, sizeof want) == 0);
    CHECK_EQ(pkos_msg_decode(want, sizeof want, &m2), 0);
    CHECK_EQ(m2.type, PKOS_MSG_CONNECT);
    CHECK_EQ(pkos_msg_get_str(&m2, PKOS_TAG_IFACE, s, sizeof s), 0);
    CHECK_STREQ(s, "time.now@1");
}

static void test_golden_denied_u32(void)
{
    static const uint8_t want[] = {
        0x01, 0x00, 0x05, 0x00, 0x08, 0x00, 0x00, 0x00,
        0x03, 0x00, 0x04, 0x00, 0x02, 0x00, 0x00, 0x00,
    };
    uint8_t out[64];
    uint32_t v = 0;
    pkos_msg_init(&m, PKOS_MSG_DENIED);
    CHECK_EQ(pkos_msg_put_u32(&m, PKOS_TAG_REASON, PKOS_DENY_NO_PROVIDER), 0);
    CHECK_EQ(pkos_msg_encode(&m, out, sizeof out), (ssize_t)sizeof want);
    CHECK(memcmp(out, want, sizeof want) == 0);
    CHECK_EQ(pkos_msg_decode(want, sizeof want, &m2), 0);
    CHECK_EQ(pkos_msg_get_u32(&m2, PKOS_TAG_REASON, &v), 0);
    CHECK_EQ(v, 2);
}

/* docs/protocol.md §8, third example. */
static void test_golden_status_item(void)
{
    static const uint8_t want[] = {
        0x01, 0x00, 0x0a, 0x00, 0x10, 0x00, 0x00, 0x00,
        0x01, 0x00, 0x04, 0x00, 0x6c, 0x6f, 0x67, 0x64,
        0x06, 0x00, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00,
    };
    uint8_t out[64];
    uint32_t v = 0;
    pkos_msg_init(&m, PKOS_MSG_STATUS_ITEM);
    CHECK_EQ(pkos_msg_put_str(&m, PKOS_TAG_NAME, "logd"), 0);
    CHECK_EQ(pkos_msg_put_u32(&m, PKOS_TAG_STATE, PKOS_STATE_RUNNING), 0);
    CHECK_EQ(pkos_msg_encode(&m, out, sizeof out), (ssize_t)sizeof want);
    CHECK(memcmp(out, want, sizeof want) == 0);
    CHECK_EQ(pkos_msg_decode(want, sizeof want, &m2), 0);
    CHECK_EQ(pkos_msg_get_u32(&m2, PKOS_TAG_STATE, &v), 0);
    CHECK_EQ(v, PKOS_STATE_RUNNING);
}

/* Every system message in its documented shape decodes and re-encodes to the
 * same bytes. */
static void test_system_schemas_accepted(void)
{
    struct raw r;
    uint8_t out[PKOS_MSG_MAX];
#define OK(build) do { build; fin(&r); \
        if (dec(&r) != 0) { fprintf(stderr, "  rejected: %s\n", #build); check_failures++; } \
        else { ssize_t k = pkos_msg_encode(&m, out, sizeof out); \
               if (k != (ssize_t)r.n || memcmp(out, r.b, r.n) != 0) { fprintf(stderr, "  re-encode differs: %s\n", #build); check_failures++; } } \
    } while (0)
    OK((hdr(&r, 1, 1), tlvs(&r, 1, "logd")));
    OK((hdr(&r, 1, 2), tlvs(&r, 1, "logd")));
    OK((hdr(&r, 1, 3), tlvs(&r, 2, "log.write@1")));
    OK((hdr(&r, 1, 4), tlvs(&r, 2, "log.write@1")));
    OK((hdr(&r, 1, 5), tlvs(&r, 2, "log.write@1"), tlvu(&r, 3, 1)));
    OK((hdr(&r, 1, 5), tlvu(&r, 3, 3)));                          /* MALFORMED: no IFACE */
    OK((hdr(&r, 1, 5), tlvu(&r, 3, 2), tlvs(&r, 2, "a@1")));      /* order is free */
    OK((hdr(&r, 1, 6), tlvs(&r, 2, "log.write@1"), tlvs(&r, 4, "clockd")));
    OK((hdr(&r, 1, 7)));
    OK((hdr(&r, 1, 8), tlvs(&r, 5, "ok generation 2")));
    OK((hdr(&r, 1, 8), tlvs(&r, 5, "logd running\nclockd stopped\n")));
    OK((hdr(&r, 1, 8), tlvs(&r, 5, "오류:\t한글")));
    OK((hdr(&r, 1, 8), tlvs(&r, 5, "")));
    OK((hdr(&r, 1, 9)));
    OK((hdr(&r, 1, 10), tlvs(&r, 1, "logd"), tlvu(&r, 6, 1)));
    OK((hdr(&r, 1, 10), tlvu(&r, 6, 3), tlvs(&r, 1, "clockd")));   /* order is free */
    OK((hdr(&r, 1, 11), tlvu(&r, 7, 0)));
    OK((hdr(&r, 1, 11), tlvu(&r, 7, 64)));
    OK((hdr(&r, 1, 100)));
    OK((hdr(&r, 1, 65535), tlvs(&r, 7, "x"), tlv(&r, 9, "\0\x01\xff", 3)));
#undef OK
}

static void expect_reject(struct raw *r, const char *what)
{
    memset(&m, 0x5a, sizeof m);
    struct pkos_msg before = m;
    if (dec(r) != -1) {
        fprintf(stderr, "  accepted: %s\n", what);
        check_failures++;
    } else if (memcmp(&m, &before, sizeof m) != 0) {
        fprintf(stderr, "  output modified on error: %s\n", what);
        check_failures++;
    }
}

static void test_decode_rejects_framing(void)
{
    struct raw r;
    for (size_t k = 0; k < 8; k++) { hdr(&r, 1, 7); r.n = k; expect_reject(&r, "short header"); }
    hdr(&r, 1, 7); r.n = 0;                          expect_reject(&r, "empty");
    hdr(&r, 2, 7); fin(&r);                          expect_reject(&r, "version 2");
    hdr(&r, 0, 7); fin(&r);                          expect_reject(&r, "version 0");
    hdr(&r, 1, 0); fin(&r);                          expect_reject(&r, "type 0");
    hdr(&r, 1, 12); fin(&r);                         expect_reject(&r, "reserved type 12");
    hdr(&r, 1, 99); fin(&r);                         expect_reject(&r, "reserved type 99");
    hdr(&r, 1, 9); w16(&r, 0); fin(&r); r.b[4]++;    expect_reject(&r, "body_len larger than packet");
    hdr(&r, 1, 100); tlvs(&r, 5, "ab"); fin(&r); r.b[4]--;
                                                     expect_reject(&r, "body_len smaller than packet");
    hdr(&r, 1, 100); tlvs(&r, 5, "ab"); tlvs(&r, 6, "cd"); fin(&r); r.b[4] = 6;
                                                     expect_reject(&r, "body_len ends on a TLV boundary before the packet");
    hdr(&r, 1, 100); tlvs(&r, 5, "ab"); fin(&r); r.b[7] = 0x80;
                                                     expect_reject(&r, "huge body_len");
    hdr(&r, 1, 100); w16(&r, 5); w16(&r, 0) /* 3 bytes of TLV header */; r.n--; fin(&r);
                                                     expect_reject(&r, "truncated TLV header");
    hdr(&r, 1, 100); w16(&r, 5); w16(&r, 3); wbytes(&r, "ab", 2); fin(&r);
                                                     expect_reject(&r, "TLV overruns body");
    hdr(&r, 1, 100); tlvs(&r, 0, "x"); fin(&r);      expect_reject(&r, "tag 0");
    hdr(&r, 1, 100); tlvs(&r, 5, "x"); tlvs(&r, 5, "y"); fin(&r);
                                                     expect_reject(&r, "duplicate tag");
    hdr(&r, 1, 100); for (int i = 1; i <= 17; i++) tlvs(&r, (unsigned)i, "v"); fin(&r);
                                                     expect_reject(&r, "17 TLVs");
}

static void test_decode_size_boundary(void)
{
    struct raw r;
    static char v[PKOS_MSG_MAX];
    memset(v, 'a', sizeof v);
    /* 8 header + 4 TLV header + value = 4096 exactly. */
    hdr(&r, 1, 100); tlv(&r, 5, v, PKOS_MSG_MAX - 12); fin(&r);
    CHECK_EQ(r.n, PKOS_MSG_MAX);
    CHECK_EQ(dec(&r), 0);
    CHECK_EQ(m.body_len, PKOS_MSG_BODY_MAX);
    hdr(&r, 1, 100); tlv(&r, 5, v, PKOS_MSG_MAX - 11); fin(&r);
    CHECK_EQ(r.n, PKOS_MSG_MAX + 1);
    expect_reject(&r, "4097 bytes");
    hdr(&r, 1, 100); for (int i = 1; i <= 16; i++) tlvs(&r, (unsigned)i, "v"); fin(&r);
    CHECK_EQ(dec(&r), 0);
    CHECK_EQ(m.n_tlv, 16);
}

static void test_decode_rejects_schema(void)
{
    struct raw r;
    char ctl[] = "a\x1b[2Jb";
    hdr(&r, 1, 3); fin(&r);                                       expect_reject(&r, "CONNECT without IFACE");
    hdr(&r, 1, 3); tlvs(&r, 2, "a@1"); tlvs(&r, 1, "x"); fin(&r); expect_reject(&r, "CONNECT with extra NAME");
    hdr(&r, 1, 3); tlvs(&r, 2, "a@1"); tlvs(&r, 9, "x"); fin(&r); expect_reject(&r, "CONNECT with unknown tag");
    hdr(&r, 1, 3); tlvs(&r, 2, "time.now"); fin(&r);              expect_reject(&r, "IFACE without version");
    hdr(&r, 1, 3); tlvs(&r, 2, "Time.now@1"); fin(&r);            expect_reject(&r, "IFACE uppercase");
    hdr(&r, 1, 3); tlvs(&r, 2, "a@01"); fin(&r);                  expect_reject(&r, "IFACE leading zero");
    hdr(&r, 1, 3); tlv(&r, 2, "a@1\0", 4); fin(&r);               expect_reject(&r, "IFACE with NUL");
    hdr(&r, 1, 1); tlvs(&r, 1, ""); fin(&r);                      expect_reject(&r, "empty NAME");
    hdr(&r, 1, 1); tlvs(&r, 1, "log d"); fin(&r);                 expect_reject(&r, "NAME with space");
    hdr(&r, 1, 1); tlvs(&r, 1, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"); fin(&r);
                                                                  expect_reject(&r, "NAME 64 bytes");
    hdr(&r, 1, 6); tlvs(&r, 2, "a@1"); fin(&r);                   expect_reject(&r, "INCOMING without PEER");
    hdr(&r, 1, 6); tlvs(&r, 2, "a@1"); tlvs(&r, 4, "-x"); fin(&r); expect_reject(&r, "PEER invalid");
    hdr(&r, 1, 5); tlvs(&r, 2, "a@1"); fin(&r);                   expect_reject(&r, "DENIED without REASON");
    hdr(&r, 1, 5); tlv(&r, 3, "\1\0\0", 3); fin(&r);              expect_reject(&r, "REASON 3 bytes");
    hdr(&r, 1, 5); tlv(&r, 3, "\1\0\0\0\0", 5); fin(&r);          expect_reject(&r, "REASON 5 bytes");
    hdr(&r, 1, 5); tlvu(&r, 3, 0); fin(&r);                       expect_reject(&r, "REASON 0");
    hdr(&r, 1, 5); tlvu(&r, 3, 4); fin(&r);                       expect_reject(&r, "REASON 4");
    hdr(&r, 1, 7); tlvs(&r, 5, "x"); fin(&r);                     expect_reject(&r, "RECONCILE with TLV");
    hdr(&r, 1, 9); tlvs(&r, 5, "x"); fin(&r);                     expect_reject(&r, "STATUS with TLV");
    hdr(&r, 1, 8); fin(&r);                                       expect_reject(&r, "RESULT without TEXT");
    hdr(&r, 1, 10); tlvs(&r, 1, "logd"); fin(&r);                 expect_reject(&r, "STATUS_ITEM without STATE");
    hdr(&r, 1, 10); tlvu(&r, 6, 1); fin(&r);                      expect_reject(&r, "STATUS_ITEM without NAME");
    hdr(&r, 1, 10); tlvs(&r, 1, "logd"); tlvu(&r, 6, 0); fin(&r); expect_reject(&r, "STATE 0");
    hdr(&r, 1, 10); tlvs(&r, 1, "logd"); tlvu(&r, 6, 4); fin(&r); expect_reject(&r, "STATE 4");
    hdr(&r, 1, 10); tlvs(&r, 1, "logd"); tlv(&r, 6, "\1\0\0", 3); fin(&r);
                                                                  expect_reject(&r, "STATE 3 bytes");
    hdr(&r, 1, 10); tlvs(&r, 1, "logd"); tlv(&r, 6, "\1\0\0\0\0", 5); fin(&r);
                                                                  expect_reject(&r, "STATE 5 bytes");
    hdr(&r, 1, 10); tlvs(&r, 1, "Logd"); tlvu(&r, 6, 1); fin(&r); expect_reject(&r, "STATUS_ITEM bad NAME");
    hdr(&r, 1, 10); tlvs(&r, 1, "logd"); tlvu(&r, 6, 1); tlvs(&r, 5, "x"); fin(&r);
                                                                  expect_reject(&r, "STATUS_ITEM with TEXT");
    hdr(&r, 1, 11); fin(&r);                                      expect_reject(&r, "STATUS_END without COUNT");
    hdr(&r, 1, 11); tlv(&r, 7, "\1\0\0\0\0", 5); fin(&r);          expect_reject(&r, "COUNT 5 bytes");
    hdr(&r, 1, 11); tlvu(&r, 7, 1); tlvs(&r, 1, "logd"); fin(&r); expect_reject(&r, "STATUS_END with NAME");
    hdr(&r, 1, 7); tlvu(&r, 6, 1); fin(&r);                       expect_reject(&r, "STATE on RECONCILE");
    hdr(&r, 1, 8); tlvs(&r, 5, ctl); fin(&r);                     expect_reject(&r, "TEXT with ESC");
    hdr(&r, 1, 8); tlvs(&r, 5, "a\rb"); fin(&r);                  expect_reject(&r, "TEXT with CR");
    hdr(&r, 1, 8); tlvs(&r, 5, "\xc3\x28"); fin(&r);              expect_reject(&r, "TEXT invalid UTF-8");
    hdr(&r, 1, 8); tlvs(&r, 5, "\xc2\x9b"); fin(&r);              expect_reject(&r, "TEXT C1 control");
    hdr(&r, 1, 8); tlv(&r, 5, "a\0b", 3); fin(&r);                expect_reject(&r, "TEXT with NUL");
}

/* ---- builder and accessors ------------------------------------------------ */

static void test_put_limits_leave_message_unchanged(void)
{
    static char big[PKOS_MSG_MAX];
    struct pkos_msg before;
    pkos_msg_init(&m, 200);
    CHECK_EQ(pkos_msg_put_str(&m, 0, "x"), -1);
    CHECK_EQ(pkos_msg_put_str(&m, 5, "x"), 0);
    before = m;
    CHECK_EQ(pkos_msg_put_str(&m, 5, "y"), -1);                      /* duplicate */
    CHECK_EQ(pkos_msg_put_u32(&m, 5, 1), -1);
    CHECK(memcmp(&m, &before, sizeof m) == 0);
    /* Fill the body exactly: 4088 - 5 used = 4083 = 4 + 4079. */
    memset(big, 'a', PKOS_MSG_BODY_MAX - 5 - 4 + 1);
    big[PKOS_MSG_BODY_MAX - 5 - 4 + 1] = '\0';
    before = m;
    CHECK_EQ(pkos_msg_put_str(&m, 6, big), -1);                      /* one byte too many */
    CHECK(memcmp(&m, &before, sizeof m) == 0);
    big[PKOS_MSG_BODY_MAX - 5 - 4] = '\0';
    CHECK_EQ(pkos_msg_put_str(&m, 6, big), 0);
    CHECK_EQ(m.body_len, PKOS_MSG_BODY_MAX);
    CHECK_EQ(pkos_msg_put_str(&m, 7, ""), -1);                       /* no room for a TLV header */

    pkos_msg_init(&m, 200);
    for (int i = 1; i <= 16; i++)
        CHECK_EQ(pkos_msg_put_str(&m, (uint16_t)i, "v"), 0);
    CHECK_EQ(pkos_msg_put_str(&m, 17, "v"), -1);
    CHECK_EQ(m.n_tlv, 16);
}

static void test_get_str_contract(void)
{
    char dst[8];
    pkos_msg_init(&m, 200);
    pkos_msg_put_str(&m, 5, "abcdefg");                              /* 7 bytes */
    memset(dst, 'Z', sizeof dst);
    CHECK_EQ(pkos_msg_get_str(&m, 5, dst, 7), -1);                   /* no room for NUL */
    CHECK_EQ(dst[0], 'Z');
    CHECK_EQ(pkos_msg_get_str(&m, 5, dst, 8), 0);
    CHECK_STREQ(dst, "abcdefg");
    CHECK_EQ(pkos_msg_get_str(&m, 6, dst, 8), -1);                   /* absent */
    CHECK_EQ(pkos_msg_get_str(&m, 5, NULL, 0), -1);
}

static void test_get_str_rejects_nul_in_app_message(void)
{
    struct raw r;
    char dst[16] = "keep";
    hdr(&r, 1, 100); tlv(&r, 5, "a\0b", 3); fin(&r);
    CHECK_EQ(dec(&r), 0);                                            /* structure is fine */
    CHECK_EQ(pkos_msg_get_str(&m, 5, dst, sizeof dst), -1);
    CHECK_STREQ(dst, "keep");
}

static void test_get_text_rules(void)
{
    struct raw r;
    char dst[64] = "keep";
    hdr(&r, 1, 100); tlvs(&r, 5, "a\x1b[31mred"); tlvs(&r, 6, "줄1\n\t줄2"); tlvs(&r, 7, "\xed\xa0\x80"); fin(&r);
    CHECK_EQ(dec(&r), 0);
    CHECK_EQ(pkos_msg_get_text(&m, 5, dst, sizeof dst), -1);         /* ESC */
    CHECK_STREQ(dst, "keep");
    CHECK_EQ(pkos_msg_get_text(&m, 7, dst, sizeof dst), -1);         /* surrogate */
    CHECK_EQ(pkos_msg_get_text(&m, 6, dst, sizeof dst), 0);
    CHECK_STREQ(dst, "줄1\n\t줄2");
}

static void test_get_u32_contract(void)
{
    uint32_t v = 77;
    pkos_msg_init(&m, 200);
    pkos_msg_put_str(&m, 5, "abc");
    pkos_msg_put_u32(&m, 6, 0xdeadbeef);
    pkos_msg_put_str(&m, 8, "abcde");
    CHECK_EQ(pkos_msg_get_u32(&m, 5, &v), -1);                       /* 3 bytes */
    CHECK_EQ(pkos_msg_get_u32(&m, 8, &v), -1);                       /* 5 bytes */
    CHECK_EQ(pkos_msg_get_u32(&m, 7, &v), -1);                       /* absent */
    CHECK_EQ(v, 77);
    CHECK_EQ(pkos_msg_get_u32(&m, 6, &v), 0);
    CHECK_EQ(v, 0xdeadbeef);
}

static void test_encode_refuses_invalid(void)
{
    uint8_t out[PKOS_MSG_MAX];
    pkos_msg_init(&m, PKOS_MSG_CONNECT);                             /* IFACE missing */
    CHECK_EQ(pkos_msg_encode(&m, out, sizeof out), -1);
    pkos_msg_put_str(&m, PKOS_TAG_IFACE, "bad iface");
    CHECK_EQ(pkos_msg_encode(&m, out, sizeof out), -1);
    pkos_msg_init(&m, 42);                                           /* reserved type */
    CHECK_EQ(pkos_msg_encode(&m, out, sizeof out), -1);
    pkos_msg_init(&m, PKOS_MSG_RESULT);
    pkos_msg_put_str(&m, PKOS_TAG_TEXT, "a\x1b");
    CHECK_EQ(pkos_msg_encode(&m, out, sizeof out), -1);
    pkos_msg_init(&m, PKOS_MSG_CONNECT);
    pkos_msg_put_str(&m, PKOS_TAG_IFACE, "a@1");
    CHECK_EQ(pkos_msg_encode(&m, out, 14), -1);                      /* needs 15 */
    CHECK_EQ(pkos_msg_encode(&m, out, 15), 15);
}

/* Every system message except RESULT has a bounded size: built with the
 * longest legal values it still encodes (docs/protocol.md §4.1). */
static const char NAME63[] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
static const char IFACE63[] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa@99";

static void test_system_messages_bounded(void)
{
    uint8_t out[PKOS_MSG_MAX];
    CHECK_EQ(strlen(NAME63), 63);
    CHECK_EQ(strlen(IFACE63), 63);
    struct { uint16_t type; uint16_t tag[2]; const char *s[2]; uint32_t u; uint16_t utag; size_t max; } c[] = {
        { PKOS_MSG_REGISTER,    { PKOS_TAG_NAME },  { NAME63 },  0, 0, 8 + 67 },
        { PKOS_MSG_UNREGISTER,  { PKOS_TAG_NAME },  { NAME63 },  0, 0, 8 + 67 },
        { PKOS_MSG_CONNECT,     { PKOS_TAG_IFACE }, { IFACE63 }, 0, 0, 8 + 67 },
        { PKOS_MSG_CONNECT_OK,  { PKOS_TAG_IFACE }, { IFACE63 }, 0, 0, 8 + 67 },
        { PKOS_MSG_DENIED,      { PKOS_TAG_IFACE }, { IFACE63 }, 3, PKOS_TAG_REASON, 8 + 67 + 8 },
        { PKOS_MSG_INCOMING,    { PKOS_TAG_IFACE, PKOS_TAG_PEER }, { IFACE63, NAME63 }, 0, 0, 8 + 67 + 67 },
        { PKOS_MSG_RECONCILE,   { 0 }, { 0 }, 0, 0, 8 },
        { PKOS_MSG_STATUS,      { 0 }, { 0 }, 0, 0, 8 },
        { PKOS_MSG_STATUS_ITEM, { PKOS_TAG_NAME },  { NAME63 },  3, PKOS_TAG_STATE, 8 + 67 + 8 },
        { PKOS_MSG_STATUS_END,  { 0 }, { 0 }, 0xffffffffu, PKOS_TAG_COUNT, 8 + 8 },
    };
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        pkos_msg_init(&m, c[i].type);
        for (int k = 0; k < 2; k++)
            if (c[i].tag[k])
                CHECK_EQ(pkos_msg_put_str(&m, c[i].tag[k], c[i].s[k]), 0);
        if (c[i].utag)
            CHECK_EQ(pkos_msg_put_u32(&m, c[i].utag, c[i].u), 0);
        ssize_t n = pkos_msg_encode(&m, out, sizeof out);
        if (n != (ssize_t)c[i].max) {
            fprintf(stderr, "  type %u: encoded %zd, expected %zu\n", c[i].type, n, c[i].max);
            check_failures++;
        }
    }
}

/* put_text_fit cuts at a character boundary so RESULT never overflows. */
static void test_put_text_fit(void)
{
    static char s[3 * PKOS_MSG_MAX];
    char got[PKOS_MSG_MAX];
    uint8_t out[PKOS_MSG_MAX];
    struct pkos_msg before;

    strcpy(s, "error: ");
    for (size_t i = strlen(s); i + 3 < sizeof s; i += 3)
        memcpy(s + i, "\xea\xb0\x80", 3), s[i + 3] = '\0';      /* U+AC00, 3 bytes */
    pkos_msg_init(&m, PKOS_MSG_RESULT);
    CHECK_EQ(pkos_msg_put_text_fit(&m, PKOS_TAG_TEXT, s), 1);
    /* 4084 room: "error: " is 7, then 1359 whole characters = 4077 -> 4084. */
    CHECK_EQ(m.tlv[0].len, 7 + 3 * ((PKOS_MSG_BODY_MAX - 4 - 7) / 3));
    CHECK(pkos_msg_encode(&m, out, sizeof out) > 0);
    CHECK_EQ(pkos_msg_get_text(&m, PKOS_TAG_TEXT, got, sizeof got), 0);
    CHECK(strncmp(got, s, strlen(got)) == 0);

    /* One byte short of the room: the last character is dropped whole. */
    pkos_msg_init(&m, PKOS_MSG_RESULT);
    memset(s, 'a', PKOS_MSG_BODY_MAX - 4 - 2);
    strcpy(s + PKOS_MSG_BODY_MAX - 4 - 2, "\xea\xb0\x80");          /* 4085 bytes */
    CHECK_EQ(pkos_msg_put_text_fit(&m, PKOS_TAG_TEXT, s), 1);
    CHECK_EQ(m.tlv[0].len, PKOS_MSG_BODY_MAX - 4 - 2);

    /* Exactly the room: kept whole. */
    pkos_msg_init(&m, PKOS_MSG_RESULT);
    memset(s, 'b', PKOS_MSG_BODY_MAX - 4);
    s[PKOS_MSG_BODY_MAX - 4] = '\0';
    CHECK_EQ(pkos_msg_put_text_fit(&m, PKOS_TAG_TEXT, s), 0);
    CHECK_EQ(m.tlv[0].len, PKOS_MSG_BODY_MAX - 4);

    /* Fits in the space left after other TLVs. */
    pkos_msg_init(&m, 200);
    CHECK_EQ(pkos_msg_put_str(&m, 6, "xyz"), 0);
    CHECK_EQ(pkos_msg_put_text_fit(&m, 5, s), 1);
    CHECK_EQ(m.body_len, PKOS_MSG_BODY_MAX);

    /* Room for less than one character: an empty value, still truncated. */
    pkos_msg_init(&m, 200);
    memset(s, 'd', PKOS_MSG_BODY_MAX - 4 - 4 - 2);
    s[PKOS_MSG_BODY_MAX - 4 - 4 - 2] = '\0';
    CHECK_EQ(pkos_msg_put_str(&m, 6, s), 0);                        /* 2 bytes of room left */
    CHECK_EQ(pkos_msg_put_text_fit(&m, 5, "\xea\xb0\x80"), 1);
    CHECK_EQ(m.tlv[1].len, 0);
    CHECK(pkos_msg_encode(&m, out, sizeof out) > 0);

    /* Refusals leave the message unchanged. */
    pkos_msg_init(&m, PKOS_MSG_RESULT);
    before = m;
    CHECK_EQ(pkos_msg_put_text_fit(&m, PKOS_TAG_TEXT, "a\x1b[2J"), -1);
    CHECK_EQ(pkos_msg_put_text_fit(&m, PKOS_TAG_TEXT, "\xc3"), -1);
    CHECK_EQ(pkos_msg_put_text_fit(&m, 0, "ok"), -1);
    CHECK(memcmp(&m, &before, sizeof m) == 0);
    CHECK_EQ(pkos_msg_put_text_fit(&m, PKOS_TAG_TEXT, "ok\n"), 0);
    before = m;
    CHECK_EQ(pkos_msg_put_text_fit(&m, PKOS_TAG_TEXT, "again"), -1);   /* duplicate */
    CHECK(memcmp(&m, &before, sizeof m) == 0);
    pkos_msg_init(&m, 200);
    memset(s, 'c', PKOS_MSG_BODY_MAX - 4 - 1);
    s[PKOS_MSG_BODY_MAX - 4 - 1] = '\0';
    CHECK_EQ(pkos_msg_put_str(&m, 6, s), 0);                        /* 1 byte left */
    before = m;
    CHECK_EQ(pkos_msg_put_text_fit(&m, 5, "x"), -1);                /* no room for a TLV header */
    CHECK(memcmp(&m, &before, sizeof m) == 0);
}

/* ---- send / recv ---------------------------------------------------------- */

static int sp[2];

static void pair(void)
{
    if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sp) != 0) abort();
}

static void unpair(void) { close(sp[0]); close(sp[1]); }

/* Sends raw bytes with `nfds` copies of `fd` attached. */
static void send_raw(const void *buf, size_t n, int fd, int nfds)
{
    struct iovec iov = { (void *)buf, n };
    union { char b[CMSG_SPACE(sizeof(int) * 4)]; struct cmsghdr a; } u;
    struct msghdr mh = { .msg_iov = &iov, .msg_iovlen = 1 };
    if (nfds > 0) {
        mh.msg_control = u.b;
        mh.msg_controllen = CMSG_SPACE(sizeof(int) * (size_t)nfds);
        struct cmsghdr *c = CMSG_FIRSTHDR(&mh);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int) * (size_t)nfds);
        for (int i = 0; i < nfds; i++)
            memcpy(CMSG_DATA(c) + sizeof(int) * (size_t)i, &fd, sizeof fd);
    }
    if (sendmsg(sp[0], &mh, 0) != (ssize_t)n) { perror("sendmsg"); abort(); }
}

static void send_connect(void)
{
    pkos_msg_init(&m, PKOS_MSG_CONNECT);
    pkos_msg_put_str(&m, PKOS_TAG_IFACE, "time.now@1");
    CHECK_EQ(pkos_msg_send(sp[0], &m, -1), 0);
}

static void expect_next_is_connect(void)
{
    int fd = 99;
    char s[32] = "";
    CHECK_EQ(pkos_msg_recv(sp[1], &m2, &fd), 0);
    CHECK_EQ(fd, -1);
    CHECK_EQ(m2.type, PKOS_MSG_CONNECT);
    CHECK_EQ(pkos_msg_get_str(&m2, PKOS_TAG_IFACE, s, sizeof s), 0);
    CHECK_STREQ(s, "time.now@1");
}

/* A pipe whose only reader copies are `p[0]` and whatever the test passes on:
 * after the test closes p[0], a write fails with EPIPE iff no copy survives. */
static int all_read_ends_closed(int p[2])
{
    close(p[0]);
    int r = (int)write(p[1], "x", 1);
    int e = errno;
    close(p[1]);
    return r < 0 && e == EPIPE;
}

static void test_fd_passing(void)
{
    int p[2], fd = -1;
    char buf[8] = "";
    pair();
    if (pipe(p) != 0) abort();
    pkos_msg_init(&m, PKOS_MSG_INCOMING);
    pkos_msg_put_str(&m, PKOS_TAG_IFACE, "log.write@1");
    pkos_msg_put_str(&m, PKOS_TAG_PEER, "clockd");
    CHECK_EQ(pkos_msg_send(sp[0], &m, p[0]), 0);
    CHECK_EQ(pkos_msg_recv(sp[1], &m2, &fd), 0);
    CHECK(fd >= 0);
    CHECK((fcntl(fd, F_GETFD) & FD_CLOEXEC) != 0);
    CHECK_EQ(write(p[1], "hi", 2), 2);
    CHECK_EQ(read(fd, buf, sizeof buf), 2);
    CHECK(memcmp(buf, "hi", 2) == 0);
    close(fd);
    close(p[0]);
    close(p[1]);
    unpair();
}

static void test_recv_closes_extra_fds(void)
{
    int p[2], fd = 99;
    uint8_t out[64];
    pair();
    if (pipe(p) != 0) abort();
    pkos_msg_init(&m, PKOS_MSG_INCOMING);
    pkos_msg_put_str(&m, PKOS_TAG_IFACE, "a@1");
    pkos_msg_put_str(&m, PKOS_TAG_PEER, "b");
    ssize_t n = pkos_msg_encode(&m, out, sizeof out);
    send_raw(out, (size_t)n, p[0], 2);
    CHECK_EQ(pkos_msg_recv(sp[1], &m2, &fd), 2);
    CHECK_EQ(fd, -1);
    CHECK(all_read_ends_closed(p));
    send_connect();                                                  /* still usable */
    expect_next_is_connect();
    unpair();
}

static void test_recv_fd_schema(void)
{
    int p[2], fd = 99;
    uint8_t out[64];
    pair();
    /* CONNECT must not carry an fd: it is closed and the message is malformed. */
    if (pipe(p) != 0) abort();
    pkos_msg_init(&m, PKOS_MSG_CONNECT);
    pkos_msg_put_str(&m, PKOS_TAG_IFACE, "a@1");
    ssize_t n = pkos_msg_encode(&m, out, sizeof out);
    send_raw(out, (size_t)n, p[0], 1);
    CHECK_EQ(pkos_msg_recv(sp[1], &m2, &fd), 2);
    CHECK_EQ(fd, -1);
    CHECK(all_read_ends_closed(p));
    /* CONNECT_OK must carry one. */
    pkos_msg_init(&m, PKOS_MSG_CONNECT_OK);
    pkos_msg_put_str(&m, PKOS_TAG_IFACE, "a@1");
    n = pkos_msg_encode(&m, out, sizeof out);
    send_raw(out, (size_t)n, -1, 0);
    CHECK_EQ(pkos_msg_recv(sp[1], &m2, &fd), 2);
    /* Application messages may carry one or none. */
    if (pipe(p) != 0) abort();
    pkos_msg_init(&m, 150);
    CHECK_EQ(pkos_msg_send(sp[0], &m, p[0]), 0);
    CHECK_EQ(pkos_msg_recv(sp[1], &m2, &fd), 0);
    CHECK(fd >= 0);
    close(fd);
    close(p[0]); close(p[1]);
    CHECK_EQ(pkos_msg_send(sp[0], &m, -1), 0);
    CHECK_EQ(pkos_msg_recv(sp[1], &m2, &fd), 0);
    CHECK_EQ(fd, -1);
    unpair();
}

static void test_send_refuses_fd_mismatch(void)
{
    pair();
    pkos_msg_init(&m, PKOS_MSG_CONNECT_OK);
    pkos_msg_put_str(&m, PKOS_TAG_IFACE, "a@1");
    errno = 0;
    CHECK_EQ(pkos_msg_send(sp[0], &m, -1), -1);                      /* fd required */
    CHECK_EQ(errno, EINVAL);
    pkos_msg_init(&m, PKOS_MSG_CONNECT);
    pkos_msg_put_str(&m, PKOS_TAG_IFACE, "a@1");
    errno = 0;
    CHECK_EQ(pkos_msg_send(sp[0], &m, sp[1]), -1);                   /* fd not allowed */
    CHECK_EQ(errno, EINVAL);
    pkos_msg_init(&m, PKOS_MSG_CONNECT);                             /* invalid message */
    errno = 0;
    CHECK_EQ(pkos_msg_send(sp[0], &m, -1), -1);
    CHECK_EQ(errno, EINVAL);
    unpair();
}

static void test_recv_garbage_then_valid(void)
{
    int fd = 99;
    pair();
    send_raw("garbage", 7, -1, 0);
    CHECK_EQ(pkos_msg_recv(sp[1], &m2, &fd), 2);
    CHECK_EQ(fd, -1);
    send_connect();
    expect_next_is_connect();
    unpair();
}

/* The first 4096 bytes form a valid message, so only truncation detection
 * can reject it. */
static void test_recv_oversized_packet(void)
{
    static uint8_t big[PKOS_MSG_MAX + 100];
    static char v[PKOS_MSG_MAX];
    struct raw r;
    int p[2], fd = 99;
    pair();
    if (pipe(p) != 0) abort();
    memset(v, 'a', sizeof v);
    hdr(&r, 1, 100); tlv(&r, 5, v, PKOS_MSG_MAX - 12); fin(&r);
    memset(big, 'a', sizeof big);
    memcpy(big, r.b, r.n);
    send_raw(big, sizeof big, p[0], 1);                              /* truncated on receive */
    CHECK_EQ(pkos_msg_recv(sp[1], &m2, &fd), 2);
    CHECK_EQ(fd, -1);
    CHECK(all_read_ends_closed(p));
    send_connect();
    expect_next_is_connect();
    unpair();
}

/* Application messages allow one fd at most: two are closed, not leaked. */
static void test_recv_two_fds_on_app_message(void)
{
    int p[2], fd = 99;
    uint8_t out[16];
    pair();
    if (pipe(p) != 0) abort();
    pkos_msg_init(&m, 150);
    ssize_t n = pkos_msg_encode(&m, out, sizeof out);
    send_raw(out, (size_t)n, p[0], 2);
    CHECK_EQ(pkos_msg_recv(sp[1], &m2, &fd), 2);
    CHECK_EQ(fd, -1);
    CHECK(all_read_ends_closed(p));
    unpair();
}

/* More fds than the receive buffer holds: control data is truncated; every
 * fd is gone afterwards (received ones closed by us, the rest by the kernel). */
static void test_recv_control_truncated(void)
{
    int p[2], fd = 99;
    uint8_t out[16];
    int many[40];
    pair();
    if (pipe(p) != 0) abort();
    for (int i = 0; i < 40; i++) many[i] = p[0];
    pkos_msg_init(&m, 150);
    ssize_t n = pkos_msg_encode(&m, out, sizeof out);
    struct iovec iov = { out, (size_t)n };
    union { char b[CMSG_SPACE(sizeof many)]; struct cmsghdr a; } u;
    struct msghdr mh = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = u.b, .msg_controllen = sizeof u.b };
    struct cmsghdr *c = CMSG_FIRSTHDR(&mh);
    c->cmsg_level = SOL_SOCKET; c->cmsg_type = SCM_RIGHTS; c->cmsg_len = CMSG_LEN(sizeof many);
    memcpy(CMSG_DATA(c), many, sizeof many);
    if (sendmsg(sp[0], &mh, 0) != n) abort();
    CHECK_EQ(pkos_msg_recv(sp[1], &m2, &fd), 2);
    CHECK_EQ(fd, -1);
    CHECK(all_read_ends_closed(p));
    send_connect();
    expect_next_is_connect();
    unpair();
}

/* With the default SIGPIPE disposition, sending to a closed peer must still
 * return EPIPE instead of killing the process. */
static void test_send_does_not_raise_sigpipe(void)
{
    pid_t pid = fork();
    if (pid == 0) {
        signal(SIGPIPE, SIG_DFL);
        pair();
        close(sp[1]);
        pkos_msg_init(&m, PKOS_MSG_STATUS);
        int r = pkos_msg_send(sp[0], &m, -1);
        _exit(r == -1 && errno == EPIPE ? 0 : 1);
    }
    int status;
    CHECK(waitpid(pid, &status, 0) == pid);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

static void test_recv_eof_and_error(void)
{
    int fd = 99;
    pair();
    close(sp[0]);
    CHECK_EQ(pkos_msg_recv(sp[1], &m2, &fd), 1);
    CHECK_EQ(fd, -1);
    close(sp[1]);
    fd = 99;
    errno = 0;
    CHECK_EQ(pkos_msg_recv(sp[1], &m2, &fd), -1);                    /* closed descriptor */
    CHECK_EQ(errno, EBADF);
    CHECK_EQ(fd, -1);
}

static void test_send_to_closed_peer_is_epipe(void)
{
    pair();
    close(sp[1]);
    pkos_msg_init(&m, PKOS_MSG_STATUS);
    errno = 0;
    CHECK_EQ(pkos_msg_send(sp[0], &m, -1), -1);                      /* no SIGPIPE: test survives */
    CHECK_EQ(errno, EPIPE);
    close(sp[0]);
}

/* A full STATUS response for a 64-component catalog (longest names) goes
 * through a fresh non-blocking socket without EAGAIN and arrives in order. */
static void test_status_stream_64(void)
{
    char name[64];
    pair();
    fcntl(sp[0], F_SETFL, O_NONBLOCK);
    fcntl(sp[1], F_SETFL, O_NONBLOCK);   /* a regression fails instead of hanging */
    for (int i = 0; i < 64; i++) {
        snprintf(name, sizeof name, "c%02d%s", i, NAME63 + 3);
        pkos_msg_init(&m, PKOS_MSG_STATUS_ITEM);
        CHECK_EQ(pkos_msg_put_str(&m, PKOS_TAG_NAME, name), 0);
        CHECK_EQ(pkos_msg_put_u32(&m, PKOS_TAG_STATE, (uint32_t)(i % 3 + 1)), 0);
        CHECK_EQ(pkos_msg_send(sp[0], &m, -1), 0);
    }
    pkos_msg_init(&m, PKOS_MSG_STATUS_END);
    CHECK_EQ(pkos_msg_put_u32(&m, PKOS_TAG_COUNT, 64), 0);
    CHECK_EQ(pkos_msg_send(sp[0], &m, -1), 0);

    int fd = 0;
    char got[64];
    uint32_t v = 0;
    for (int i = 0; i < 64; i++) {
        CHECK_EQ(pkos_msg_recv(sp[1], &m2, &fd), 0);
        CHECK_EQ(m2.type, PKOS_MSG_STATUS_ITEM);
        snprintf(name, sizeof name, "c%02d%s", i, NAME63 + 3);
        CHECK_EQ(pkos_msg_get_str(&m2, PKOS_TAG_NAME, got, sizeof got), 0);
        CHECK_STREQ(got, name);
        CHECK_EQ(pkos_msg_get_u32(&m2, PKOS_TAG_STATE, &v), 0);
        CHECK_EQ(v, (uint32_t)(i % 3 + 1));
    }
    CHECK_EQ(pkos_msg_recv(sp[1], &m2, &fd), 0);
    CHECK_EQ(m2.type, PKOS_MSG_STATUS_END);
    CHECK_EQ(pkos_msg_get_u32(&m2, PKOS_TAG_COUNT, &v), 0);
    CHECK_EQ(v, 64);
    unpair();
}

static void test_recv_rejects_non_rights_control(void)
{
    int fd = 99, on = 1;
    pair();
    /* With SO_PASSCRED the kernel attaches SCM_CREDENTIALS: not part of the protocol. */
    if (setsockopt(sp[1], SOL_SOCKET, SO_PASSCRED, &on, sizeof on) != 0) abort();
    send_connect();
    CHECK_EQ(pkos_msg_recv(sp[1], &m2, &fd), 2);
    CHECK_EQ(fd, -1);
    unpair();
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);   /* the fd-closure checks rely on EPIPE */
    RUN(test_golden_connect);
    RUN(test_golden_denied_u32);
    RUN(test_golden_status_item);
    RUN(test_system_schemas_accepted);
    RUN(test_decode_rejects_framing);
    RUN(test_decode_size_boundary);
    RUN(test_decode_rejects_schema);
    RUN(test_put_limits_leave_message_unchanged);
    RUN(test_get_str_contract);
    RUN(test_get_str_rejects_nul_in_app_message);
    RUN(test_get_text_rules);
    RUN(test_get_u32_contract);
    RUN(test_encode_refuses_invalid);
    RUN(test_system_messages_bounded);
    RUN(test_put_text_fit);
    RUN(test_fd_passing);
    RUN(test_recv_closes_extra_fds);
    RUN(test_recv_fd_schema);
    RUN(test_send_refuses_fd_mismatch);
    RUN(test_recv_garbage_then_valid);
    RUN(test_recv_oversized_packet);
    RUN(test_recv_two_fds_on_app_message);
    RUN(test_recv_control_truncated);
    RUN(test_send_does_not_raise_sigpipe);
    RUN(test_recv_eof_and_error);
    RUN(test_send_to_closed_peer_is_epipe);
    RUN(test_recv_rejects_non_rights_control);
    RUN(test_status_stream_64);
    return CHECK_DONE();
}
