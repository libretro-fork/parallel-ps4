/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_COMMON_PATCH_CATALOG_H
#define SHADPS4_COMMON_PATCH_CATALOG_H

/* The patches for one game from the patch repositories the core carries
 * (src/resources/patches): what the Patch Manager core options list, and
 * what the emulator applies of them.
 *
 * A repository is a set of patch files, each a <Patch> listing the serials
 * it is for (<TitleID><ID>) and its patches (<Metadata Name=... AppVer=...
 * AppElf=...>). A patch is one entry per name: the same name for several
 * versions of the game is one patch. Two repositories can have a patch of
 * the same name; it is one entry too, and for a version both have, the
 * first repository's is the one applied.
 *
 * Patches of the same Group (an attribute of the core's own files) are one
 * choice among several: the core lists them as one option, a patch being one
 * of its values, or one value per rate when it has Rates (a list such as
 * "60,90,120,display"; common/patch_rate.h), its Choice the value's label with
 * %u for the rate. At most one patch of a group is on.
 *
 * The core and the emulator each build the catalog from the same files for
 * the same serial and get the same entries in the same order, so an entry
 * is named between them by its index. */

#include <stddef.h>

#include <formats/rxml.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Entries a game can have at most; more are left out */
#define PATCH_CATALOG_MAX 256
/* The words of a bit set over the entries */
#define PATCH_CATALOG_WORDS (PATCH_CATALOG_MAX / 32)

/* A patch file: its repository's name, its bytes (not NUL-terminated) */
typedef struct patch_catalog_source {
    const char* repository;
    const unsigned char* data;
    size_t size;
} patch_catalog_source_t;

typedef struct patch_catalog_entry {
    /* The patch's attributes, in the parsed file; author and note may be NULL */
    const char* name;
    const char* author;
    const char* note;
    /* The repository of its first file */
    const char* repository;
    /* Its group, its label in the group's option and its rates (NULL when
     * none), from its first <Metadata> */
    const char* group;
    const char* choice;
    const char* rates;
    /* The description of its group's option, when it gives one */
    const char* group_note;
    /* FrameRate="1": the rate picked is the game's frame rate, and the
     * frontend's: the core runs at it */
    int frame_rate;
    /* ExtraMemory="<MB>": the game needs that much memory more than a console's while the
     * patch is on (a larger heap of its own); the core gives it at least that much (its
     * Extra Memory option is raised to it, never lowered). 0 when not given. */
    unsigned extra_memory;
    /* The sizes ("1920x1080") a patch is for, or NULL: Display, the size of
     * the picture the game puts out, and Render, the size it draws at. The
     * first patch of a group may give the group's sizes with no patch on
     * (GameDisplay, GameRender), or another group whose choice picks its own
     * (MatchGroup): the patch of this group with the size that group's choice
     * has, Display for Display, Render for Render (patch_catalog_match). */
    const char* display;
    const char* render;
    const char* game_display;
    const char* game_render;
    const char* match_group;
    /* The versions of the game it is for, ", " between them; cut short when long */
    char versions[96];
    /* Its core option's key: the same for the same patch of the same game */
    char key[32];
} patch_catalog_entry_t;

/* One <Metadata> of the game's files: @entry, or -1 when a repository before
 * this one has the patch for the same version and executable */
typedef struct patch_catalog_metadata {
    struct rxml_node* node;
    int entry;
} patch_catalog_metadata_t;

typedef struct patch_catalog {
    rxml_document_t** docs;
    unsigned doc_count;
    patch_catalog_metadata_t* metadata;
    unsigned metadata_count;
    patch_catalog_entry_t entries[PATCH_CATALOG_MAX];
    unsigned count;
} patch_catalog_t;

/* The patches of @serial in @sources, in their order. @cat is cleared first.
 * A file that does not parse is left out. Returns 0 when memory ran out
 * (what was found so far is kept). Free with patch_catalog_free. */
int patch_catalog_build(patch_catalog_t* cat, const patch_catalog_source_t* sources,
                        size_t source_count, const char* serial);
void patch_catalog_free(patch_catalog_t* cat);

/* The key's hash for @serial and @name, as in patch_catalog_entry_t.key */
void patch_catalog_key(char* s, size_t len, const char* serial, const char* name);

/* The patch of @group (the entries of @cat with that Group) whose Display or
 * Render is the size @size_of (an entry; -1: the group @size_of_group has
 * its choice at Game default, and its first GameDisplay and GameRender are
 * taken) has: its index, -1 when none. */
int patch_catalog_match(const patch_catalog_t* cat, const char* group, int size_of,
                        const char* size_of_group);

/* The rates in an entry's Rates list, in its order: @fn(@ctx, rate) for each,
 * a rate being a number from 1 to 1000 or 0 for "display" (the display's own
 * refresh rate, worked out when the game starts). Others are left out. */
void patch_catalog_each_rate(const char* rates, void (*fn)(void* ctx, unsigned rate), void* ctx);

RETRO_END_DECLS

#endif
