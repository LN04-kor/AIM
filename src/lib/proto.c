/* SPDX-License-Identifier: MIT */
#include "proto.h"
#include "text.h"

#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define FD_ANY (-1)

/* Schema of the system messages (docs/protocol.md §4). Bit t = tag t. */
#define T(tag) (1u << (tag))
static const struct { unsigned required, allowed; int fd; } schema[12] = {
    [PKOS_MSG_REGISTER]   = { T(PKOS_TAG_NAME),                    T(PKOS_TAG_NAME),                    1 },
    [PKOS_MSG_UNREGISTER] = { T(PKOS_TAG_NAME),                    T(PKOS_TAG_NAME),                    0 },
    [PKOS_MSG_CONNECT]    = { T(PKOS_TAG_IFACE),                   T(PKOS_TAG_IFACE),                   0 },
    [PKOS_MSG_CONNECT_OK] = { T(PKOS_TAG_IFACE),                   T(PKOS_TAG_IFACE),                   1 },
    [PKOS_MSG_DENIED]     = { T(PKOS_TAG_REASON),                  T(PKOS_TAG_REASON) | T(PKOS_TAG_IFACE), 0 },
    [PKOS_MSG_INCOMING]   = { T(PKOS_TAG_IFACE) | T(PKOS_TAG_PEER), T(PKOS_TAG_IFACE) | T(PKOS_TAG_PEER), 1 },
    [PKOS_MSG_RECONCILE]  = { 0,                                   0,                                   0 },
    [PKOS_MSG_RESULT]     = { T(PKOS_TAG_TEXT),                    T(PKOS_TAG_TEXT),                    0 },
    [PKOS_MSG_STATUS]     = { 0,                                   0,                                   0 },
    [PKOS_MSG_STATUS_ITEM] = { T(PKOS_TAG_NAME) | T(PKOS_TAG_STATE), T(PKOS_TAG_NAME) | T(PKOS_TAG_STATE), 0 },
    [PKOS_MSG_STATUS_END] = { T(PKOS_TAG_COUNT),                   T(PKOS_TAG_COUNT),                   0 },
};

static int is_system(unsigned type) { return type >= 1 && type <= PKOS_MSG_STATUS_END; }
static int type_allowed(unsigned type) { return is_system(type) || type >= PKOS_MSG_APP_BASE; }
static int fd_rule(unsigned type) { return is_system(type) ? schema[type].fd : FD_ANY; }

static unsigned rd16(const uint8_t *p) { return (unsigned)p[0] | (unsigned)p[1] << 8; }
static unsigned long rd32(const uint8_t *p) { return rd16(p) | (unsigned long)rd16(p + 2) << 16; }
static void wr16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, unsigned long v) { wr16(p, v & 0xffff); wr16(p + 2, (v >> 16) & 0xffff); }

static const struct pkos_tlv *find(const struct pkos_msg *m, uint16_t tag)
{
    for (int i = 0; i < m->n_tlv; i++)
        if (m->tlv[i].tag == tag)
            return &m->tlv[i];
    return NULL;
}

static int value_valid(uint16_t tag, const uint8_t *v, size_t n)
{
    switch (tag) {
    case PKOS_TAG_NAME:
    case PKOS_TAG_PEER:
        return pkos_name_valid((const char *)v, n);
    case PKOS_TAG_IFACE:
        return pkos_iface_valid((const char *)v, n);
    case PKOS_TAG_REASON:
        if (n != 4)
            return 0;
        unsigned long r = rd32(v);
        return r >= PKOS_DENY_NOT_DECLARED && r <= PKOS_DENY_MALFORMED;
    case PKOS_TAG_TEXT:
        return pkos_text_check((const char *)v, n, 1) == NULL;   /* also rejects NUL */
    case PKOS_TAG_STATE:
        if (n != 4)
            return 0;
        unsigned long st = rd32(v);
        return st >= PKOS_STATE_RUNNING && st <= PKOS_STATE_FAILED;
    case PKOS_TAG_COUNT:
        return n == 4;
    }
    return 0;
}

/* Parses and fully validates one wire message (everything but the fd rule). */
static int parse(const uint8_t *in, size_t len, struct pkos_msg *m)
{
    if (len < PKOS_MSG_HDR || len > PKOS_MSG_MAX)
        return -1;
    unsigned version = rd16(in), type = rd16(in + 2);
    unsigned long body_len = rd32(in + 4);
    if (version != PKOS_PROTO_VERSION || !type_allowed(type) || body_len != len - PKOS_MSG_HDR)
        return -1;

    m->type = (uint16_t)type;
    m->n_tlv = 0;
    m->body_len = body_len;
    memcpy(m->body, in + PKOS_MSG_HDR, body_len);

    unsigned present = 0;
    size_t pos = 0;
    while (pos < body_len) {
        if (body_len - pos < 4 || m->n_tlv == PKOS_TLV_MAX)
            return -1;
        unsigned tag = rd16(m->body + pos), n = rd16(m->body + pos + 2);
        if (tag == 0 || n > body_len - pos - 4 || find(m, (uint16_t)tag))
            return -1;
        m->tlv[m->n_tlv++] = (struct pkos_tlv){ (uint16_t)tag, (uint16_t)n, (uint16_t)(pos + 4) };
        if (is_system(type)) {
            if (tag >= 32 || !(schema[type].allowed & T(tag)) ||
                !value_valid((uint16_t)tag, m->body + pos + 4, n))
                return -1;
            present |= T(tag);
        }
        pos += 4 + n;
    }
    if (is_system(type) && (present & schema[type].required) != schema[type].required)
        return -1;
    return 0;
}

void pkos_msg_init(struct pkos_msg *m, uint16_t type)
{
    m->type = type;
    m->n_tlv = 0;
    m->body_len = 0;
}

static int put(struct pkos_msg *m, uint16_t tag, const void *v, size_t n)
{
    if (tag == 0 || m->n_tlv >= PKOS_TLV_MAX || find(m, tag) || n > 0xffff ||
        m->body_len > PKOS_MSG_BODY_MAX || PKOS_MSG_BODY_MAX - m->body_len < 4 + n)
        return -1;
    uint8_t *p = m->body + m->body_len;
    wr16(p, tag);
    wr16(p + 2, (unsigned)n);
    memcpy(p + 4, v, n);
    m->tlv[m->n_tlv++] = (struct pkos_tlv){ tag, (uint16_t)n, (uint16_t)(m->body_len + 4) };
    m->body_len += 4 + n;
    return 0;
}

int pkos_msg_put_str(struct pkos_msg *m, uint16_t tag, const char *s)
{
    return put(m, tag, s, strlen(s));
}

int pkos_msg_put_u32(struct pkos_msg *m, uint16_t tag, uint32_t v)
{
    uint8_t b[4];
    wr32(b, v);
    return put(m, tag, b, 4);
}

int pkos_msg_put_text_fit(struct pkos_msg *m, uint16_t tag, const char *s)
{
    size_t n = strlen(s);
    if (pkos_text_check(s, n, 1) != NULL || m->body_len > PKOS_MSG_BODY_MAX - 4)
        return -1;
    size_t room = PKOS_MSG_BODY_MAX - 4 - m->body_len;
    if (n <= room)
        return put(m, tag, s, n);
    /* s is valid UTF-8, so a byte that is not a continuation byte (10xxxxxx)
     * starts a character: cutting just before it keeps every character whole. */
    size_t cut = room;
    while (cut > 0 && ((unsigned char)s[cut] & 0xc0) == 0x80)
        cut--;
    return put(m, tag, s, cut) == 0 ? 1 : -1;
}

int pkos_msg_get_str(const struct pkos_msg *m, uint16_t tag, char *dst, size_t dstlen)
{
    const struct pkos_tlv *t = find(m, tag);
    if (!t || !dst || (size_t)t->len >= dstlen || memchr(m->body + t->off, '\0', t->len))
        return -1;
    memcpy(dst, m->body + t->off, t->len);
    dst[t->len] = '\0';
    return 0;
}

int pkos_msg_get_text(const struct pkos_msg *m, uint16_t tag, char *dst, size_t dstlen)
{
    const struct pkos_tlv *t = find(m, tag);
    if (!t || pkos_text_check((const char *)m->body + t->off, t->len, 1) != NULL)
        return -1;
    return pkos_msg_get_str(m, tag, dst, dstlen);
}

int pkos_msg_get_u32(const struct pkos_msg *m, uint16_t tag, uint32_t *out)
{
    const struct pkos_tlv *t = find(m, tag);
    if (!t || t->len != 4)
        return -1;
    *out = (uint32_t)rd32(m->body + t->off);
    return 0;
}

ssize_t pkos_msg_encode(const struct pkos_msg *m, uint8_t *out, size_t outlen)
{
    struct pkos_msg check;
    if (m->body_len > PKOS_MSG_BODY_MAX || outlen < PKOS_MSG_HDR + m->body_len)
        return -1;
    size_t n = PKOS_MSG_HDR + m->body_len;
    wr16(out, PKOS_PROTO_VERSION);
    wr16(out + 2, m->type);
    wr32(out + 4, m->body_len);
    memcpy(out + PKOS_MSG_HDR, m->body, m->body_len);
    /* The receiver's rules, applied to the exact bytes that would be sent. */
    if (parse(out, n, &check) != 0)
        return -1;
    return (ssize_t)n;
}

int pkos_msg_decode(const uint8_t *in, size_t len, struct pkos_msg *out)
{
    struct pkos_msg tmp;
    if (parse(in, len, &tmp) != 0)
        return -1;
    *out = tmp;
    return 0;
}

int pkos_msg_send(int sock, const struct pkos_msg *m, int fd)
{
    uint8_t buf[PKOS_MSG_MAX];
    ssize_t n = pkos_msg_encode(m, buf, sizeof buf);
    int rule = fd_rule(m->type);
    if (n < 0 || (rule == 1 && fd < 0) || (rule == 0 && fd >= 0)) {
        errno = EINVAL;
        return -1;
    }
    struct iovec iov = { buf, (size_t)n };
    union { char b[CMSG_SPACE(sizeof(int))]; struct cmsghdr align; } ctl;
    struct msghdr mh = { .msg_iov = &iov, .msg_iovlen = 1 };
    if (fd >= 0) {
        memset(&ctl, 0, sizeof ctl);
        mh.msg_control = ctl.b;
        mh.msg_controllen = sizeof ctl.b;
        struct cmsghdr *c = CMSG_FIRSTHDR(&mh);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(c), &fd, sizeof fd);
    }
    ssize_t w;
    while ((w = sendmsg(sock, &mh, MSG_NOSIGNAL)) < 0 && errno == EINTR)
        ;
    if (w < 0)
        return -1;
    if (w != n) {   /* cannot happen on SOCK_SEQPACKET; refuse to report success */
        errno = EIO;
        return -1;
    }
    return 0;
}

#define RECV_FDS 16   /* room to receive (and close) more fds than allowed */

int pkos_msg_recv(int sock, struct pkos_msg *out, int *fd_out)
{
    uint8_t buf[PKOS_MSG_MAX];
    union { char b[CMSG_SPACE(sizeof(int) * RECV_FDS) + CMSG_SPACE(64)]; struct cmsghdr align; } ctl;
    struct iovec iov = { buf, sizeof buf };
    struct msghdr mh = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = ctl.b,
                         .msg_controllen = sizeof ctl.b };
    int fds[RECV_FDS], nfd = 0, bad = 0;
    ssize_t n;

    *fd_out = -1;
    while ((n = recvmsg(sock, &mh, MSG_CMSG_CLOEXEC)) < 0 && errno == EINTR)
        ;
    if (n < 0)
        return -1;

    for (struct cmsghdr *c = CMSG_FIRSTHDR(&mh); c; c = CMSG_NXTHDR(&mh, c)) {
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
            size_t k = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
            for (size_t i = 0; i < k; i++) {
                int f;
                memcpy(&f, CMSG_DATA(c) + i * sizeof(int), sizeof f);
                if (nfd < RECV_FDS)
                    fds[nfd++] = f;
                else
                    close(f);
                if (nfd > 1 || i > 0)
                    bad = 1;
            }
        } else {
            bad = 1;   /* credentials or anything else is not part of the protocol */
        }
    }
    if (mh.msg_flags & (MSG_TRUNC | MSG_CTRUNC))
        bad = 1;

    struct pkos_msg tmp;
    int result;
    if (n == 0 && !bad && nfd == 0) {
        result = 1;
    } else if (bad || n == 0 || parse(buf, (size_t)n, &tmp) != 0) {
        result = 2;
    } else {
        int rule = fd_rule(tmp.type);
        result = (rule == 1 && nfd != 1) || (rule == 0 && nfd != 0) ? 2 : 0;
    }
    if (result != 0) {
        for (int i = 0; i < nfd; i++)
            close(fds[i]);
        return result;
    }
    *out = tmp;
    *fd_out = nfd ? fds[0] : -1;
    return 0;
}
