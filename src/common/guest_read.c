/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "common/guest_read.h"

#include <string.h>

/* @nbytes from *@total on through the bounce buffer: 0 at the end of the file or on an
 * error, which is in *@failed */
static int guest_read_through(const guest_read_file_t* file, uint8_t* buf, uint64_t until,
                              uint64_t offset, uint64_t* total, int64_t* failed, void* bounce,
                              uint64_t bounce_size) {
    while (*total < until) {
        const uint64_t left = until - *total;
        const uint64_t chunk = left < bounce_size ? left : bounce_size;
        const int64_t got = file->read(file->ctx, bounce, chunk, offset + *total);
        if (got < 0) {
            *failed = got;
            return 0;
        }
        memcpy(buf + *total, bounce, (size_t)got);
        *total += (uint64_t)got;
        if ((uint64_t)got < chunk) {
            return 0;
        }
    }
    return 1;
}

int64_t guest_read(const guest_read_file_t* file, void* buf, uint64_t nbytes, uint64_t offset,
                   int tracked, void* bounce, uint64_t bounce_size) {
    uint8_t* const dst = (uint8_t*)buf;
    const uint64_t has = offset < file->size ? file->size - offset : 0;
    const uint64_t known = nbytes < has ? nbytes : has;
    uint64_t total = 0;
    uint64_t direct = nbytes;
    int64_t failed = 0;
    int64_t got;

    if (tracked) {
        /* The pages the file is known to fill whole */
        const uint64_t head =
            (GUEST_READ_PAGE - ((uintptr_t)dst & (GUEST_READ_PAGE - 1))) & (GUEST_READ_PAGE - 1);
        direct = 0;
        if (known >= GUEST_READ_DIRECT_MIN) {
            if (!guest_read_through(file, dst, head, offset, &total, &failed, bounce,
                                    bounce_size)) {
                return total ? (int64_t)total : failed;
            }
            direct = (known - head) & ~(uint64_t)(GUEST_READ_PAGE - 1);
        }
    }
    if (direct || !tracked) {
        got = file->read(file->ctx, dst + total, direct, offset + total);
        if (got > 0) {
            total += (uint64_t)got;
            if (tracked) {
                file->written(file->ctx, dst + (total - (uint64_t)got), (uint64_t)got);
            }
        }
        if (total == nbytes || (got >= 0 && offset + total >= file->size)) {
            return (int64_t)total; /* all of it, or to the end of the file */
        }
        if (got != (int64_t)direct) {
            /* Stopped by a protected page: on from there through the buffer */
            if (file->seek && !file->seek(file->ctx, offset + total)) {
                return total ? (int64_t)total : -1;
            }
        }
    }
    guest_read_through(file, dst, nbytes, offset, &total, &failed, bounce, bounce_size);
    return total ? (int64_t)total : failed;
}
