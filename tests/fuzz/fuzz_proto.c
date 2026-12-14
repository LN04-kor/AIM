/* SPDX-License-Identifier: MIT */
/* libFuzzer target for the message decoder. Oracles:
 * 1. An independent reading of docs/protocol.md (written separately from
 *    src/lib/proto.c, in a different style: UTF-8 by the byte-range table of
 *    RFC 3629 §4) must agree with pkos_msg_decode on accept/reject.
 * 2. Accepted input is canonical: encoding the decoded message, and rebuilding
 *    it TLV by TLV with the put functions, both give back the exact bytes.
 * 3. Accessors agree with the raw TLV bytes for every tag.
 * 4. pkos_msg_put_text_fit stores the longest whole-character prefix of every
 *    valid text value that fits after a filler TLV whose size the input picks. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "../../src/lib/proto.h"

static unsigned u16(const uint8_t *p) { return p[0] | p[1] << 8; }

static int spec_name(const uint8_t *s, size_t n)
{
    if (n < 1 || n > 63 || !(s[0] >= 'a' && s[0] <= 'z'))
        return 0;
    for (size_t i = 0; i < n; i++)
        if (!strchr("abcdefghijklmnopqrstuvwxyz0123456789-", s[i]) || s[i] == 0)
            return 0;
    return 1;
}

static int spec_iface(const uint8_t *s, size_t n)
{
    const uint8_t *at = memchr(s, '@', n);
    if (n < 3 || n > 63 || !at || !(s[0] >= 'a' && s[0] <= 'z'))
        return 0;
    size_t a = (size_t)(at - s);
    for (size_t i = 0; i < a; i++)
        if (!strchr("abcdefghijklmnopqrstuvwxyz0123456789.", s[i]) || s[i] == 0)
            return 0;
    if (a + 1 >= n || s[a + 1] == '0')
        return 0;
    for (size_t i = a + 1; i < n; i++)
        if (s[i] < '0' || s[i] > '9')
            return 0;
    return 1;
}

static int in(unsigned b, unsigned lo, unsigned hi) { return b >= lo && b <= hi; }

static int spec_text(const uint8_t *s, size_t n)
{
    size_t i = 0;
    while (i < n) {
        unsigned b = s[i];
        size_t k;
        if (b < 0x80) {
            if ((b < 0x20 && b != '\t' && b != '\n') || b == 0x7f)
                return 0;
            i++;
            continue;
        }
        if (in(b, 0xc2, 0xdf)) k = 2;
        else if (in(b, 0xe0, 0xef)) k = 3;
        else if (in(b, 0xf0, 0xf4)) k = 4;
        else return 0;
        if (n - i < k)
            return 0;
        unsigned b1 = s[i + 1];
        unsigned lo = 0x80, hi = 0xbf;
        if (b == 0xe0) lo = 0xa0;
        if (b == 0xed) hi = 0x9f;
        if (b == 0xf0) lo = 0x90;
        if (b == 0xf4) hi = 0x8f;
        if (b == 0xc2) hi = 0xbf, lo = 0xa0;   /* C2 80..9F are the C1 controls */
        if (!in(b1, lo, hi))
            return 0;
        for (size_t j = 2; j < k; j++)
            if (!in(s[i + j], 0x80, 0xbf))
                return 0;
        i += k;
    }
    return 1;
}

/* Allowed tags per system type (index = type), required tags, as written in
 * docs/protocol.md §4. */
static const char *const allowed[12] = { 0, "1", "1", "2", "2", "23", "24", "", "5", "", "16", "7" };
static const char *const required[12] = { 0, "1", "1", "2", "2", "3", "24", "", "5", "", "16", "7" };

static int spec_ok(const uint8_t *d, size_t n)
{
    if (n < 8 || n > 4096 || u16(d) != 1)
        return 0;
    unsigned type = u16(d + 2);
    if (type == 0 || (type >= 12 && type <= 99))
        return 0;
    if ((d[4] | d[5] << 8 | (unsigned long)d[6] << 16 | (unsigned long)d[7] << 24) != n - 8)
        return 0;
    unsigned seen[65536 / 32 + 1];
    memset(seen, 0, sizeof seen);
    char present[8] = "";
    int count = 0;
    size_t p = 8;
    while (p < n) {
        if (n - p < 4 || ++count > 16)
            return 0;
        unsigned tag = u16(d + p), len = u16(d + p + 2);
        if (tag == 0 || len > n - p - 4 || (seen[tag / 32] >> (tag % 32) & 1u))
            return 0;
        seen[tag / 32] |= 1u << (tag % 32);
        const uint8_t *v = d + p + 4;
        if (type < 12) {
            char t = (char)('0' + tag);
            if (tag > 9 || !strchr(allowed[type], t))
                return 0;
            int ok = tag == 1 || tag == 4 ? spec_name(v, len)
                   : tag == 2 ? spec_iface(v, len)
                   : tag == 3 || tag == 6 ? len == 4 && v[1] == 0 && v[2] == 0 && v[3] == 0 && v[0] >= 1 && v[0] <= 3
                   : tag == 7 ? len == 4
                   : spec_text(v, len);
            if (!ok)
                return 0;
            strncat(present, &t, 1);
        }
        p += 4 + len;
    }
    if (type < 12)
        for (const char *r = required[type]; *r; r++)
            if (!strchr(present, *r))
                return 0;
    return 1;
}

/* Length of the UTF-8 character whose lead byte is b (s is valid text). */
static size_t char_len(uint8_t b) { return b < 0x80 ? 1 : b < 0xe0 ? 2 : b < 0xf0 ? 3 : 4; }

static void check_fit(const char *s, size_t n, unsigned seed)
{
    static struct pkos_msg f;
    static char filler[PKOS_MSG_BODY_MAX];
    size_t flen = seed % (PKOS_MSG_BODY_MAX - 4);
    memset(filler, 'f', flen);
    filler[flen] = '\0';
    pkos_msg_init(&f, 200);
    if (pkos_msg_put_str(&f, 9, filler) != 0)
        abort();
    size_t room = PKOS_MSG_BODY_MAX - (4 + flen) - 4;   /* fits: flen <= 4083 - 4 */
    int r = pkos_msg_put_text_fit(&f, 5, s);
    if (room > PKOS_MSG_BODY_MAX) {                      /* no room for a TLV header */
        if (r != -1 || f.n_tlv != 1)
            abort();
        return;
    }
    if (r != (n <= room ? 0 : 1) || f.n_tlv != 2)
        abort();
    size_t got = f.tlv[1].len;
    if (got > room || memcmp(f.body + f.tlv[1].off, s, got) != 0)
        abort();
    if (r == 0 ? got != n : got + char_len((uint8_t)s[got]) <= room)
        abort();                                         /* not the longest prefix */
    if (!spec_text(f.body + f.tlv[1].off, got))
        abort();
    uint8_t out[PKOS_MSG_MAX];
    if (pkos_msg_encode(&f, out, sizeof out) < 0)
        abort();
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static struct pkos_msg m, rebuilt;
    static uint8_t out[PKOS_MSG_MAX];
    int r = pkos_msg_decode(data, size, &m);
    if ((r == 0) != spec_ok(data, size))
        abort();
    if (r != 0)
        return 0;

    if (pkos_msg_encode(&m, out, sizeof out) != (ssize_t)size || memcmp(out, data, size) != 0)
        abort();

    pkos_msg_init(&rebuilt, m.type);
    for (int i = 0; i < m.n_tlv; i++) {
        char s[PKOS_MSG_MAX];
        memcpy(s, m.body + m.tlv[i].off, m.tlv[i].len);
        s[m.tlv[i].len] = '\0';
        int has_nul = memchr(m.body + m.tlv[i].off, 0, m.tlv[i].len) != NULL;
        char got[PKOS_MSG_MAX];
        if ((pkos_msg_get_str(&m, m.tlv[i].tag, got, sizeof got) == 0) == has_nul)
            abort();
        if (!has_nul && strcmp(got, s) != 0)
            abort();
        int text_ok = !has_nul && spec_text(m.body + m.tlv[i].off, m.tlv[i].len);
        if ((pkos_msg_get_text(&m, m.tlv[i].tag, got, sizeof got) == 0) != text_ok)
            abort();
        uint32_t v;
        if ((pkos_msg_get_u32(&m, m.tlv[i].tag, &v) == 0) != (m.tlv[i].len == 4))
            abort();
        if (has_nul)
            return 0;   /* the string builder cannot express embedded NUL */
        if (text_ok)
            /* The filler size comes from the last two bytes: the header is
             * nearly constant, the tail varies with the values. */
            check_fit(s, m.tlv[i].len, u16(data + size - 2));
        if (pkos_msg_put_str(&rebuilt, m.tlv[i].tag, s) != 0)
            abort();
    }
    if (pkos_msg_encode(&rebuilt, out, sizeof out) != (ssize_t)size || memcmp(out, data, size) != 0)
        abort();
    return 0;
}
