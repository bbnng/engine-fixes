// Engine Fixes and Tweaks for Vampire: The Masquerade - Bloodlines.
// Copyright (c) 2026 bigbannng. GPL-3.0-only with additional terms: see LICENSE and NOTICE.
// Signs and other map parts fixed to a turning door (the "Blood Bank downstairs" sign in Santa
// Monica). The map gives such a part no origin of its own, so its pivot is the middle of the map,
// often thousands of units away. The client gets the part's origin and angles as separate numbers
// (the angles in steps of 0.044 degrees) and blends the origin along a straight line between two
// updates, not along the arc: at 1575 units that is an error of whole units, different every frame,
// and the part slides on its door. Its first update is not blended at all: an origin of exactly
// 0 0 0 counts as "just created".
// The client is not told what a part is fixed to. It shows in the numbers: a part that lies at
// 0 0 0 while its door is closed is at h - R(a)h when a door with hinge h has turned by a. Such a
// part is drawn at the place its door, as drawn in this frame, carries it to.
#ifndef ENGINE_FIXES_ATTACHED_PARTS_INL
#define ENGINE_FIXES_ATTACHED_PARTS_INL
// Needs <cmath>, <cstdint>, <cstring> and <windows.h> (this file is included inside a namespace).
namespace attached_parts {
// C_BaseEntity::Interpolate, SetAbsOrigin, SetAbsAngles (client.dll).
using Interpolate = char (__thiscall*)(void*);
using SetVector = unsigned (__thiscall*)(void*, const float*);
constexpr unsigned interpolate_rva = 0xa08f0, set_origin_rva = 0xa2030, set_angles_rva = 0xa2100, entity_list_rva = 0x2b8e98;
constexpr int max_entities = 2048, brush_model = 1;
constexpr float far_pivot = 64.0f;
Interpolate original = nullptr;
SetVector set_origin = nullptr, set_angles = nullptr;
std::uintptr_t client_module = 0;
unsigned long long placed = 0, searches = 0;

struct Sample { float time, origin[3], angles[3]; };
static_assert(sizeof(Sample) == 28, "the game's record of one update");
struct Entity { const unsigned char* at; }; // a client entity, read in place
int index_of(Entity e) { return *reinterpret_cast<const int*>(e.at + 68); }
bool dormant(Entity e) { return e.at[301] != 0; }
const float* shown_origin(Entity e) { return reinterpret_cast<const float*>(e.at + 596); }
const float* shown_angles(Entity e) { return reinterpret_cast<const float*>(e.at + 608); }
const Sample* newest(Entity e) {
    const auto list = *reinterpret_cast<const Sample* const*>(e.at + 304);
    return list && *reinterpret_cast<const int*>(e.at + 316) > 0 ? list : nullptr;
}
// The entity's model if it is a part of the map ("*115"), else null.
const unsigned char* map_part(Entity e) {
    const auto model = *reinterpret_cast<const unsigned char* const*>(e.at + 64);
    return model && *reinterpret_cast<const int*>(model + 136) == brush_model && model[0] == '*' ? model : nullptr;
}

struct Entry { unsigned char* entity; unsigned serial; };
bool entry(int index, Entry& out) {
    const auto list = *reinterpret_cast<const std::uint32_t* const*>(client_module + entity_list_rva);
    if (!list || index < 1 || index >= max_entities) return false;
    out.entity = reinterpret_cast<unsigned char*>(static_cast<std::uintptr_t>(list[index * 3 + 1]));
    out.serial = list[index * 3 + 2];
    return out.entity != nullptr;
}

struct Link { const void* part; float searched; int door; const void* door_entity; unsigned door_serial; };
Link links[max_entities] = {};
void forget() { std::memset(links, 0, sizeof links); }
bool on = true, installed = false;

// Where a point fixed to a door is after the door turned: the game's AngleMatrix (pitch, yaw, roll).
void turn(const float* angles, const float* v, float* out) {
    constexpr double degree = 3.14159265358979323846 / 180.0;
    const double sp = std::sin(angles[0] * degree), cp = std::cos(angles[0] * degree);
    const double sy = std::sin(angles[1] * degree), cy = std::cos(angles[1] * degree);
    const double sr = std::sin(angles[2] * degree), cr = std::cos(angles[2] * degree);
    out[0] = static_cast<float>(cp * cy * v[0] + (sr * sp * cy - cr * sy) * v[1] + (cr * sp * cy + sr * sy) * v[2]);
    out[1] = static_cast<float>(cp * sy * v[0] + (sr * sp * sy + cr * cy) * v[1] + (cr * sp * sy - sr * cy) * v[2]);
    out[2] = static_cast<float>(-sp * v[0] + sr * cp * v[1] + cr * cp * v[2]);
}
// The origin of a part that lies at 0 0 0 while the door with this hinge is closed.
void carried(const float* hinge, const float* angles, float* out) {
    float turned[3];
    turn(angles, hinge, turned);
    for (int i = 0; i < 3; ++i) out[i] = hinge[i] - turned[i];
}
float length(const float* v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }
bool same_angles(const float* a, const float* b) {
    for (int i = 0; i < 3; ++i) if (!(std::fabs(std::remainder(a[i] - b[i], 360.0f)) <= 0.1f)) return false;
    return true;
}
// One step of the networked angle (360/8192 degrees) at the hinge's distance, and a little.
float allowed(const float* hinge) { return 0.0009f * length(hinge) + 0.1f; }
// How far the part is from where this door would carry it, or -1 if they do not belong together.
float mismatch(const Sample& part, const Sample& door) {
    if (!same_angles(part.angles, door.angles)) return -1.0f;
    float want[3];
    carried(door.origin, door.angles, want);
    const float d[3] = {part.origin[0] - want[0], part.origin[1] - want[1], part.origin[2] - want[2]};
    const float off = length(d);
    return off <= allowed(door.origin) ? off : -1.0f; // also refuses anything that is not a number
}

// The door that carries this part, from the newest update of both. False: none.
bool find_door(int part_index, const Sample& part, Link& link) {
    ++searches;
    float best = -1.0f;
    for (int i = 1; i < max_entities; ++i) {
        Entry e;
        if (i == part_index || !entry(i, e) || !map_part({e.entity}) || dormant({e.entity})) continue;
        const Sample* s = newest({e.entity});
        if (!s || s->time != part.time) continue;
        // The turn must have moved the part much further than the allowed error.
        if (!(length(part.origin) > 4.0f * allowed(s->origin))) continue;
        const float off = mismatch(part, *s);
        if (off < 0.0f || (best >= 0.0f && off >= best)) continue;
        best = off;
        link.door = i; link.door_entity = e.entity; link.door_serial = e.serial;
    }
    return best >= 0.0f;
}

// After the game placed this entity for the frame. Returns true if it was put on its door.
bool place(void* self) {
    const Entity part{static_cast<const unsigned char*>(self)};
    const unsigned char* model = map_part(part);
    if (!model) return false;
    const int index = index_of(part);
    const Sample* now = newest(part);
    if (index < 1 || index >= max_entities || !now || dormant(part)) return false;
    // Only a part whose own pivot is far away from it; a door turns about its hinge.
    const auto mins = reinterpret_cast<const float*>(model + 144), maxs = reinterpret_cast<const float*>(model + 156);
    const float middle[3] = {(mins[0] + maxs[0]) * 0.5f, (mins[1] + maxs[1]) * 0.5f, (mins[2] + maxs[2]) * 0.5f};
    if (!(length(middle) > far_pivot)) return false;
    Link& link = links[index];
    if (link.part != self) { link = {}; link.part = self; }
    Entry door = {};
    if (link.door) {
        const Sample* s = nullptr;
        const bool there = entry(link.door, door) && door.entity == link.door_entity && door.serial == link.door_serial &&
                           map_part({door.entity}) && !dormant({door.entity}) && (s = newest({door.entity})) != nullptr;
        if (!there || (s->time == now->time && mismatch(*now, *s) < 0.0f)) link.door = 0;
    }
    if (!link.door) {
        const float closed[3] = {};
        if (link.searched == now->time || same_angles(now->angles, closed)) return false;
        link.searched = now->time;
        if (!find_door(index, *now, link) || !entry(link.door, door)) { link.door = 0; return false; }
    }
    // The door may come after the part in this frame's list: place it now (doing it twice is harmless).
    original(door.entity);
    const float angles[3] = {shown_angles({door.entity})[0], shown_angles({door.entity})[1], shown_angles({door.entity})[2]};
    float origin[3];
    carried(shown_origin({door.entity}), angles, origin);
    set_origin(self, origin);
    set_angles(self, angles);
    ++placed;
    return true;
}
bool guarded_place(void* self) {
    __try { return place(self); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
char __fastcall interpolate(void* self, void*) {
    const char result = original(self);
    if (!on) return result;
    const bool first = !placed;
    if (guarded_place(self) && first) host->log("Attached parts: a sign or other part now follows its door.");
    return result;
}

// Called when the window's fixes start, again after an engine restart (client.dll may be a new one).
void install() {
    forget();
    on = enabled("attached_parts", "1");
    if (!on) return;
    const auto module = GetModuleHandleW(L"client.dll");
    if (!module || !supported(module)) { host->log("Attached parts: off, unknown client.dll build."); return; }
    const auto base = reinterpret_cast<std::uintptr_t>(module);
    const unsigned char origin_code[] = {0x53, 0x56, 0x57, 0x8b, 0xf1, 0xe8}, angles_code[] = {0x83, 0xec, 0x60, 0x53, 0x55, 0x56, 0x57, 0x8b, 0xf1, 0xe8};
    if (std::memcmp(reinterpret_cast<const void*>(base + set_origin_rva), origin_code, sizeof origin_code) ||
        std::memcmp(reinterpret_cast<const void*>(base + set_angles_rva), angles_code, sizeof angles_code)) {
        host->log("Attached parts: off, client.dll's code differs.");
        return;
    }
    client_module = base;
    set_origin = reinterpret_cast<SetVector>(base + set_origin_rva);
    set_angles = reinterpret_cast<SetVector>(base + set_angles_rva);
    const unsigned char expected[] = {0x83, 0xec, 0x3c, 0x56, 0x57};
    void* trampoline = nullptr;
    if (host->hook_function(host->context, reinterpret_cast<void*>(base + interpolate_rva), expected, sizeof expected,
                            reinterpret_cast<void*>(&interpolate), &trampoline) != BLSE_HOOK_OK) {
        host->log("Attached parts: off, byte check or hook conflict.");
        return;
    }
    original = reinterpret_cast<Interpolate>(trampoline);
    installed = true;
    host->log("Attached parts: signs and other parts on turning doors move with them.");
}
} // namespace attached_parts
#endif
