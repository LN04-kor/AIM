/* SPDX-License-Identifier: MIT */
#ifndef PKOS_TEST_CHECK_H
#define PKOS_TEST_CHECK_H

#include <stdio.h>
#include <string.h>

static int check_failures;

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
        check_failures++; \
    } \
} while (0)

#define CHECK_EQ(a, b) do { \
    long long check_a_ = (long long)(a), check_b_ = (long long)(b); \
    if (check_a_ != check_b_) { \
        fprintf(stderr, "%s:%d: CHECK_EQ failed: %s == %s (%lld != %lld)\n", \
                __FILE__, __LINE__, #a, #b, check_a_, check_b_); \
        check_failures++; \
    } \
} while (0)

#define CHECK_STREQ(a, b) do { \
    const char *check_a_ = (a), *check_b_ = (b); \
    if (strcmp(check_a_, check_b_) != 0) { \
        fprintf(stderr, "%s:%d: CHECK_STREQ failed: %s == %s (\"%s\" != \"%s\")\n", \
                __FILE__, __LINE__, #a, #b, check_a_, check_b_); \
        check_failures++; \
    } \
} while (0)

#define RUN(test) do { \
    int check_before_ = check_failures; \
    test(); \
    fprintf(stderr, "%s %s\n", check_failures == check_before_ ? "PASS" : "FAIL", #test); \
} while (0)

#define CHECK_DONE() (check_failures ? 1 : 0)

#endif
