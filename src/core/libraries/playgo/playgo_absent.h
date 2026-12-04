/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_CORE_LIBRARIES_PLAYGO_ABSENT_H
#define SHADPS4_CORE_LIBRARIES_PLAYGO_ABSENT_H

/* A title whose chunk file (sce_sys/playgo-chunk.dat) is not there.
 *
 * The file says how many chunks a title is installed in. A copy of a title
 * may come without it while still being all there. A game split into chunks
 * asks where each one is before it uses what the chunk holds: Unreal Engine 4
 * on this console leaves out every pakchunkN file whose chunk is not reported
 * as on the disk, and takes a failure to open the library the same way. With
 * no file every question failed, so such a game ran on its first pak file
 * alone and waited for ever for a map that is in the second.
 *
 * With no file the title is taken as wholly installed: any chunk asked about
 * is on the disk. With a file, a chunk is there when the file counts it. */

#include <stdint.h>

#include <retro_inline.h>

/* Whether the chunk is on the disk: nonzero when it is */
static INLINE int playgo_chunk_present(uint64_t file_size, uint32_t chunk_count,
                                       uint32_t chunk_id) {
    if (file_size == 0) {
        return 1;
    }
    return chunk_id < chunk_count;
}

#endif
