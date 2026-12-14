/* SPDX-License-Identifier: MIT */
#ifndef PKOS_PROTO_H
#define PKOS_PROTO_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* Message codec for docs/protocol.md (the normative spec; this header follows it).
 *
 * Wire: one message = one SOCK_SEQPACKET packet = 8-byte little-endian header
 * (u16 version, u16 type, u32 body_len) + body of TLVs (u16 tag, u16 len, value).
 * At most PKOS_MSG_MAX bytes and PKOS_TLV_MAX TLVs, no duplicate tags, tag != 0.
 * System messages (types 1..11) also have a fixed schema: required and allowed
 * tags, value formats and whether exactly one fd is attached. Types 12..99 are
 * reserved; application messages (>= 100) are checked structurally only.
 *
 * Every system message except RESULT has a size bound far below PKOS_MSG_MAX
 * (protocol.md §4.1). Lists are sent as one message per item, never as one
 * growing message; RESULT text is cut to fit with pkos_msg_put_text_fit.
 *
 * encode and send refuse messages that decode would reject, so a conforming
 * sender never produces a malformed message. */

#define PKOS_PROTO_VERSION 1
#define PKOS_MSG_MAX 4096
#define PKOS_MSG_HDR 8
#define PKOS_MSG_BODY_MAX (PKOS_MSG_MAX - PKOS_MSG_HDR)
#define PKOS_TLV_MAX 16

enum pkos_msg_type {
    PKOS_MSG_REGISTER = 1, PKOS_MSG_UNREGISTER = 2, PKOS_MSG_CONNECT = 3, PKOS_MSG_CONNECT_OK = 4,
    PKOS_MSG_DENIED = 5, PKOS_MSG_INCOMING = 6, PKOS_MSG_RECONCILE = 7, PKOS_MSG_RESULT = 8,
    PKOS_MSG_STATUS = 9, PKOS_MSG_STATUS_ITEM = 10, PKOS_MSG_STATUS_END = 11,
    PKOS_MSG_APP_BASE = 100   /* application messages between components: 100..65535 */
};
enum pkos_tag { PKOS_TAG_NAME = 1, PKOS_TAG_IFACE = 2, PKOS_TAG_REASON = 3, PKOS_TAG_PEER = 4, PKOS_TAG_TEXT = 5,
                PKOS_TAG_STATE = 6, PKOS_TAG_COUNT = 7 };
enum pkos_state { PKOS_STATE_RUNNING = 1, PKOS_STATE_STOPPED = 2, PKOS_STATE_FAILED = 3 };
enum pkos_deny { PKOS_DENY_NOT_DECLARED = 1, PKOS_DENY_NO_PROVIDER = 2, PKOS_DENY_MALFORMED = 3 };

struct pkos_tlv { uint16_t tag; uint16_t len; uint16_t off; };   /* off: value offset in body */
struct pkos_msg {
    uint16_t type;
    int n_tlv;
    struct pkos_tlv tlv[PKOS_TLV_MAX];
    size_t body_len;
    uint8_t body[PKOS_MSG_BODY_MAX];
};

void pkos_msg_init(struct pkos_msg *, uint16_t type);

/* Append a TLV. -1 (message unchanged) if tag is 0 or already present, there
 * are already PKOS_TLV_MAX TLVs, or the value does not fit. */
int pkos_msg_put_str(struct pkos_msg *, uint16_t tag, const char *s);
int pkos_msg_put_u32(struct pkos_msg *, uint16_t tag, uint32_t v);
/* Appends text (TEXT rules, LF allowed), cut at a UTF-8 character boundary to
 * the space left in the body. 0: stored whole. 1: stored truncated.
 * -1 (message unchanged): s is not valid text, tag is 0 or present, there are
 * already PKOS_TLV_MAX TLVs, or not even an empty value fits. */
int pkos_msg_put_text_fit(struct pkos_msg *, uint16_t tag, const char *s);

/* -1 (dst untouched) if the tag is absent, the value contains NUL, or the value
 * plus a terminating NUL does not fit in dstlen. */
int pkos_msg_get_str(const struct pkos_msg *, uint16_t tag, char *dst, size_t dstlen);
/* get_str + text rules: valid UTF-8, no control characters except LF and TAB. */
int pkos_msg_get_text(const struct pkos_msg *, uint16_t tag, char *dst, size_t dstlen);
/* -1 (out untouched) if absent or the value is not exactly 4 bytes. */
int pkos_msg_get_u32(const struct pkos_msg *, uint16_t tag, uint32_t *out);

/* Bytes written, or -1 if the message is invalid (see decode; the fd rule is
 * not checked here) or outlen is too small. */
ssize_t pkos_msg_encode(const struct pkos_msg *, uint8_t *out, size_t outlen);
/* 0, or -1 if the bytes are not a valid message; *out untouched on error.
 * The fd rule is checked by pkos_msg_recv, which knows what was attached. */
int pkos_msg_decode(const uint8_t *in, size_t len, struct pkos_msg *out);

/* fd < 0: nothing attached. 0, or -1 with errno: EINVAL if the message is
 * invalid or the fd does not match the schema, otherwise sendmsg's errno
 * (EPIPE without SIGPIPE; EAGAIN on a full non-blocking socket). */
int pkos_msg_send(int sock, const struct pkos_msg *, int fd);

/* 0: message in *out, attached fd (or -1) in *fd_out, received close-on-exec.
 * 1: EOF (a zero-length packet reads the same; senders never send one).
 * 2: malformed message (bad bytes, oversized, fd count or schema mismatch,
 *    unexpected control data). Every received fd is closed, *fd_out = -1, and
 *    the socket is still usable for the next message.
 * -1: socket error (errno), *fd_out = -1. */
int pkos_msg_recv(int sock, struct pkos_msg *, int *fd_out);

#endif
