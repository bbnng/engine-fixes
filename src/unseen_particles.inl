// Engine Fixes and Tweaks for Vampire: The Masquerade - Bloodlines.
// Copyright (c) 2026 bigbannng. GPL-3.0-only with additional terms: see LICENSE and NOTICE.
// Rain, fire and other effects that fill a box of the map (func_particle with a brush). Once the
// client has started one, it moves every drop in every frame for as long as the map is loaded, also
// when the box is out of sight: the ten rain shafts in the sewers under downtown Los Angeles cost
// about 0.8 ms of every frame on the street above. The server stops sending an entity that cannot
// be seen from where the player is, and the client marks it dormant. Such a box is left standing
// still and goes on from there when it can be seen again.
#ifndef ENGINE_FIXES_UNSEEN_PARTICLES_INL
#define ENGINE_FIXES_UNSEEN_PARTICLES_INL
namespace unseen_particles {
constexpr int max_entities = 2048;
constexpr std::uint32_t box_effect = 15; // the emitter kind that fills a brush
// An effect with an end of its own gets the time to reach it, as without this fix.
constexpr DWORD wait_ms = 5000;
bool on = false;
unsigned long long skipped = 0;
struct Seen { const void* entity; DWORD since; };
Seen unseen[max_entities] = {};
void forget() { std::memset(unseen, 0, sizeof unseen); }

// `words` is the particle entity about to think. True: skip this frame's think.
bool skip(const std::uint32_t* words, DWORD now) {
    if (!on || !words[283] || words[264] != box_effect) return false;
    const auto index = words[17];
    if (index < 1 || index >= max_entities) return false;
    Seen& s = unseen[index];
    if (!reinterpret_cast<const unsigned char*>(words)[301]) { s.entity = nullptr; return false; }
    if (s.entity != words) { s.entity = words; s.since = now; return false; }
    if (now - s.since < wait_ms) return false;
    ++skipped;
    return true;
}
} // namespace unseen_particles
#endif
