/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* patch_catalog: a game's patches from two repositories.
 *   - only files whose TitleID lists the serial (not one that only mentions it);
 *   - one entry a name, its versions listed once each, its author and note;
 *   - the second repository's patch of the same name: the same entry, its metadata for a
 *     version the first has left out (-1), for another version kept;
 *   - the keys stable and distinct, the same for the same serial and name;
 *   - a file that does not parse, an empty serial;
 *   - the core's own Lower Audio Latency (ParaLLEl/) for Bloodborne, Dark Souls III and
 *     Sekiro: one entry for every version, its mask line finding the sound engine's update
 *     time and making it 16666; an executable given is checked to have the line once. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/patch_catalog.h"

static int failures = 0;

#define CHECK(cond, what)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            printf("FAIL %s (line %d)\n", what, __LINE__);                                     \
            ++failures;                                                                        \
        }                                                                                      \
    } while (0)

static const char first[] =
    "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
    "<Patch>\n"
    "  <TitleID>\n    <ID>CUSA00001</ID>\n    <ID> CUSA00207 </ID>\n  </TitleID>\n"
    "  <Metadata Title=\"Game\" Name=\"60 FPS\" Note=\"Unlocks the framerate.\" Author=\"Kyo\"\n"
    "            AppVer=\"01.09\" AppElf=\"eboot.bin\">\n"
    "    <PatchList><Line Type=\"bytes\" Address=\"0x1000\" Value=\"90\"/></PatchList>\n"
    "  </Metadata>\n"
    "  <Metadata Title=\"Game\" Name=\"60 FPS\" AppVer=\"01.04\" AppElf=\"eboot.bin\">\n"
    "    <PatchList><Line Type=\"bytes\" Address=\"0x2000\" Value=\"90\"/></PatchList>\n"
    "  </Metadata>\n"
    "  <Metadata Title=\"Game\" Name=\"Skip Intro\" AppVer=\"01.09\" AppElf=\"eboot.bin\">\n"
    "    <PatchList><Line Type=\"bytes\" Address=\"0x3000\" Value=\"EB\"/></PatchList>\n"
    "  </Metadata>\n"
    "</Patch>\n";

static const char second[] =
    "<Patch>\n"
    "  <TitleID><ID>CUSA00207</ID></TitleID>\n"
    "  <Metadata Name=\"60 FPS\" Author=\"illusion\" AppVer=\"01.09\" AppElf=\"eboot.bin\">\n"
    "    <PatchList><Line Type=\"bytes\" Address=\"0x1000\" Value=\"91\"/></PatchList>\n"
    "  </Metadata>\n"
    "  <Metadata Name=\"60 FPS\" AppVer=\"01.10\" AppElf=\"eboot.bin\">\n"
    "    <PatchList><Line Type=\"bytes\" Address=\"0x1100\" Value=\"91\"/></PatchList>\n"
    "  </Metadata>\n"
    "  <Metadata Name=\"Disable Blur\" AppVer=\"01.09\" AppElf=\"eboot.bin\">\n"
    "    <PatchList><Line Type=\"bytes\" Address=\"0x4000\" Value=\"00\"/></PatchList>\n"
    "  </Metadata>\n"
    "</Patch>\n";

/* The serial only in a note: not this game's */
static const char other[] =
    "<Patch>\n"
    "  <TitleID><ID>CUSA09999</ID></TitleID>\n"
    "  <Metadata Name=\"Like CUSA00207\" AppVer=\"01.00\" AppElf=\"eboot.bin\">\n"
    "    <PatchList/>\n"
    "  </Metadata>\n"
    "</Patch>\n";

static const char broken[] = "<Patch><TitleID><ID>CUSA00207</ID></TitleID><Metadata Name=";

static patch_catalog_source_t source(const char* repository, const char* text) {
    patch_catalog_source_t s;
    s.repository = repository;
    s.data = (const unsigned char*)text;
    s.size = strlen(text);
    return s;
}

static int find(const patch_catalog_t* cat, const char* name) {
    unsigned i;
    for (i = 0; i < cat->count; i++)
        if (strcmp(cat->entries[i].name, name) == 0)
            return (int)i;
    return -1;
}

static patch_catalog_t cat;

static unsigned char* read_file(const char* path, size_t* size) {
    FILE* f = fopen(path, "rb");
    unsigned char* data;
    long n;
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    data = (unsigned char*)malloc((size_t)n + 1);
    if (data && fread(data, 1, (size_t)n, f) != (size_t)n) {
        free(data);
        data = NULL;
    }
    fclose(f);
    *size = (size_t)n;
    return data;
}

/* The bytes of a mask line's Address ("4D 61 ?? ..."), -1 for a wildcard; their count */
static size_t mask_bytes(const char* address, int* out, size_t cap) {
    size_t n = 0;
    while (*address && n < cap) {
        unsigned v;
        if (*address == ' ') {
            address++;
            continue;
        }
        if (address[0] == '?') {
            out[n++] = -1;
            address += address[1] == '?' ? 2 : 1;
            continue;
        }
        if (sscanf(address, "%2x", &v) != 1)
            break;
        out[n++] = (int)v;
        address += 2;
    }
    return n;
}

/* Where @pattern (-1: any byte) is in @data, counted */
static size_t mask_hits(const unsigned char* data, size_t size, const int* pattern, size_t n,
                        size_t* first) {
    size_t at, hits = 0, j;
    for (at = 0; at + n <= size; at++) {
        if (data[at] != (unsigned char)pattern[0])
            continue;
        for (j = 1; j < n; j++)
            if (pattern[j] != -1 && data[at + j] != (unsigned char)pattern[j])
                break;
        if (j == n && hits++ == 0)
            *first = at;
    }
    return hits;
}

/* The memory a patch of Bloodborne's adds to the game's two graphics heaps, in bytes: its
 * lines write the upper half of the sizes in the heap table's Master_ps4_GFXMIX row, 2287 MB
 * (GFX_GraphicsPrivate) and 886 MB (GFX_GraphicsPrivateB). 0 if it leaves them alone */
static unsigned long long heap_growth(const rxml_node_t* patch) {
    unsigned long long growth = 0;
    const rxml_node_t* list;
    const rxml_node_t* line;
    for (list = patch->children; list; list = list->next) {
        for (line = list->children; line; line = line->next) {
            const char* address = rxml_node_attrib((rxml_node_t*)line, "Address");
            const char* value = rxml_node_attrib((rxml_node_t*)line, "Value");
            unsigned long at;
            unsigned long bytes;
            if (!address || !value)
                continue;
            at = strtoul(address, NULL, 16);
            if (at != 0x4b36ddaul && at != 0x4b36de2ul)
                continue;
            bytes = strtoul(value, NULL, 16);
            bytes = (bytes >> 8) | ((bytes & 0xff) << 8);
            growth += (unsigned long long)bytes << 16;
            growth -= at == 0x4b36ddaul ? 0x8ef00000ul : 0x37600000ul;
        }
    }
    return growth;
}

/* Bloodborne's Light Grid and Motion Blur Resolution groups, from shadPS4's
 * file as the core keeps it: Match Resolution picks the patch made for the
 * size the Resolution group's choice has */
static void resolution_match(void) {
    patch_catalog_source_t src;
    size_t size = 0;
    unsigned char* data = read_file("src/resources/patches/shadPS4/Bloodborne.xml", &size);
    CHECK(data != NULL, "shadPS4's Bloodborne.xml");
    if (!data)
        return;
    src.repository = "shadPS4";
    src.data = data;
    src.size = size;
    CHECK(patch_catalog_build(&cat, &src, 1, "CUSA00207"), "built from shadPS4's file");
    {
        /* Match Resolution: the light grid made for the picture's size,
         * the motion blur for the drawn size */
        const int r1440 = find(&cat, "Resolution Patch 2560x1440 (16:9)");
        const int ui1440 = find(&cat, "Decoupled 1080p UI (2560x1440 render res)");
        const int r720 = find(&cat, "Resolution Patch 1280x720 (16:9)");
        const int lg1080 = find(&cat, "1080p Light Grid (READ NOTES)");
        const int lg1440 = find(&cat, "1440p Light Grid (READ NOTES)");
        const int mb1080 = find(&cat, "HD Motion Blur 1080p (1920x1080)");
        const int mb1440 = find(&cat, "HD Motion Blur 1440p (2560x1440)");
        CHECK(r1440 >= 0 && ui1440 >= 0 && r720 >= 0 && lg1080 >= 0 && lg1440 >= 0 &&
                  mb1080 >= 0 && mb1440 >= 0,
              "the resolution, light grid and motion blur patches");
        CHECK(patch_catalog_match(&cat, "Light Grid", r1440, "Resolution") == lg1440 &&
                  patch_catalog_match(&cat, "Motion Blur Resolution", r1440,
                                      "Resolution") == mb1440,
              "2560x1440: the 1440p light grid and motion blur");
        CHECK(patch_catalog_match(&cat, "Light Grid", ui1440, "Resolution") == lg1080 &&
                  patch_catalog_match(&cat, "Motion Blur Resolution", ui1440,
                                      "Resolution") == mb1440,
              "2560x1440 with the interface at 1080p: a 1080p light grid");
        CHECK(patch_catalog_match(&cat, "Light Grid", -1, "Resolution") == lg1080 &&
                  patch_catalog_match(&cat, "Motion Blur Resolution", -1,
                                      "Resolution") == mb1080,
              "the game's own 1080p");
        CHECK(patch_catalog_match(&cat, "Light Grid", r720, "Resolution") == -1,
              "none made for 1280x720");
        {
            /* The core's 3200x1800, between 2560x1440 and 3840x2160: no light grid is made
             * for it */
            const int r1800 = find(&cat, "Resolution Patch 3200x1800 (16:9)");
            CHECK(r1800 > r1440, "3200x1800 after 2560x1440");
            CHECK(patch_catalog_match(&cat, "Light Grid", r1800, "Resolution") == -1,
                  "none made for 3200x1800");
        }
        {
            /* A patch that makes the game's graphics heaps larger asks for the memory it
             * takes: without it the second heap is not made, and a texture that no longer
             * fits the first is read without having been made */
            unsigned i;
            unsigned grown = 0;
            for (i = 0; i < cat.metadata_count; i++) {
                const patch_catalog_metadata_t* m = &cat.metadata[i];
                const unsigned long long growth = heap_growth(m->node);
                if (growth == 0 || m->entry < 0)
                    continue;
                grown++;
                CHECK(((unsigned long long)cat.entries[m->entry].extra_memory << 20) >= growth,
                      cat.entries[m->entry].name);
            }
            CHECK(grown == 17, "the patches with larger heaps");
            CHECK(cat.entries[r720].extra_memory == 0, "none asked for at 1280x720");
        }
    }
    free(data);
}

/* The core's own patches (src/resources/patches/ParaLLEl), as the catalog reads them for each
 * game's serials: two entries, for every version (no AppVer). Double Sound Update Rate's line
 * finds MagicOrchestra's update time by its text and halves it, leaving the rest of the line;
 * Lower Audio Latency's finds FMOD's mixer blocks in its code and makes the 4 kept 2.
 * An executable given (argv) is patched as the emulator does it: exactly once. */
/* No two lines of one patch write the same bytes, save a line of zeroes that clears a block
 * the lines after it fill: one written over another leaves bytes neither meant (a jump into a
 * cave whose last byte another line rewrote went to no code at all, and the game crashed).
 * Lines limited to rates that never meet (MinRate, MaxRate) are never both written. */
static void no_line_overwrites(const char* file) {
    static unsigned long start[1024], end[1024], lo[1024], hi[1024];
    static int zero[1024], at[1024];
    unsigned m;
    for (m = 0; m < cat.metadata_count; m++) {
        const char* name = rxml_node_attrib(cat.metadata[m].node, "Name");
        struct rxml_node* line = cat.metadata[m].node->children;
        unsigned n = 0, i, j;
        int index = 0;
        while (line && (!line->name || strcmp(line->name, "PatchList") != 0))
            line = line->next;
        for (line = line ? line->children : NULL; line; line = line->next) {
            const char* type;
            const char* address;
            const char* value;
            size_t len, k;
            if (!line->name || strcmp(line->name, "Line") != 0)
                continue;
            index++;
            type = rxml_node_attrib(line, "Type");
            address = rxml_node_attrib(line, "Address");
            value = rxml_node_attrib(line, "Value");
            if (!type || !address || !value)
                continue;
            if (strcmp(type, "bytes") == 0)
                len = strlen(value) / 2;
            else if (strncmp(type, "rate_", 5) == 0 && !rxml_node_attrib(line, "Offset"))
                len = 4; /* with an Offset, found by its pattern as a mask is */
            else
                continue; /* masks find their bytes; the others are not code */
            if (n == 1024) {
                CHECK(0, "fewer than 1024 lines in a patch");
                break;
            }
            start[n] = strtoul(address, NULL, 16);
            end[n] = start[n] + (unsigned long)len;
            zero[n] = strcmp(type, "bytes") == 0;
            for (k = 0; zero[n] && value[k]; k++)
                if (value[k] != '0')
                    zero[n] = 0;
            at[n] = index;
            {
                const char* min_rate = rxml_node_attrib(line, "MinRate");
                const char* max_rate = rxml_node_attrib(line, "MaxRate");
                lo[n] = min_rate ? strtoul(min_rate, NULL, 10) : 0;
                hi[n] = max_rate ? strtoul(max_rate, NULL, 10) : ~0UL;
            }
            n++;
        }
        for (i = 0; i < n; i++)
            for (j = i + 1; j < n; j++)
                if (start[i] < end[j] && start[j] < end[i] && !zero[i] && lo[i] <= hi[j] &&
                    lo[j] <= hi[i]) {
                    printf("patch_catalog: %s: %s: line %d (0x%lx) and line %d (0x%lx) write the "
                           "same bytes\n",
                           file, name ? name : "?", at[i], start[i], at[j], start[j]);
                    CHECK(0, "no line writes over another");
                }
    }
}

static void parallel_patches(int argc, char** argv) {
    static const char* const files[] = {"src/resources/patches/ParaLLEl/Bloodborne.xml",
                                        "src/resources/patches/ParaLLEl/DarkSoulsIII.xml",
                                        "src/resources/patches/ParaLLEl/Sekiro.xml"};
    static const char* const serials[] = {"CUSA03173", "CUSA03388", "CUSA12047"};
    unsigned f;
    int a;
    for (f = 0; f < 3; f++) {
        patch_catalog_source_t src;
        size_t size = 0;
        unsigned char* data = read_file(files[f], &size);
        int entry;
        CHECK(data != NULL, files[f]);
        if (!data)
            continue;
        src.repository = "ParaLLEl";
        src.data = data;
        src.size = size;
        CHECK(patch_catalog_build(&cat, &src, 1, serials[f]), "built from the core's file");
        /* Lower Audio Latency: FMOD's mixer keeps 2 blocks of 256 samples, not 4. Its line
         * finds where FMOD's own code sets the two (the block's length, then all the blocks'
         * together) and writes 512 over the 1024: the bytes are each game's own. */
        entry = find(&cat, "Lower Audio Latency");
        /* Bloodborne has nineteen more: the Model Detail group's, the Frame Rate
         * group's, the graphics settings' (gparam lines), Job Wait Pause and HLE
         * Emulation (an emevd line); Dark Souls III and Sekiro have the eighteen sizes of
         * their Resolution group too */
        CHECK(entry >= 0 && cat.count == (f == 0 ? 21u : f == 1 ? 34u : 33u), "its patches");
        if (f != 0) {
            /* Resolution, the sizes of Bloodborne's, found by their patterns: every version */
            const int r1800 = find(&cat, "Resolution 3200x1800 (16:9)");
            const int r720 = find(&cat, "Resolution 1280x720 (16:9)");
            CHECK(r1800 >= 0 && r720 >= 0 && r720 < r1800 &&
                      strcmp(cat.entries[r1800].group, "Resolution") == 0 &&
                      cat.entries[r1800].versions[0] == '\0' &&
                      strcmp(cat.entries[r1800].display, "3200x1800") == 0,
                  "the Resolution group, for every version");
            CHECK(patch_catalog_match(&cat, "Resolution", -1, "Resolution") == -1,
                  "no choice of it is the game's own 1920x1080");
            {
                /* Above 2560x1440 the game's graphics heap is made larger, and the memory
                 * that takes is asked for (ExtraMemory) */
                const int r2160 = find(&cat, "Resolution 3840x2160 (16:9)");
                CHECK(r2160 >= 0 && cat.entries[r2160].extra_memory == 2112u &&
                          cat.entries[r720].extra_memory == 0u,
                      "the memory 3840x2160 needs, none at 1280x720");
            }
        }
        if (f == 1) {
            /* Dark Souls III's event scripts are of the same family (0xCD) */
            const int hle = find(&cat, "HLE Emulation");
            CHECK(hle >= 0 && cat.entries[hle].versions[0] == '\0',
                  "Dark Souls III's HLE Emulation, for every version");
            {
                const int lod = find(&cat, "Highest Model Detail Everywhere");
                CHECK(lod >= 0 && cat.entries[lod].versions[0] == '\0' &&
                          strcmp(cat.entries[lod].group, "Model Detail") == 0,
                      "Dark Souls III's Model Detail, for every version");
            }
            {
                const int pause = find(&cat, "Job Wait Pause");
                CHECK(pause >= 0 && cat.entries[pause].versions[0] == '\0',
                      "Dark Souls III's Job Wait Pause, for every version");
            }
            {
                const int skip = find(&cat, "Skip Intro + warning message");
                CHECK(skip >= 0 && cat.entries[skip].versions[0] == '\0',
                      "Dark Souls III's Skip Intro + warning message, for every version");
            }
            {
                /* Unlock FPS: a rated patch for every version, found by its patterns */
                const int unlock = find(&cat, "Unlock FPS");
                CHECK(unlock >= 0 && cat.entries[unlock].versions[0] == '\0' &&
                          cat.entries[unlock].frame_rate &&
                          strcmp(cat.entries[unlock].group, "Frame Rate") == 0 &&
                          strstr(cat.entries[unlock].rates, "display") != NULL,
                      "Dark Souls III's Unlock FPS, rated, for every version");
            }
            {
                /* Bloodborne's graphics settings, by the names in its own param files */
                const int shadow = find(&cat, "Shadow Map Resolution Highest");
                const int dof = find(&cat, "Depth of Field Quality Highest");
                CHECK(shadow >= 0 && cat.entries[shadow].versions[0] == '\0' &&
                          strcmp(cat.entries[shadow].group, "Shadow Quality") == 0,
                      "Dark Souls III's Shadow Quality, for every version");
                CHECK(dof >= 0 && strcmp(cat.entries[dof].group, "Depth of Field Quality") == 0,
                      "Dark Souls III's Depth of Field Quality");
            }
        }
        if (f == 2) {
            /* Sekiro: Dark Souls III's pacer and boot screens, found by their patterns */
            const int unlock = find(&cat, "Unlock FPS");
            const int skip = find(&cat, "Skip Intro + warning message");
            CHECK(unlock >= 0 && cat.entries[unlock].versions[0] == '\0' &&
                      cat.entries[unlock].frame_rate &&
                      strcmp(cat.entries[unlock].group, "Frame Rate") == 0 &&
                      strstr(cat.entries[unlock].rates, "display") != NULL,
                  "Sekiro's Unlock FPS, rated, for every version");
            CHECK(skip >= 0 && cat.entries[skip].versions[0] == '\0',
                  "Sekiro's Skip Intro + warning message, for every version");
            {
                const int lod = find(&cat, "Highest Model Detail Everywhere");
                CHECK(lod >= 0 && cat.entries[lod].versions[0] == '\0' &&
                          strcmp(cat.entries[lod].group, "Model Detail") == 0,
                      "Sekiro's Model Detail, grouped, for every version");
            }
            {
                /* HLE Emulation: its event scripts' frame waits (an emevd line; Kraken DCX
                 * files) and the wait after death cut (a mask line) */
                const int hle = find(&cat, "HLE Emulation");
                CHECK(hle >= 0 && cat.entries[hle].versions[0] == '\0',
                      "Sekiro's HLE Emulation, for every version");
                CHECK(hle == entry + 1, "Sekiro's HLE Emulation, right after Lower Audio Latency");
            }
            {
                /* Graphics settings by its drawparam files (GPARAM version 5), as Bloodborne's */
                const int shadow = find(&cat, "Shadow Map Resolution Highest");
                CHECK(shadow >= 0 && cat.entries[shadow].versions[0] == '\0' &&
                          strcmp(cat.entries[shadow].group, "Shadow Quality") == 0,
                      "Sekiro's Shadow Quality, grouped, for every version");
            }
        }
        if (f == 0) {
            const int pause = find(&cat, "Job Wait Pause");
            const int hle = find(&cat, "HLE Emulation");
            CHECK(pause >= 0 && cat.entries[pause].versions[0] == '\0',
                  "Job Wait Pause, for every version");
            CHECK(hle >= 0 && cat.entries[hle].versions[0] == '\0',
                  "HLE Emulation, for every version");
            static const char* const detail[] = {"Highest Model Detail Everywhere",
                                                 "Lower Model Detail Everywhere",
                                                 "Lowest Model Detail Everywhere"};
            unsigned d;
            for (d = 0; d < 3; d++) {
                const int lod = find(&cat, detail[d]);
                CHECK(lod >= 0 && cat.entries[lod].versions[0] == '\0',
                      "a model detail patch, for every version");
                CHECK(lod >= 0 && strcmp(cat.entries[lod].group, "Model Detail") == 0,
                      "in the Model Detail group");
            }
            {
                /* A graphics setting: a group of choices for every version */
                const int shadow = find(&cat, "Shadow Map Resolution Highest");
                const int far = find(&cat, "Shadow Distance x2");
                CHECK(shadow >= 0 && far >= 0, "the graphics settings");
                if (shadow >= 0 && far >= 0) {
                    CHECK(strcmp(cat.entries[shadow].group, "Shadow Quality") == 0 &&
                              strcmp(cat.entries[far].group, "Shadow Distance") == 0 &&
                              cat.entries[far].versions[0] == '\0',
                          "in their groups, for every version");
                }
            }
            {
              /* The Frame Rate group: the rated patch sets the frame rate, at
               * 144 and the display's among its rates */
              const int rate = find(&cat, "Frame Rate");
              const int uncapped = find(&cat, "Uncapped Frame Rate");
              const int thirty = find(&cat, "Frame Rate 30, Lower Input Delay");
              CHECK(rate >= 0 && uncapped >= 0 && thirty >= 0,
                    "the frame rate patches");
              if (rate >= 0 && uncapped >= 0 && thirty >= 0) {
                CHECK(strcmp(cat.entries[rate].group, "Frame Rate") == 0 &&
                          strcmp(cat.entries[uncapped].group, "Frame Rate") ==
                              0 &&
                          strcmp(cat.entries[thirty].group, "Frame Rate") == 0,
                      "one group");
                CHECK(cat.entries[rate].frame_rate &&
                          cat.entries[uncapped].frame_rate &&
                          !cat.entries[thirty].frame_rate,
                      "the rated and uncapped ones set the frame rate");
                CHECK(strstr(cat.entries[rate].rates, "144") != NULL &&
                          strstr(cat.entries[rate].rates, "display") != NULL,
                      "144 and the display's rate");
                CHECK(strcmp(cat.entries[rate].versions, "01.09") == 0,
                      "for 1.09");
              }
            }
        }
        if (entry >= 0) {
            static const unsigned char code[3][24] = {
                {0x41, 0xc7, 0x85, 0xf4, 0x07, 0, 0, 0, 0x01, 0, 0,
                 0x41, 0xc7, 0x85, 0xf8, 0x07, 0, 0, 0, 0x04, 0, 0, 0x49, 0xc7},
                {0x41, 0xc7, 0x85, 0xf4, 0x07, 0, 0, 0, 0x01, 0, 0,
                 0x41, 0xc7, 0x85, 0xf8, 0x07, 0, 0, 0, 0x04, 0, 0, 0x49, 0xc7},
                {0x48, 0xb9, 0, 0x01, 0, 0, 0, 0x04, 0, 0, 0x49, 0x8d, 0xbd, 0, 0x08, 0, 0}};
            struct rxml_node* line = NULL;
            int pattern[64];
            size_t n, first = 0;
            unsigned m;
            CHECK(cat.entries[entry].versions[0] == '\0', "for every version");
            CHECK(cat.metadata_count == (f == 0 ? 21u : f == 1 ? 34u : 33u),
                  "a metadata for each patch");
            for (m = 0; m < cat.metadata_count; m++) {
                const char* name = rxml_node_attrib(cat.metadata[m].node, "Name");
                if (name && strcmp(name, "Lower Audio Latency") == 0) {
                    line = cat.metadata[m].node->children->children;
                    while (line && (!line->name || strcmp(line->name, "Line") != 0))
                        line = line->next;
                }
            }
            CHECK(line && strcmp(rxml_node_attrib(line, "Type"), "mask") == 0, "a mask line");
            if (line) {
                const int offset = atoi(rxml_node_attrib(line, "Offset"));
                const unsigned char* at;
                n = mask_bytes(rxml_node_attrib(line, "Address"), pattern, 64);
                CHECK(mask_hits(code[f], sizeof(code[f]), pattern, n, &first) == 1 && first == 0,
                      "FMOD's code found");
                at = code[f] + first + (size_t)offset;
                CHECK(at[0] == 0 && at[1] == 0x04 && at[2] == 0 && at[3] == 0,
                      "the offset is the 1024 of all the blocks together");
                CHECK(strcmp(rxml_node_attrib(line, "Value"), "00020000") == 0,
                      "512 written there: 2 blocks of 256");
                for (a = 1; a < argc; a++) {
                    size_t esize = 0, hits;
                    unsigned char* exe = read_file(argv[a], &esize);
                    hits = exe ? mask_hits(exe, esize, pattern, n, &first) : 0;
                    CHECK(hits <= 1, "FMOD's code at most once in an executable");
                    printf("patch_catalog: %s: %s's mixer blocks %u time(s)\n", argv[a], files[f],
                           (unsigned)hits);
                    free(exe);
                }
            }
        }
        /* Double Sound Update Rate */
        entry = find(&cat, "Double Sound Update Rate");
        CHECK(entry >= 0, "the update rate's patch");
        if (entry >= 0) {
            struct rxml_node* line = NULL;
            int pattern[64];
            size_t n;
            unsigned m;
            CHECK(cat.entries[entry].versions[0] == '\0', "for every version");
            CHECK(strcmp(cat.entries[entry].repository, "ParaLLEl") == 0, "the core's");
            for (m = 0; m < cat.metadata_count; m++) {
                const char* name = rxml_node_attrib(cat.metadata[m].node, "Name");
                if (name && strcmp(name, "Double Sound Update Rate") == 0) {
                    line = cat.metadata[m].node->children->children;
                    while (line && (!line->name || strcmp(line->name, "Line") != 0))
                        line = line->next;
                }
            }
            CHECK(line && strcmp(rxml_node_attrib(line, "Type"), "mask_halve") == 0, "a halving line");
            if (line) {
                /* The game's text, and as another patch leaves it (Bloodborne's 60 FPS++ writes
                 * 16666 there): found in both, at the value, five bytes of it */
                static const char* const texts[] = {
                    "FmodStreamBuffSize= 196608\nMainThreadUpdateTime= 33333\nUseFmodLoader= FALSE\n",
                    "FmodStreamBuffSize= 196608\nMainThreadUpdateTime= 16666\nUseFmodLoader= FALSE\n"};
                const int offset = atoi(rxml_node_attrib(line, "Offset"));
                unsigned t;
                n = mask_bytes(rxml_node_attrib(line, "Address"), pattern, 64);
                CHECK(n == 28, "the key, five bytes of value, the line's end");
                CHECK(strcmp(rxml_node_attrib(line, "Size"), "5") == 0, "five bytes halved");
                for (t = 0; t < 2; t++) {
                    size_t first = 0;
                    CHECK(mask_hits((const unsigned char*)texts[t], strlen(texts[t]), pattern, n,
                                    &first) == 1 &&
                              first == 27,
                          "the update time's line found");
                    CHECK(texts[t][first + (size_t)offset - 2] == '=' &&
                              texts[t][first + (size_t)offset + 5] == '\n',
                          "the offset is the value's");
                }
                /* Executables given: the line once in each, as the scan finds the first */
                for (a = 1; f == 0 && a < argc; a++) {
                    size_t esize = 0, first = 0, hits;
                    unsigned char* exe = read_file(argv[a], &esize);
                    CHECK(exe != NULL, argv[a]);
                    hits = exe ? mask_hits(exe, esize, pattern, n, &first) : 0;
                    CHECK(hits == 1, "the line once in the executable");
                    printf("patch_catalog: %s: the update time's line %u time(s)\n", argv[a],
                           (unsigned)hits);
                    free(exe);
                }
            }
        }
        no_line_overwrites(files[f]);
        patch_catalog_free(&cat);
        free(data);
    }
}

/* A group: two patches, one with rates */
static const char grouped[] =
    "<Patch><TitleID><ID>CUSA00207</ID></TitleID>"
    "<Metadata Name=\"Rate\" Group=\"Frame Rate\" Choice=\"%u FPS\" "
    "Rates=\"60, 144,display,0,1001,x,90 \"><PatchList/></Metadata>"
    "<Metadata Name=\"Uncapped\" Group=\"Frame Rate\" GroupNote=\"The rate.\">"
    "<PatchList/></Metadata>"
    "</Patch>";

static void collect_rate(void *ctx, unsigned rate) {
  unsigned *list = (unsigned *)ctx;
  if (list[0] < 15)
    list[++list[0]] = rate;
}

static void groups(void) {
  patch_catalog_source_t src;
  unsigned rates[16];
  int rate, uncapped;
  src.repository = "ParaLLEl";
  src.data = (const unsigned char *)grouped;
  src.size = sizeof(grouped) - 1;
  CHECK(patch_catalog_build(&cat, &src, 1, "CUSA00207"),
        "built the grouped file");
  rate = find(&cat, "Rate");
  uncapped = find(&cat, "Uncapped");
  CHECK(rate >= 0 && uncapped >= 0, "both patches of the group");
  if (rate >= 0 && uncapped >= 0) {
    CHECK(strcmp(cat.entries[rate].group, "Frame Rate") == 0 &&
              strcmp(cat.entries[uncapped].group, "Frame Rate") == 0,
          "their group");
    CHECK(strcmp(cat.entries[rate].choice, "%u FPS") == 0 &&
              cat.entries[uncapped].choice == NULL &&
              cat.entries[uncapped].rates == NULL,
          "a choice label and rates, or none");
    CHECK(cat.entries[rate].group_note == NULL &&
              strcmp(cat.entries[uncapped].group_note, "The rate.") == 0,
          "a group's description, from the patch that gives it");
    rates[0] = 0;
    patch_catalog_each_rate(cat.entries[rate].rates, collect_rate, rates);
    CHECK(rates[0] == 4 && rates[1] == 60 && rates[2] == 144 && rates[3] == 0 &&
              rates[4] == 90,
          "the rates in order, display as 0, those out of range or not numbers "
          "left out");
  }
  patch_catalog_free(&cat);
}

int main(int argc, char** argv) {
    patch_catalog_source_t sources[4];
    char key[32];
    int fps, intro, blur;
    unsigned i, superseded = 0, fps_metadata = 0;

    groups();
    sources[0] = source("shadPS4", first);
    sources[1] = source("shadPS4", other);
    sources[2] = source("GoldHEN", broken);
    sources[3] = source("GoldHEN", second);

    CHECK(patch_catalog_build(&cat, sources, 4, "CUSA00207"), "built");
    CHECK(cat.doc_count == 2, "the two files for the game, not the one mentioning it");
    CHECK(cat.count == 3, "three patches");
    fps = find(&cat, "60 FPS");
    intro = find(&cat, "Skip Intro");
    blur = find(&cat, "Disable Blur");
    CHECK(fps == 0 && intro == 1 && blur == 2, "in the order of the files");
    if (fps == 0 && intro == 1 && blur == 2) {
        CHECK(strcmp(cat.entries[fps].versions, "01.09, 01.04, 01.10") == 0,
              "each version once, in order");
        CHECK(strcmp(cat.entries[fps].author, "Kyo") == 0 &&
                  strcmp(cat.entries[fps].note, "Unlocks the framerate.") == 0 &&
                  strcmp(cat.entries[fps].repository, "shadPS4") == 0,
              "the first file's author, note and repository");
        CHECK(cat.entries[intro].author == NULL && cat.entries[intro].note == NULL,
              "no author, no note");
        CHECK(strcmp(cat.entries[blur].repository, "GoldHEN") == 0, "the second repository's");
    }
    CHECK(cat.metadata_count == 6, "every metadata of the two files");
    for (i = 0; i < cat.metadata_count; i++) {
        if (cat.metadata[i].entry < 0)
            superseded++;
        else if (cat.metadata[i].entry == fps)
            fps_metadata++;
    }
    CHECK(superseded == 1, "the second repository's 01.09 left to the first's");
    CHECK(fps_metadata == 3, "01.09 and 01.04 from the first, 01.10 from the second");
    CHECK(strncmp(cat.entries[0].key, "shadps4_patch_", 14) == 0 &&
              strlen(cat.entries[0].key) == 22,
          "a key of its own prefix and eight hex digits");
    patch_catalog_key(key, sizeof(key), "CUSA00207", "60 FPS");
    CHECK(strcmp(key, cat.entries[0].key) == 0, "the same key again");
    CHECK(strcmp(cat.entries[0].key, cat.entries[1].key) != 0 &&
              strcmp(cat.entries[1].key, cat.entries[2].key) != 0,
          "distinct keys");
    patch_catalog_key(key, sizeof(key), "CUSA00001", "60 FPS");
    CHECK(strcmp(key, cat.entries[0].key) != 0, "another game's differs");
    patch_catalog_free(&cat);
    CHECK(cat.count == 0 && cat.doc_count == 0 && cat.metadata == NULL, "freed");

    /* The other serial of the first file */
    CHECK(patch_catalog_build(&cat, sources, 4, "CUSA00001"), "built again");
    CHECK(cat.count == 2 && cat.doc_count == 1, "only the first file");
    patch_catalog_free(&cat);

    CHECK(patch_catalog_build(&cat, sources, 4, ""), "no serial");
    CHECK(cat.count == 0 && cat.doc_count == 0, "nothing for no serial");
    patch_catalog_free(&cat);

    parallel_patches(argc, argv);
    resolution_match();

    if (failures) {
        printf("patch_catalog: %d failed\n", failures);
        return 1;
    }
    printf("patch_catalog: all passed\n");
    return 0;
}
