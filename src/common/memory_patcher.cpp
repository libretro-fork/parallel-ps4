// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <encodings/utf.h>
#include <file/file_path.h>
#include <retro_dirent.h>
#include <retro_miscellaneous.h>
#include <streams/file_stream.h>

#include "common/elf_info.h"
#include "common/embedded_resources.h"
#include "common/emevd_patch.h"
#include "common/gparam_patch.h"
#include "common/param_patch.h"
#include "common/logging/log.h"
#include "common/patch_halve.h"
#include "common/patch_index.h"
#include "common/patch_rate.h"
#include "common/path_util.h"
#include "common/singleton.h"
#include "common/small_vector.h"
#include "common/xml.h"
#include "core/file_format/psf.h"
#include "core/file_sys/fs.h"
#include "memory_patcher.h"

namespace MemoryPatcher {

EXPORT uintptr_t g_eboot_address;
uint64_t g_eboot_image_size;
uintptr_t g_eboot_cave_begin;
uintptr_t g_eboot_cave_end;
// Where the next "cave" mask_jump32 line's code goes in g_eboot_cave_begin..g_eboot_cave_end
static uintptr_t cave_next;
// Code put past the end of the game's code by a cave_code line, by its Name: a mask_jump32
// line's Value calls or jumps to it as @Name (a rel32 to it), so that code several lines need
// is there once
struct CaveLabel {
    char name[32];
    uintptr_t address;
};
static constexpr int CaveLabelsMax = 32;
static CaveLabel cave_labels[CaveLabelsMax];
static int cave_label_count;

static uintptr_t FindCaveLabel(const char* name, size_t length) {
    for (int i = 0; i < cave_label_count; ++i) {
        if (strlen(cave_labels[i].name) == length &&
            memcmp(cave_labels[i].name, name, length) == 0) {
            return cave_labels[i].address;
        }
    }
    return 0;
}

// Room for @need bytes past the end of the game's code, 16-byte aligned; 0 when there is none
static uintptr_t TakeCaveRoom(uintptr_t need) {
    if (cave_next == 0 || cave_next + need > g_eboot_cave_end) {
        return 0;
    }
    const uintptr_t at = cave_next;
    cave_next = (cave_next + need + 15) & ~static_cast<uintptr_t>(15);
    return at;
}
char g_eboot_name[256];
char g_game_serial[32];
// The Patch Manager's choice (SetCatalogPatches)
static char catalog_serial[16];
static uint32_t catalog_on[PATCH_CATALOG_WORDS];
static uint16_t catalog_rates[PATCH_CATALOG_MAX];
// The gparam lines of the patches switched on, applied to the game's graphics param files
// once all patches are read (PrepareGparams)
static gparam_rule_t gparam_rules[GPARAM_RULES_MAX];
static unsigned gparam_rule_count;
// The param lines of the patches switched on, applied to the game's game params once all
// patches are read (PrepareParams)
static param_rule_t param_rules[PARAM_RULES_MAX];
static unsigned param_rule_count;
// An emevd line Op="frames_to_seconds" was read: the game's event scripts get their frame
// waits as waits in seconds (common/emevd_patch.h), once all patches are read (PrepareEvents)
static bool emevd_frames_to_seconds_on;

namespace {

// A value written as hex after 0x, $ or #; decimal otherwise. @digits is past the prefix.
int NumberBase(const char* s, const char** digits) {
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        *digits = s + 2;
        return 16;
    }
    if (s[0] == '$' || s[0] == '#') {
        *digits = s + 1;
        return 16;
    }
    *digits = s;
    return 10;
}

// @s as an unsigned number in its base (NumberBase), what follows the digits left out as
// std::stoul did; false when there are no digits
bool ParseUnsigned(const char* s, unsigned long long* out) {
    const char* digits = nullptr;
    const int base = NumberBase(s, &digits);
    char* end = nullptr;
    *out = strtoull(digits, &end, base);
    return end != digits;
}

// @bytes bytes of @value in hex, most significant first: at least that many digits
void AppendHex(char* out, size_t* length, size_t size, unsigned long long value, size_t bytes) {
    const int written =
        snprintf(out + *length, size - *length, "%0*llx", static_cast<int>(bytes * 2), value);
    if (written > 0) {
        *length += static_cast<size_t>(written);
    }
}

u32 ByteSwap32(u32 v) {
    return (v >> 24) | ((v >> 8) & 0xff00) | ((v << 8) & 0xff0000) | (v << 24);
}

u64 ByteSwap64(u64 v) {
    return (u64(ByteSwap32(u32(v))) << 32) | ByteSwap32(u32(v >> 32));
}

// The bytes a patch line of @type writes, in hex, into @out (at least 8 times the value's
// length and 16 more). False when the value is not one of its type.
bool ConvertValueToHex(const char* type, const char* value, char* out, size_t size) {
    size_t length = 0;
    out[0] = '\0';
    unsigned long long number = 0;
    if (strcmp(type, "byte") == 0 || strcmp(type, "bytes16") == 0 || strcmp(type, "bytes32") == 0 ||
        strcmp(type, "bytes64") == 0) {
        if (!ParseUnsigned(value, &number)) {
            return false;
        }
        const size_t bytes = type[4] == '\0' ? 1 : type[5] == '1' ? 2 : type[5] == '3' ? 4 : 8;
        if (bytes < 8) {
            number &= 0xffffffffull;
        }
        AppendHex(out, &length, size, number, bytes);
    } else if (strcmp(type, "float32") == 0) {
        char* end = nullptr;
        const float f = strtof(value, &end);
        if (end == value) {
            return false;
        }
        u32 bits = 0;
        memcpy(&bits, &f, sizeof(bits));
        AppendHex(out, &length, size, ByteSwap32(bits), sizeof(bits));
    } else if (strcmp(type, "float64") == 0) {
        char* end = nullptr;
        const double d = strtod(value, &end);
        if (end == value) {
            return false;
        }
        u64 bits = 0;
        memcpy(&bits, &d, sizeof(bits));
        AppendHex(out, &length, size, ByteSwap64(bits), sizeof(bits));
    } else if (strcmp(type, "utf8") == 0) {
        // Its bytes and a NUL
        for (const char* c = value;; ++c) {
            AppendHex(out, &length, size, static_cast<unsigned char>(*c), 1);
            if (!*c) {
                break;
            }
        }
    } else if (strcmp(type, "utf16") == 0) {
        // In UTF-16, little-endian, and a NUL
        const char* walk = value;
        for (;;) {
            u32 code = utf8_walk(&walk);
            if (code == 0) {
                break;
            }
            u16 units[2];
            size_t count = 1;
            if (code <= 0xFFFF) {
                units[0] = static_cast<u16>(code);
            } else {
                code -= 0x10000;
                units[0] = static_cast<u16>(0xD800 | (code >> 10));
                units[1] = static_cast<u16>(0xDC00 | (code & 0x3FF));
                count = 2;
            }
            for (size_t i = 0; i < count; ++i) {
                AppendHex(out, &length, size, units[i] & 0xFF, 1);
                AppendHex(out, &length, size, units[i] >> 8, 1);
            }
        }
        AppendHex(out, &length, size, 0, 2);
    } else if (strcmp(type, "bytes") == 0 || strcmp(type, "mask") == 0 ||
               strcmp(type, "mask_jump32") == 0) {
        strlcpy(out, value, size);
    } else {
        LOG_INFO(Loader, "Error applying Patch, unknown type: %s", type);
    }
    return true;
}

// The game's version, as its patches name it (AppVer)
void GetAppVersion(char* out, size_t size) {
    if (!psf_game_get_string("APP_VER", out, size, nullptr)) {
        strlcpy(out, "Unknown version", size);
    }
}

// A mask_jump32 or cave_code line's Value: hex bytes, and @Name for the rel32 to a cave_code
// line's code or a cave_ref line's place (label - (its place + 4)), into @out as they will be
// at @at; how many bytes, or -1 when a pair is not hex or a Name is not one put there. A
// Name runs over letters, digits and _, so one with more bytes after it ends with a ;
// (E8@pow;C3), which is skipped
long ParsePayload(const char* hex, u8* out, size_t size, uintptr_t at) {
    size_t count = 0;
    size_t i = 0;
    while (hex[i] && count < size) {
        if (hex[i] == '@') {
            size_t n = i + 1;
            while ((hex[n] >= 'A' && hex[n] <= 'Z') || (hex[n] >= 'a' && hex[n] <= 'z') ||
                   (hex[n] >= '0' && hex[n] <= '9') || hex[n] == '_') {
                ++n;
            }
            const uintptr_t label = FindCaveLabel(hex + i + 1, n - i - 1);
            if (label == 0 || count + 4 > size) {
                return -1;
            }
            const s32 rel =
                static_cast<s32>(static_cast<s64>(label) - static_cast<s64>(at + count + 4));
            memcpy(out + count, &rel, sizeof(rel));
            count += 4;
            i = hex[n] == ';' ? n + 1 : n;
            continue;
        }
        if (!hex[i + 1]) {
            return -1;
        }
        const char pair[3] = {hex[i], hex[i + 1], '\0'};
        char* end = nullptr;
        const unsigned long byte = strtoul(pair, &end, 16);
        if (end != pair + 2) {
            return -1;
        }
        out[count++] = static_cast<u8>(byte);
        i += 2;
    }
    return static_cast<long>(count);
}

} // Anonymous namespace

// One patch (a <Metadata>) of a patch file, for the executable and the version of the game
// it names; a mask is looked for whatever the version. @rate: the rate picked for it, 0 when
// none (common/patch_rate.h).
static void ApplyMetadata(const Common::Xml::Node& node, const char* app_version, unsigned rate) {
    const char* const current_patch_name = node.attribute("Name").value();
    const bool version_matches = strcmp(node.attribute("AppVer").value(), app_version) == 0;

    if (strcmp(node.attribute("AppElf").value(), g_eboot_name) != 0) {
        return;
    }

    const Common::Xml::Node patch_list = node.first_child();
    for (const Common::Xml::Node patch_line : patch_list.children()) {
        const char* const type = patch_line.attribute("Type").value();
        const bool is_mask = strcmp(type, "mask") == 0;
        const bool is_jump = strcmp(type, "mask_jump32") == 0;
        const bool is_halve = strcmp(type, "mask_halve") == 0;
        const bool is_gparam = strcmp(type, "gparam") == 0;
        const bool is_emevd = strcmp(type, "emevd") == 0;
        const bool is_param = strcmp(type, "param") == 0;
        const bool is_cave_code = strcmp(type, "cave_code") == 0;
        const bool is_cave_ref = strcmp(type, "cave_ref") == 0;
        // A rate line with an Offset is found by its pattern, as a mask line is: every version
        const bool is_rate_mask =
            patch_rate_is_line(type) && patch_line.attribute("Offset").value()[0] != '\0';
        if (!version_matches && !is_mask && !is_jump && !is_halve && !is_gparam && !is_emevd &&
            !is_param && !is_cave_code && !is_cave_ref &&
            !is_rate_mask) {
            continue;
        }
        // A line for some rates only (MinRate, MaxRate): for those, and never without a rate
        const char* const min_rate = patch_line.attribute("MinRate").value();
        const char* const max_rate = patch_line.attribute("MaxRate").value();
        if ((min_rate[0] || max_rate[0]) &&
            (rate == 0 || !patch_rate_in_range(min_rate, max_rate, rate))) {
            continue;
        }
        if (patch_rate_is_line(type)) {
            // The core's own kind of line: the value of a formula of the rate, written where
            // the line says (common/patch_rate.h)
            const char* const address = patch_line.attribute("Address").value();
            const char* const formula = patch_line.attribute("Value").value();
            const unsigned size =
                static_cast<unsigned>(strtoul(patch_line.attribute("Size").value(), nullptr, 10));
            double value = 0.0;
            char hex[64];
            if (rate == 0) {
                LOG_ERROR(Loader, "Patch %s: no rate picked for its line at %s, not applied",
                          current_patch_name, address);
            } else if (!patch_rate_eval(formula, static_cast<double>(rate), &value) ||
                       !patch_rate_hex(type, size, value, hex, sizeof(hex))) {
                LOG_ERROR(Loader, "Patch %s: its formula %s at %s gives no %s at %u, not applied",
                          current_patch_name, formula, address, type, rate);
            } else {
                patchInfo patch{};
                patch.modNameStr = current_patch_name;
                patch.offsetStr = address;
                patch.valueStr = hex;
                patch.targetStr = "";
                patch.sizeStr = "";
                patch.patchMask = PatchMask::None;
                if (is_rate_mask) {
                    // Address is then the pattern, Offset where the value goes from its start
                    patch.patchMask = PatchMask::Mask;
                    patch.maskOffset = static_cast<int>(
                        strtol(patch_line.attribute("Offset").value(), nullptr, 10));
                }
                PatchMemory(patch);
            }
            continue;
        }

        if (is_cave_code) {
            // The core's own kind of line: code put past the end of the game's code once, by
            // its Name, for mask_jump32 lines to call (@Name). Put there once: a second line of
            // the same Name (another entry's copy of it) uses the first's
            const char* const label = patch_line.attribute("Name").value();
            const char* const code = patch_line.attribute("Value").value();
            const size_t label_length = strlen(label);
            if (label_length != 0 && FindCaveLabel(label, label_length) != 0) {
                continue;
            }
            u8 bytes[1024];
            const long length = ParsePayload(code, bytes, sizeof(bytes), 0);
            uintptr_t at = 0;
            if (label_length == 0 || label_length >= sizeof(cave_labels[0].name) ||
                cave_label_count == CaveLabelsMax || length <= 0) {
                LOG_ERROR(Loader, "Patch %s: its cave_code line %s is not one, not applied",
                          current_patch_name, label);
            } else if ((at = TakeCaveRoom(static_cast<uintptr_t>(length))) == 0) {
                LOG_ERROR(Loader, "Patch %s: no room left past the game's code for %s",
                          current_patch_name, label);
            } else {
                // Again for where it is, for any @Name in it of code put there before it
                ParsePayload(code, bytes, sizeof(bytes), at);
                memcpy(reinterpret_cast<void*>(at), bytes, static_cast<size_t>(length));
                strlcpy(cave_labels[cave_label_count].name, label,
                        sizeof(cave_labels[0].name));
                cave_labels[cave_label_count].address = at;
                cave_label_count++;
            }
            continue;
        }

        if (is_cave_ref) {
            // The core's own kind of line: a place in the game (a global it reads, say) by its
            // Name, for mask_jump32 and cave_code lines to reach as @Name (a rel32 to it, as an
            // instruction's [rip+rel32]) wherever this version of the game has it. Address is
            // the pattern of an instruction of the game that reaches it rip-relative, Offset
            // where its rel32 is from the pattern's start, Tail the bytes of the instruction
            // after the rel32 (an immediate; 0 when empty). Put first in a patch: a line using
            // @Name before it, or where the pattern is not found, is not applied.
            const char* const label = patch_line.attribute("Name").value();
            const char* const pattern = patch_line.attribute("Address").value();
            const char* const offset = patch_line.attribute("Offset").value();
            const size_t label_length = strlen(label);
            if (label_length != 0 && FindCaveLabel(label, label_length) != 0) {
                continue;
            }
            const uintptr_t found = offset[0] ? PatternScan(pattern) : 0;
            if (label_length == 0 || label_length >= sizeof(cave_labels[0].name) ||
                cave_label_count == CaveLabelsMax || !offset[0]) {
                LOG_ERROR(Loader, "Patch %s: its cave_ref line %s is not one, not applied",
                          current_patch_name, label);
            } else if (found == 0) {
                LOG_ERROR(Loader, "Patch %s: the pattern of %s is not in the game, not applied: %s",
                          current_patch_name, label, pattern);
            } else {
                const uintptr_t at = found + static_cast<uintptr_t>(strtoul(offset, nullptr, 0));
                const uintptr_t tail =
                    static_cast<uintptr_t>(strtoul(patch_line.attribute("Tail").value(), nullptr, 0));
                s32 rel;
                memcpy(&rel, reinterpret_cast<const void*>(at), sizeof(rel));
                strlcpy(cave_labels[cave_label_count].name, label, sizeof(cave_labels[0].name));
                cave_labels[cave_label_count].address =
                    static_cast<uintptr_t>(static_cast<s64>(at + 4 + tail) + rel);
                cave_label_count++;
            }
            continue;
        }

        if (is_emevd) {
            // The core's own kind of line: the game's event scripts changed as the game reads
            // them (common/emevd_patch.h)
            const char* const op = patch_line.attribute("Op").value();
            if (strcmp(op, "frames_to_seconds") == 0) {
                emevd_frames_to_seconds_on = true;
            } else {
                LOG_ERROR(Loader, "Patch %s: its emevd line has no known Op (%s), not applied",
                          current_patch_name, op);
            }
            continue;
        }

        if (is_gparam) {
            // The core's own kind of line: a value of the game's graphics param files, changed
            // as the game reads them (common/gparam_patch.h)
            const char* const param = patch_line.attribute("Param").value();
            const char* const field = patch_line.attribute("Field").value();
            const char* const op = patch_line.attribute("Op").value();
            const char* const value = patch_line.attribute("Value").value();
            if (gparam_rule_count >= GPARAM_RULES_MAX) {
                LOG_ERROR(Loader, "Patch %s: more than %d gparam lines, %s %s not applied",
                          current_patch_name, GPARAM_RULES_MAX, param, field);
            } else if (!gparam_rule_parse(&gparam_rules[gparam_rule_count], param, field, op,
                                          value)) {
                LOG_ERROR(Loader, "Patch %s: its gparam line %s / %s %s %s is not one, not applied",
                          current_patch_name, param, field, op, value);
            } else {
                gparam_rule_count++;
            }
            continue;
        }

        if (is_param) {
            // The core's own kind of line: a field of every row of one of the game's params,
            // changed as the game reads its param files (common/param_patch.h)
            const char* const param = patch_line.attribute("Param").value();
            const char* const offset = patch_line.attribute("Offset").value();
            const char* const ftype = patch_line.attribute("FieldType").value();
            const char* const op = patch_line.attribute("Op").value();
            const char* const value = patch_line.attribute("Value").value();
            if (param_rule_count >= PARAM_RULES_MAX) {
                LOG_ERROR(Loader, "Patch %s: more than %d param lines, %s %s not applied",
                          current_patch_name, PARAM_RULES_MAX, param, offset);
            } else if (!param_rule_parse(&param_rules[param_rule_count], param, offset, ftype, op,
                                         value)) {
                LOG_ERROR(Loader, "Patch %s: its param line %s +%s %s %s %s is not one, not applied",
                          current_patch_name, param, offset, ftype, op, value);
            } else {
                param_rule_count++;
            }
            continue;
        }

        if (is_halve) {
            // The core's own kind of line: the decimal number of Size bytes at Offset from the
            // pattern is halved where it is (common/patch_halve.h), whatever it is by now
            const char* const pattern = patch_line.attribute("Address").value();
            const char* const offset = patch_line.attribute("Offset").value();
            const char* const size = patch_line.attribute("Size").value();
            const uintptr_t found = PatternScan(pattern);
            unsigned long before = 0;
            unsigned long after = 0;
            if (found == 0 || !offset[0] || !size[0]) {
                LOG_ERROR(Loader, "Patch %s: its pattern is not in the game, not applied: %s",
                          current_patch_name, pattern);
            } else if (patch_halve_decimal(
                           reinterpret_cast<unsigned char*>(found + strtol(offset, nullptr, 10)),
                           static_cast<size_t>(strtoul(size, nullptr, 10)), &before, &after)) {
                LOG_INFO(Loader, "Applied patch: %s, %llu halved to %llu", current_patch_name,
                         static_cast<unsigned long long>(before),
                         static_cast<unsigned long long>(after));
            } else {
                LOG_ERROR(Loader, "Patch %s: no number to halve where its pattern is, not applied",
                          current_patch_name);
            }
            continue;
        }

        const char* const address = patch_line.attribute("Address").value();
        const char* const value = patch_line.attribute("Value").value();
        const char* const mask_offset = patch_line.attribute("Offset").value();
        const char* target = "";
        const char* size = "";
        // The bytes to write, in hex: up to four digits for each byte of a UTF-16 value
        const size_t hex_size = strlen(value) * 8 + 32;
        char* const hex = static_cast<char*>(malloc(hex_size));
        if (!hex) {
            LOG_ERROR(Loader, "Patch %s: out of memory, not applied", current_patch_name);
            continue;
        }
        if (is_jump) {
            target = patch_line.attribute("Target").value();
            size = patch_line.attribute("Size").value();
            strlcpy(hex, value, hex_size);
        } else if (!ConvertValueToHex(type, value, hex, hex_size)) {
            LOG_ERROR(Loader,
                      "Patch %s: its value \"%s\" for \"%s\" is not a %s, not applied. If it "
                      "worked on earlier versions, it was in a format shadPS4 read wrongly, "
                      "and the patch should be fixed.",
                      current_patch_name, value, address, type);
            free(hex);
            continue;
        }

        const bool little_endian = strcmp(type, "bytes16") == 0 || strcmp(type, "bytes32") == 0 ||
                                   strcmp(type, "bytes64") == 0;
        PatchMask patch_mask = PatchMask::None;
        if (is_mask) {
            patch_mask = PatchMask::Mask;
        } else if (is_jump) {
            patch_mask = PatchMask::Mask_Jump32;
        }
        int mask_offset_value = 0;
        if ((is_mask || is_jump) && mask_offset[0]) {
            mask_offset_value = static_cast<int>(strtol(mask_offset, nullptr, 10));
        }

        patchInfo patch{};
        patch.modNameStr = current_patch_name;
        patch.offsetStr = address;
        patch.valueStr = hex;
        patch.targetStr = target;
        patch.sizeStr = size;
        patch.littleEndian = little_endian;
        patch.patchMask = patch_mask;
        patch.maskOffset = mask_offset_value;
        PatchMemory(patch);
        free(hex);
    }
}

static void ApplyPatchesFromXML(const char* path) {
    Common::Xml::Document doc;
    if (!doc.Load(path)) {
        LOG_ERROR(Loader, "Could not read or parse patch XML: %s", path);
        return;
    }
    char app_version[64];
    GetAppVersion(app_version, sizeof(app_version));
    for (const Common::Xml::Node node : doc.child("Patch").children()) {
        if (strcmp(node.name(), "Metadata") == 0 &&
            strcmp(node.attribute("isEnabled").value(), "true") == 0) {
            ApplyMetadata(node, app_version, 0);
        }
    }
}

namespace {

constexpr const char PatchPrefix[] = "src/resources/patches/";

using CatalogSources = Common::SmallVector<patch_catalog_source_t, 256>;

/// A patch file the core carries, filed under its repository: the folder it is in, named by a
/// string that lasts
void AddCatalogSource(void* ctx, const char* path, const u8* data, size_t size) {
    static constexpr const char* repositories[] = {"shadPS4", "GoldHEN", "ParaLLEl"};
    const char* const rest = path + sizeof(PatchPrefix) - 1;
    const char* const slash = strchr(rest, '/');
    if (!slash) {
        return;
    }
    const size_t length = static_cast<size_t>(slash - rest);
    for (const char* repository : repositories) {
        if (strlen(repository) == length && strncmp(rest, repository, length) == 0) {
            static_cast<CatalogSources*>(ctx)->push_back({repository, data, size});
            return;
        }
    }
}

} // Anonymous namespace

bool BuildCatalog(patch_catalog_t& cat, const char* serial) {
    CatalogSources sources;
    Common::ForEachEmbeddedResource(PatchPrefix, AddCatalogSource, &sources);
    return patch_catalog_build(&cat, sources.data(), sources.size(), serial) != 0;
}

void SetCatalogPatches(const char* serial, const uint32_t* on, const uint16_t* rates) {
    snprintf(catalog_serial, sizeof(catalog_serial), "%s", serial);
    memcpy(catalog_on, on, sizeof(catalog_on));
    memcpy(catalog_rates, rates, sizeof(catalog_rates));
}

// The patches switched on in the Patch Manager, from the repositories the core carries
static void ApplyCatalogPatches() {
    bool any = false;
    for (const uint32_t word : catalog_on) {
        any = any || word != 0;
    }
    if (!any || !catalog_serial[0]) {
        return;
    }
    char app_version[64];
    GetAppVersion(app_version, sizeof(app_version));
    // Large: kept off the stack
    static patch_catalog_t cat;
    if (!BuildCatalog(cat, catalog_serial)) {
        LOG_ERROR(Loader, "Out of memory reading the patches for %s", catalog_serial);
    }
    for (unsigned i = 0; i < cat.metadata_count; i++) {
        const int entry = cat.metadata[i].entry;
        if (entry < 0 || (catalog_on[entry / 32] & (1u << (entry % 32))) == 0) {
            continue;
        }
        LOG_INFO(Loader, "Patch Manager: %s (%s)", cat.entries[entry].name,
                 cat.entries[entry].repository);
        ApplyMetadata(Common::Xml::Node(cat.metadata[i].node), app_version, catalog_rates[entry]);
    }
    patch_catalog_free(&cat);
}

// Where the game keeps its graphics param files (FromSoftware's game:/param/drawparam)
static constexpr const char* GparamFolder = "/app0/param/drawparam";

static bool EndsWith(const std::string& name, const char* suffix) {
    const size_t n = strlen(suffix);
    if (name.size() < n) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (tolower(static_cast<unsigned char>(name[name.size() - n + i])) != suffix[i]) {
            return false;
        }
    }
    return true;
}

// The gparam lines applied to each of the game's graphics param files, once, before the game
// runs: the file layer then gives the game the changed files (MntPoints::Open)
static void PrepareGparams() {
    if (gparam_rule_count == 0) {
        return;
    }
    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    auto dir = mnt->OpenDir(GparamFolder);
    if (!dir) {
        LOG_ERROR(Loader, "gparam patches: the game has no %s, nothing changed", GparamFolder);
        return;
    }
    unsigned files = 0;
    unsigned values = 0;
    Core::FileSys::DirEntry entry;
    while (dir->Next(entry)) {
        if (entry.is_directory ||
            (!EndsWith(entry.name, ".gparam.dcx") && !EndsWith(entry.name, ".gparambnd.dcx"))) {
            continue;
        }
        char path[GPARAM_PATH_MAX];
        snprintf(path, sizeof(path), "%s/%s", GparamFolder, entry.name.c_str());
        const auto view = mnt->ReadFile(path);
        if (!view) {
            continue;
        }
        const auto bytes = view->Bytes();
        // The game's compressor packs tighter than the core's (Kraken far tighter): room by
        // the file's decompressed size
        const size_t cap = gparam_dcx_out_cap(bytes.data(), bytes.size());
        unsigned char* const out = static_cast<unsigned char*>(malloc(cap));
        size_t out_len = 0;
        const int changed = out ? gparam_patch_dcx(bytes.data(), bytes.size(), gparam_rules,
                                                   gparam_rule_count, out, cap, &out_len)
                                : -1;
        if (changed <= 0) {
            if (changed < 0) {
                LOG_ERROR(Loader, "gparam patches: %s could not be read, left as it is", path);
            }
            free(out);
            continue;
        }
        if (gparam_store_add(path, out, out_len)) {
            files++;
            values += static_cast<unsigned>(changed);
        }
    }
    LOG_INFO(Loader, "gparam patches: %u values changed in %u of the game's param files", values,
             files);
}

// Where the game keeps its event scripts (game:/event, the chalice dungeons' in folders of
// their own in it)
static constexpr const char* EventFolder = "/app0/event";

// The event scripts of @folder and of the folders in it (to @depth more levels) with their
// frame waits made waits in seconds; @files and @waits count what changed
static void PrepareEventFolder(const char* folder, int depth, unsigned* files, unsigned* waits) {
    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    auto dir = mnt->OpenDir(folder);
    if (!dir) {
        return;
    }
    Core::FileSys::DirEntry entry;
    while (dir->Next(entry)) {
        if (entry.name == "." || entry.name == "..") {
            continue;
        }
        char path[GPARAM_PATH_MAX];
        if (snprintf(path, sizeof(path), "%s/%s", folder, entry.name.c_str()) >=
            static_cast<int>(sizeof(path))) {
            continue;
        }
        if (entry.is_directory) {
            if (depth > 0) {
                PrepareEventFolder(path, depth - 1, files, waits);
            }
            continue;
        }
        if (!EndsWith(entry.name, ".emevd.dcx")) {
            continue;
        }
        const auto view = mnt->ReadFile(path);
        if (!view) {
            continue;
        }
        const auto bytes = view->Bytes();
        // The game's compressor packs tighter than the core's (Kraken far tighter): room by
        // the file's decompressed size
        const size_t cap = gparam_dcx_out_cap(bytes.data(), bytes.size());
        unsigned char* const out = static_cast<unsigned char*>(malloc(cap));
        size_t out_len = 0;
        const int changed =
            out ? gparam_patch_dcx_with(bytes.data(), bytes.size(), emevd_frames_to_seconds_cb,
                                        nullptr, out, cap, &out_len)
                : -1;
        if (changed <= 0) {
            if (changed < 0) {
                LOG_ERROR(Loader, "emevd patches: %s could not be read, left as it is", path);
            }
            free(out);
            continue;
        }
        if (gparam_store_add(path, out, out_len)) {
            (*files)++;
            *waits += static_cast<unsigned>(changed);
        }
    }
}

// The emevd line applied to each of the game's event scripts, once, before the game runs:
// the file layer then gives the game the changed files (MntPoints::Open), as for gparam
static void PrepareEvents() {
    if (!emevd_frames_to_seconds_on) {
        return;
    }
    unsigned files = 0;
    unsigned waits = 0;
    PrepareEventFolder(EventFolder, 1, &files, &waits);
    LOG_INFO(Loader, "emevd patches: %u frame waits made waits in seconds in %u event scripts",
             waits, files);
}

// Where the games keep their game params: Bloodborne's and Sekiro's gameparam.parambnd.dcx,
// Dark Souls III's encrypted regulation
static constexpr const char* ParamFolder = "/app0/param/gameparam";
static constexpr const char* RegulationFolder = "/app0/param/regulation";

static int ParamApplyCb(unsigned char* data, size_t len, void*) {
    return param_apply(data, len, param_rules, param_rule_count);
}

// One param file at @path with the param lines applied, kept for the file layer; @encrypted for
// Dark Souls III's regulation (AES, a DCX after a 16-byte IV, padded to whole blocks)
static unsigned PrepareParamFile(const char* path, bool encrypted) {
    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    const auto view = mnt->ReadFile(path);
    if (!view) {
        return 0;
    }
    const auto bytes = view->Bytes();
    const unsigned char* src = bytes.data();
    size_t src_len = bytes.size();
    unsigned char* plain = nullptr;
    if (encrypted) {
        if (src_len < 32 + 0x4c || (src_len - 16) % 16 != 0) {
            return 0;
        }
        plain = static_cast<unsigned char*>(malloc(src_len));
        if (!plain) {
            return 0;
        }
        memcpy(plain, src, src_len);
        param_regulation_decrypt(plain, src_len);
        // The DCX's own length: its header and its compressed size (big-endian, at 0x20)
        const unsigned char* dcx = plain + 16;
        const size_t dcx_len = 0x4c + ((static_cast<size_t>(dcx[0x20]) << 24) |
                                       (static_cast<size_t>(dcx[0x21]) << 16) |
                                       (static_cast<size_t>(dcx[0x22]) << 8) | dcx[0x23]);
        if (memcmp(dcx, "DCX\0", 4) != 0 || dcx_len > src_len - 16) {
            LOG_ERROR(Loader, "param patches: %s is not a regulation the core reads", path);
            free(plain);
            return 0;
        }
        src = dcx;
        src_len = dcx_len;
    }
    // The game's compressor packs tighter than the core's: room by the decompressed size
    const size_t cap = gparam_dcx_out_cap(src, src_len) + 32;
    unsigned char* const out = static_cast<unsigned char*>(malloc(cap));
    size_t out_len = 0;
    const int changed =
        out ? gparam_patch_dcx_with(src, src_len, ParamApplyCb, nullptr, out + (encrypted ? 16 : 0),
                                    cap - 32, &out_len)
            : -1;
    if (changed <= 0) {
        if (changed < 0) {
            LOG_ERROR(Loader, "param patches: %s could not be read, left as it is", path);
        }
        free(out);
        free(plain);
        return 0;
    }
    size_t file_len = out_len;
    if (encrypted) {
        // The IV as the game's, the DCX padded with zeros to whole blocks, encrypted again
        memcpy(out, plain, 16);
        const size_t padded = (out_len + 15) & ~static_cast<size_t>(15);
        memset(out + 16 + out_len, 0, padded - out_len);
        file_len = 16 + padded;
        param_regulation_encrypt(out, file_len);
    }
    free(plain);
    if (!gparam_store_add(path, out, file_len)) {
        return 0;
    }
    return static_cast<unsigned>(changed);
}

// The param lines applied to the game's param files, once, before the game runs: the file
// layer then gives the game the changed files (MntPoints::Open), as for gparam
static void PrepareParams() {
    if (param_rule_count == 0) {
        return;
    }
    unsigned values = 0;
    unsigned files = 0;
    char path[GPARAM_PATH_MAX];
    snprintf(path, sizeof(path), "%s/gameparam.parambnd.dcx", ParamFolder);
    unsigned n = PrepareParamFile(path, false);
    values += n;
    files += n > 0;
    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    if (auto dir = mnt->OpenDir(RegulationFolder)) {
        Core::FileSys::DirEntry entry;
        while (dir->Next(entry)) {
            if (entry.is_directory || !EndsWith(entry.name, ".regbnd.dcx.enc")) {
                continue;
            }
            snprintf(path, sizeof(path), "%s/%s", RegulationFolder, entry.name.c_str());
            n = PrepareParamFile(path, true);
            values += n;
            files += n > 0;
        }
    }
    LOG_INFO(Loader, "param patches: %u values changed in %u of the game's param files", values,
             files);
}

static void PreparePatchedFiles() {
    PrepareParams();
    PrepareGparams();
    PrepareEvents();
}

void OnGameLoaded() {
    cave_next = (g_eboot_cave_begin + 15) & ~static_cast<uintptr_t>(15);
    cave_label_count = 0;
    gparam_store_clear();
    gparam_rule_count = 0;
    param_rule_count = 0;
    emevd_frames_to_seconds_on = false;
    ApplyCatalogPatches();
    // Each repository in the patches folder, by its files.json
    const char* const patch_dir = Common::FS::GetUserPathUTF8(Common::FS::PathType::PatchesDir);
    RDIR* const dir = retro_opendir_include_hidden(patch_dir, true);
    if (!dir) {
        PreparePatchedFiles();
        return;
    }
    while (retro_readdir(dir)) {
        const char* const name = retro_dirent_get_name(dir);
        if (!retro_dirent_is_dir(dir, nullptr) || strcmp(name, ".") == 0 ||
            strcmp(name, "..") == 0) {
            continue;
        }
        char repo[PATH_MAX_LENGTH];
        char files_json[PATH_MAX_LENGTH];
        fill_pathname_join_special(repo, patch_dir, name, sizeof(repo));
        fill_pathname_join_special(files_json, repo, "files.json", sizeof(files_json));
        if (!path_is_valid(files_json) || path_is_directory(files_json)) {
            LOG_ERROR(Loader, "The folder '%s' does not contain the files.json file.", name);
            continue;
        }
        char patch_name[1024];
        if (!patch_index_find(files_json, g_game_serial, patch_name, sizeof(patch_name))) {
            continue;
        }
        char game_patch_file[PATH_MAX_LENGTH];
        fill_pathname_join_special(game_patch_file, repo, patch_name, sizeof(game_patch_file));
        if (path_is_valid(game_patch_file)) {
            ApplyPatchesFromXML(game_patch_file);
        }
    }
    retro_closedir(dir);
    PreparePatchedFiles();
}

void PatchMemory(const patchInfo& patch) {
    // Send a request to modify the process memory.
    void* cheat_address = nullptr;

    if (patch.patchMask == PatchMask::None) {
        const long offset = strtol(patch.offsetStr, nullptr, 16);
        if (patch.isOffset) {
            cheat_address = reinterpret_cast<void*>(g_eboot_address + offset);
        } else {
            cheat_address = reinterpret_cast<void*>(g_eboot_address + (offset - 0x400000));
        }
    }

    if (patch.patchMask == PatchMask::Mask) {
        // Not found (another patch has rewritten the bytes, or this version of the game does
        // not have them): nothing is written, where 0 + the offset was written to
        const uintptr_t found = PatternScan(patch.offsetStr);
        if (found == 0) {
            LOG_ERROR(Loader, "Patch %s: its pattern is not in the game, not applied: %s",
                      patch.modNameStr, patch.offsetStr);
            return;
        }
        cheat_address = reinterpret_cast<void*>(found + patch.maskOffset);
    }

    const size_t value_length = strlen(patch.valueStr);
    if (patch.patchMask == PatchMask::Mask_Jump32) {
        const int jump_size = static_cast<int>(strtol(patch.sizeStr, nullptr, 10));

        constexpr int MAX_PATTERN_LENGTH = 256;
        if (jump_size < 5) {
            LOG_ERROR(Loader, "Jump size must be at least 5 bytes");
            return;
        }
        if (jump_size > MAX_PATTERN_LENGTH) {
            LOG_ERROR(Loader, "Jump size must be no more than %d bytes.", MAX_PATTERN_LENGTH);
            return;
        }

        // Find the base address using "Address"
        const uintptr_t base_address = PatternScan(patch.offsetStr);
        if (base_address == 0) {
            LOG_ERROR(Loader, "PatternScan failed for mask_jump32 with pattern: %s",
                      patch.offsetStr);
            return;
        }
        const uintptr_t patch_address = base_address + patch.maskOffset;

        // Converts the Value attribute to a byte array (payload)
        // At most 4 bytes for each 2 characters (@N)
        const size_t payload_room = value_length * 2 + 4;
        u8* const payload = static_cast<u8*>(malloc(payload_room));
        if (!payload) {
            return;
        }
        // @Name: the rel32 to a cave_code line's code, worked out again below for where the
        // payload goes
        const long payload_size = ParsePayload(patch.valueStr, payload, payload_room, 0);
        if (payload_size < 0) {
            LOG_ERROR(Loader, "Patch %s: invalid byte, or code not put there, in Value: %s",
                      patch.modNameStr, patch.valueStr);
            free(payload);
            return;
        }

        // Where the code goes: "cave", the next room past the end of the code segment
        // (g_eboot_cave_begin), or where "Target" is found. Found before anything is written:
        // a target not found leaves the game's code as it is, not a run of NOPs
        uintptr_t jump_target = 0;
        if (strcmp(patch.targetStr, "cave") == 0) {
            jump_target = TakeCaveRoom(static_cast<uintptr_t>(payload_size) + 5);
            if (jump_target == 0) {
                LOG_ERROR(Loader, "Patch %s: no room left past the game's code, not applied",
                          patch.modNameStr);
                free(payload);
                return;
            }
        } else {
            jump_target = PatternScan(patch.targetStr);
            if (jump_target == 0) {
                LOG_ERROR(Loader, "PatternScan failed to Target with pattern: %s",
                          patch.targetStr);
                free(payload);
                return;
            }
        }

        ParsePayload(patch.valueStr, payload, payload_room, jump_target);

        // Fills the original region (jump_size bytes) with NOPs
        memset(reinterpret_cast<void*>(patch_address), 0x90, static_cast<size_t>(jump_size));

        // Calculates the end of the code cave (where the return jump will be inserted)
        const uintptr_t code_cave_end = jump_target + static_cast<uintptr_t>(payload_size);

        // Write the payload to the code cave, from jump_target
        memcpy(reinterpret_cast<void*>(jump_target), payload, static_cast<size_t>(payload_size));
        free(payload);

        // Inserts the initial jump in the original region to divert to the code cave
        u8 jump_instruction[5];
        jump_instruction[0] = 0xE9;
        const s32 rel_jump = static_cast<s32>(jump_target - patch_address - 5);
        memcpy(&jump_instruction[1], &rel_jump, sizeof(rel_jump));
        memcpy(reinterpret_cast<void*>(patch_address), jump_instruction, sizeof(jump_instruction));

        // Inserts jump back at the end of the code cave to resume execution after patching
        u8 jump_back[5];
        jump_back[0] = 0xE9;
        // Calculates the relative offset to return to the instruction immediately following the
        // overwritten region
        const s32 target_return =
            static_cast<s32>((patch_address + jump_size) - (code_cave_end + 5));
        memcpy(&jump_back[1], &target_return, sizeof(target_return));
        memcpy(reinterpret_cast<void*>(code_cave_end), jump_back, sizeof(jump_back));

        LOG_INFO(Loader,
                 "Applied Patch mask_jump32: %s, PatchAddress: 0x%" PRIxPTR
                 ", JumpTarget: 0x%" PRIxPTR ", "
                 "CodeCaveEnd: 0x%" PRIxPTR ", JumpSize: %d",
                 patch.modNameStr, patch_address, jump_target, code_cave_end, jump_size);
        return;
    }

    if (cheat_address == nullptr) {
        LOG_ERROR(Loader, "Failed to get address for patch %s", patch.modNameStr);
        return;
    }

    // The bytes, two hex digits each; a pair that is not hex writes 0, as strtol read it
    u8* const byte_patch = static_cast<u8*>(malloc(value_length / 2 + 1));
    if (!byte_patch) {
        return;
    }
    size_t count = 0;
    for (size_t i = 0; i + 1 < value_length + 1 && patch.valueStr[i]; i += 2) {
        const char pair[3] = {patch.valueStr[i], patch.valueStr[i + 1], '\0'};
        byte_patch[count++] = static_cast<u8>(strtol(pair, nullptr, 16));
    }
    if (patch.littleEndian) {
        for (size_t i = 0; i < count / 2; ++i) {
            const u8 byte = byte_patch[i];
            byte_patch[i] = byte_patch[count - 1 - i];
            byte_patch[count - 1 - i] = byte;
        }
    }

    memcpy(cheat_address, byte_patch, count);
    free(byte_patch);

    LOG_INFO(Loader, "Applied patch: %s, Offset: 0x%" PRIxPTR ", Value: %s", patch.modNameStr,
             reinterpret_cast<uintptr_t>(cheat_address), patch.valueStr);
}

uintptr_t PatternScan(const char* signature) {
    // The pattern's bytes, -1 where any will do: one at most for each character
    const size_t length = strlen(signature);
    s32* const pattern = static_cast<s32*>(malloc((length + 1) * sizeof(s32)));
    if (!pattern) {
        return 0;
    }
    size_t pattern_size = 0;
    for (const char* current = signature; current < signature + length; ++current) {
        if (*current == '?') {
            ++current;
            if (*current == '?') {
                ++current;
            }
            pattern[pattern_size++] = -1;
        } else {
            char* end = nullptr;
            pattern[pattern_size++] = static_cast<s32>(strtoul(current, &end, 16));
            current = end;
        }
    }

    const u8* const scan_bytes = reinterpret_cast<const u8*>(g_eboot_address);
    uintptr_t found = 0;
    for (u64 i = 0; pattern_size && i + pattern_size <= g_eboot_image_size && !found; ++i) {
        bool match = true;
        for (size_t j = 0; j < pattern_size; ++j) {
            if (pattern[j] != -1 && scan_bytes[i + j] != pattern[j]) {
                match = false;
                break;
            }
        }
        if (match) {
            found = reinterpret_cast<uintptr_t>(&scan_bytes[i]);
        }
    }
    free(pattern);
    return found;
}

} // namespace MemoryPatcher
