// Engine Fixes and Tweaks for Vampire: The Masquerade - Bloodlines.
// Copyright (c) 2026 bigbannng. GPL-3.0-only with additional terms: see LICENSE and NOTICE.
// GiltUI's "mcm.changed" message: "mod\0section\0key\0value". Any mod can send one, so nothing is
// read past `size`; the last field may come without its zero, and later fields may be missing.
#pragma once
#include <windows.h>
#include <cstddef>
#include <cstring>

namespace mcm_message {
struct Change { char mod[64] = {}, section[64] = {}, key[64] = {}, value[64] = {}; };

inline bool read(const void* payload, std::size_t size, Change& out) {
    out = {};
    if (!payload || !size) return false;
    const char* at = static_cast<const char*>(payload);
    const char* const end = at + size;
    char* const fields[] = {out.mod, out.section, out.key, out.value};
    for (char* field : fields) {
        if (at >= end) break;
        const std::size_t length = strnlen(at, static_cast<std::size_t>(end - at));
        std::memcpy(field, at, length < 63 ? length : 63);
        at += length + 1;
    }
    return out.mod[0] != 0;
}

// Settings that are only read when the game starts.
inline bool needs_restart(const char* section, const char* key) {
    if (!_stricmp(section, "Startup") || !_stricmp(key, "loading_trace") || !_stricmp(key, "restore_trace")) return true;
    if (_stricmp(section, "Performance")) return false;
    for (const char* live : {"pause_unseen_particles", "npc_anim_time_fix"}) if (!_stricmp(key, live)) return false;
    return true;
}
} // namespace mcm_message
