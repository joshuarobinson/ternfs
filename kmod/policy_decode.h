// Copyright 2026 XTX Markets Technologies Limited
//
// SPDX-License-Identifier: GPL-2.0-or-later

#ifndef _TERNFS_POLICY_DECODE_H
#define _TERNFS_POLICY_DECODE_H

#include "policy.h"

static inline void ternfs_decode_dir_policies(
    struct ternfs_bincode_get_ctx* ctx, u16 count,
    struct ternfs_policy_body* block_policies,
    struct ternfs_policy_body* span_policies,
    struct ternfs_policy_body* stripe_policy,
    struct ternfs_policy_body* snapshot_policy
) {
    u16 i;
    for (i = 0; i < count && ctx->err == 0; i++) {
        ternfs_directory_info_entry_get_start(ctx, entry_start);
        ternfs_directory_info_entry_get_tag(ctx, entry_start, tag);
        ternfs_directory_info_entry_get_body(ctx, tag, body);
        ternfs_directory_info_entry_get_end(ctx, body, entry_end);
        ternfs_bincode_get_finish_list_el(entry_end);
        // Failed element getters leave their outputs undefined.
        if (ctx->err) { return; }
        if (tag.x == BLOCK_POLICY_TAG) {
            block_policies->len = body.str.len;
            memcpy(block_policies->body, body.str.buf, body.str.len);
        }
        if (tag.x == SPAN_POLICY_TAG) {
            span_policies->len = body.str.len;
            memcpy(span_policies->body, body.str.buf, body.str.len);
        }
        if (tag.x == STRIPE_POLICY_TAG) {
            stripe_policy->len = body.str.len;
            memcpy(stripe_policy->body, body.str.buf, body.str.len);
        }
        if (tag.x == SNAPSHOT_POLICY_TAG) {
            snapshot_policy->len = body.str.len;
            memcpy(snapshot_policy->body, body.str.buf, body.str.len);
        }
    }
}

#endif
