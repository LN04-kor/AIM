/* SPDX-License-Identifier: MIT */
#include "text.h"

int pkos_name_valid(const char *s, size_t n)
{
    if (n == 0 || n >= PKOS_NAME_MAX || s[0] < 'a' || s[0] > 'z')
        return 0;
    for (size_t i = 1; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'))
            return 0;
    }
    return 1;
}

int pkos_iface_valid(const char *s, size_t n)
{
    size_t at = 0;
    if (n == 0 || n >= PKOS_NAME_MAX || s[0] < 'a' || s[0] > 'z')
        return 0;
    for (size_t i = 1; i < n; i++) {
        char c = s[i];
        if (c == '@') { at = i; break; }
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.'))
            return 0;
    }
    if (at == 0 || at + 1 >= n || s[at + 1] < '1' || s[at + 1] > '9')
        return 0;
    for (size_t i = at + 2; i < n; i++)
        if (s[i] < '0' || s[i] > '9')
            return 0;
    return 1;
}

const char *pkos_text_check(const char *s, size_t n, int allow_lf)
{
    const unsigned char *p = (const unsigned char *)s;
    size_t i = 0;

    while (i < n) {
        unsigned c = p[i];
        if (c < 0x80) {
            if (c == '\r')
                return "CR not allowed";
            if ((c < 0x20 && c != '\t' && !(allow_lf && c == '\n')) || c == 0x7f)
                return "control character not allowed";
            i++;
            continue;
        }

        unsigned need, cp, min;
        if (c >= 0xc2 && c <= 0xdf) { need = 1; cp = c & 0x1f; min = 0x80; }
        else if (c >= 0xe0 && c <= 0xef) { need = 2; cp = c & 0x0f; min = 0x800; }
        else if (c >= 0xf0 && c <= 0xf4) { need = 3; cp = c & 0x07; min = 0x10000; }
        else return "invalid UTF-8";
        if (need >= n - i)   /* sequence truncated at the end */
            return "invalid UTF-8";
        for (unsigned k = 1; k <= need; k++) {
            if ((p[i + k] & 0xc0) != 0x80)
                return "invalid UTF-8";
            cp = (cp << 6) | (p[i + k] & 0x3f);
        }
        if (cp < min || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
            return "invalid UTF-8";
        if (cp >= 0x80 && cp <= 0x9f)
            return "control character not allowed";
        i += need + 1;
    }
    return NULL;
}
