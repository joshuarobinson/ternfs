// Copyright 2026 XTX Markets Technologies Limited
//
// SPDX-License-Identifier: GPL-2.0-or-later

#ifndef _TERNFS_SPAN_VALIDATION_H
#define _TERNFS_SPAN_VALIDATION_H

#ifdef __KERNEL__
#include <linux/types.h>
#else
#include <stdbool.h>
#include <stdint.h>
#endif

// The stripe width is stored in u32 and used as a divisor by readers.
static inline bool ternfs_valid_stripe_size(uint32_t cell_size, uint8_t data_blocks) {
    return cell_size != 0 && data_blocks != 0 &&
        (uint64_t)cell_size * data_blocks <= 0xffffffffULL;
}

#endif
