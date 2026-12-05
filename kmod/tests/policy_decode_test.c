// Copyright 2026 XTX Markets Technologies Limited
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include <linux/module.h>
#include <linux/string.h>

#include "../policy_decode.h"

MODULE_LICENSE("GPL");

#define CHECK(condition, description) do { \
    if (!(condition)) { \
        pr_err("ternfs-policy-decode-test: FAIL: %s\n", description); \
        return -EINVAL; \
    } \
} while (0)

enum { POLICY_COUNT = 4 };

static u8 policy_tag(unsigned policy) {
    switch (policy) {
    case 0: return BLOCK_POLICY_TAG;
    case 1: return SPAN_POLICY_TAG;
    case 2: return STRIPE_POLICY_TAG;
    case 3: return SNAPSHOT_POLICY_TAG;
    default: BUG();
    }
}

static void reset_policies(struct ternfs_policy_body* policies) {
    unsigned i;
    memset(policies, 0x5a, sizeof(*policies) * POLICY_COUNT);
    for (i = 0; i < POLICY_COUNT; i++) { policies[i].len = 0; }
}

static int check_truncated(unsigned policy, size_t length) {
    char input[] = { policy_tag(policy), 3, 'a', 'b', 'c' };
    struct ternfs_policy_body policies[POLICY_COUNT];
    struct ternfs_bincode_get_ctx ctx = {
        .buf = input, .end = input + length, .err = 0,
    };

    unsigned i;

    reset_policies(policies);
    ternfs_decode_dir_policies(
        &ctx, 1, &policies[0], &policies[1], &policies[2], &policies[3]);
    CHECK(ctx.err == TERNFS_ERR_MALFORMED_RESPONSE, "truncated entry accepted");
    for (i = 0; i < POLICY_COUNT; i++) {
        CHECK(policies[i].len == 0 &&
            !memchr_inv(policies[i].body, 0x5a, sizeof(policies[i].body)),
            "truncated entry changed policy output");
    }
    return 0;
}

static int check_valid(void) {
    char input[] = {
        BLOCK_POLICY_TAG, 1, 'a',
        SPAN_POLICY_TAG, 2, 'b', 'c',
        STRIPE_POLICY_TAG, 0,
        SNAPSHOT_POLICY_TAG, 1, 'd',
        0x7f, 1, 'x',
    };
    struct ternfs_policy_body policies[POLICY_COUNT];
    struct ternfs_bincode_get_ctx ctx = {
        .buf = input, .end = input + sizeof(input), .err = 0,
    };

    reset_policies(policies);
    ternfs_decode_dir_policies(
        &ctx, 5, &policies[0], &policies[1], &policies[2], &policies[3]);
    CHECK(ctx.err == 0 && ctx.buf == ctx.end, "valid entries not consumed");
    CHECK(policies[0].len == 1 && policies[0].body[0] == 'a', "block policy");
    CHECK(policies[1].len == 2 && memcmp(policies[1].body, "bc", 2) == 0, "span policy");
    CHECK(policies[2].len == 0 && policies[2].body[0] == 0x5a, "empty stripe policy");
    CHECK(policies[3].len == 1 && policies[3].body[0] == 'd', "snapshot policy");
    return 0;
}

static int check_stops_at_error(void) {
    char input[] = { BLOCK_POLICY_TAG, 1, 'a', SNAPSHOT_POLICY_TAG, 8, 'b' };
    struct ternfs_policy_body policies[POLICY_COUNT];
    struct ternfs_bincode_get_ctx ctx = {
        .buf = input, .end = input + sizeof(input), .err = 0,
    };

    reset_policies(policies);
    // The failed second entry must not be copied or let the third iteration
    // consume undefined outputs from getters which now do nothing.
    ternfs_decode_dir_policies(
        &ctx, 3, &policies[0], &policies[1], &policies[2], &policies[3]);
    CHECK(ctx.err == TERNFS_ERR_MALFORMED_RESPONSE, "missing entries accepted");
    CHECK(policies[0].len == 1 && policies[0].body[0] == 'a', "lost valid prefix");
    CHECK(policies[3].len == 0 && policies[3].body[0] == 0x5a,
        "failed entry changed snapshot policy");
    CHECK(ctx.buf == input + 5, "continued reading after malformed body");
    return 0;
}

static int __init policy_decode_test_init(void) {
    unsigned policy;
    size_t length;
    int err;

    for (policy = 0; policy < POLICY_COUNT; policy++) {
        // Missing tag, missing body length, and every truncated body prefix.
        for (length = 0; length < 5; length++) {
            err = check_truncated(policy, length);
            if (err) { return err; }
        }
    }
    err = check_valid();
    if (err) { return err; }
    err = check_stops_at_error();
    if (err) { return err; }
    pr_info("ternfs-policy-decode-test: PASS\n");
    return 0;
}

static void __exit policy_decode_test_exit(void) {}

module_init(policy_decode_test_init);
module_exit(policy_decode_test_exit);
