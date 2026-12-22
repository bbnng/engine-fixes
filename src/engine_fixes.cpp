// Engine Fixes and Tweaks for Vampire: The Masquerade - Bloodlines.
// Copyright (c) 2026 bigbannng. GPL-3.0-only with additional terms: see LICENSE and NOTICE.
// Engine Fixes for Vampire: The Masquerade - Bloodlines (BLSE plugin).
// Code-level bug fixes plus optional smoothing tweaks. Every hook is gated by the game build (BLSE's
// build profile for vampire.dll; for client.dll its hash, or since 1.0.1 the same build edited in
// place by a newer Unofficial Patch) and by whole-instruction byte checks, so an unknown or already
// patched game leaves the affected fix off and logs why.
#include "blse_api.h"
#include <windows.h>
#include <bcrypt.h>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <intrin.h>
#include <new>
#include <string>
#include <unordered_map>
#include <vector>
#include "model_name_cache.h"
#include "moved_code.h"
#include "build_check.h"
#include "code_check.h"
#pragma comment(lib, "bcrypt.lib")

BLSE_PLUGIN_INFO("engine_fixes", "1.5", "Engine Fixes and Tweaks", "Engine and game-code bug fixes for Bloodlines, faster startup and loading, plus optional tweaks", "0.6.1", nullptr);

namespace {
const BLSE_HostAPI* host;
const char* const server_profile = "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd";

// --- settings ---
// Settings live in themed INI sections. A key is looked up in every section (names are unique),
// then in the old [Fixes] section of pre-1.0 INIs, and is never written back: a missing key uses
// its default, so the INI only holds what the user sees and changes.
const char* const setting_sections[] = {"Fixes", "Performance", "Tweaks", "EyeGlances", "Startup", "Effects", "Eyes", "NPCAnimation", "Feeding"};
bool read_setting(const char* key, char* out, size_t capacity) {
    for (const char* section : setting_sections) {
        size_t size = 0;
        if (host->ini_get(host->context, "engine_fixes", section, key, out, capacity, &size) && size < capacity) return true;
    }
    return false;
}
float setting_number(const char* key, const char* fallback, float low, float high) {
    char setting[32] = {};
    if (!read_setting(key, setting, sizeof(setting))) strcpy_s(setting, fallback);
    char* end = nullptr;
    const double value = std::strtod(setting, &end);
    if (end == setting || !std::isfinite(value) || value < low || value > high) return static_cast<float>(std::strtod(fallback, nullptr));
    return static_cast<float>(value);
}
bool enabled(const char* key, const char* fallback = "1") {
    char setting[16] = {};
    if (!read_setting(key, setting, sizeof(setting))) setting[0] = fallback[0];
    return setting[0] != '0';
}
bool server_profile_supported() {
    return host->build_profile && !std::strcmp(host->build_profile, server_profile);
}
// Memory Expansion's process split ([Split] enabled = 1): the world (vampire.dll) runs in a second
// Vampire.exe with no window and the game window (client.dll) in the first; BLSE loads this plugin in
// both. The world's process gets the vampire.dll fixes, the window's process the client.dll ones.
// BLSE_SPLIT_NONE (single player, or a BLSE without the split link): everything, as before.
int split_role() { return BLSE_HOST_HAS(host, split_role) && host->split_role ? host->split_role(host->context) : BLSE_SPLIT_NONE; }
bool split_screen_only() {
    return split_role() == BLSE_SPLIT_SCREEN && BLSE_HOST_HAS(host, split_linked) && host->split_linked &&
           host->split_linked(host->context);
}

// --- build check for client.dll (BLSE's profile covers vampire.dll) ---
// client.dll is the analyzed file (by hash; Unofficial Patch 12.0's is known too), or (1.0.1) the
// same build that a newer Unofficial Patch edited in place: the same link time and sections, and at
// most a tenth of its 4 KB blocks changed. Every client fix still checks the bytes it hooks or calls
// before using them, so a fix whose code a patch changed stays off and logs why. A change deeper
// inside a function is not detected. The result is cached: several fixes ask, and reading 3.4 MB
// each time slowed the first frame.
#include "client_blocks.inc"
const unsigned char client_sha256[32] = { // the analyzed client.dll
    0xe8,0x8b,0xea,0xe0,0xdd,0x03,0xaf,0x06,0x49,0x3c,0x71,0xc5,0xe8,0xd8,0x7a,0x69,
    0x93,0xb5,0x4e,0x59,0x0c,0xb6,0xad,0x37,0xcd,0x35,0x13,0xc5,0x88,0x58,0x28,0x70};
const unsigned char client_up12_sha256[32] = { // Unofficial Patch 12.0: 28 bytes changed, none used here
    0x9c,0xe1,0xa5,0x9f,0xd3,0xf5,0x17,0x5a,0x15,0x5c,0x52,0x76,0xcb,0x6d,0x09,0x2e,
    0x25,0xa0,0x09,0x83,0x55,0x85,0xa3,0x71,0xf9,0x3b,0x92,0x3d,0xfc,0x13,0x4f,0x01};
const std::uint32_t client_timestamp = 0x41afaf63;
// As in the PE section table: name, VirtualSize, VirtualAddress, SizeOfRawData, PointerToRawData.
struct ClientSection { char name[8]; std::uint32_t size, address, raw_size, raw_offset; };
const ClientSection client_sections[] = {{".text", 0x1e1bed, 0x1000, 0x1e2000, 0x1000},
                                         {".rdata", 0x8a1ed, 0x1e3000, 0x8b000, 0x1e3000},
                                         {".data", 0x414984, 0x26e000, 0x71000, 0x26e000},
                                         {".reloc", 0x654f2, 0x683000, 0x66000, 0x2df000}};
const std::size_t client_block_size = 4096;

std::uint32_t le32(const unsigned char* p) {
    return static_cast<std::uint32_t>(p[0] | p[1] << 8 | p[2] << 16) | static_cast<std::uint32_t>(p[3]) << 24;
}
// True if the file's headers are the analyzed client.dll's: the same link time and exactly the same
// sections (a copy-protected or rebuilt client.dll differs here).
bool same_client_layout(const unsigned char* head, std::size_t size) {
    if (size < 0x40 || head[0] != 'M' || head[1] != 'Z') return false;
    const std::size_t pe = le32(head + 0x3c);
    if (pe > size || size - pe < 24 || std::memcmp(head + pe, "PE\0\0", 4) != 0 || head[pe + 4] != 0x4c || head[pe + 5] != 0x01) return false;
    const std::size_t count = static_cast<std::size_t>(head[pe + 6] | head[pe + 7] << 8);
    const std::size_t optional = static_cast<std::size_t>(head[pe + 20] | head[pe + 21] << 8);
    const std::size_t table = pe + 24 + optional;
    if (le32(head + pe + 8) != client_timestamp || count != _countof(client_sections) || table > size || (size - table) / 40 < count) return false;
    for (std::size_t i = 0; i < count; ++i) {
        const unsigned char* h = head + table + 40 * i;
        const ClientSection& s = client_sections[i];
        if (std::memcmp(h, s.name, 8) != 0 || le32(h + 8) != s.size || le32(h + 12) != s.address || le32(h + 16) != s.raw_size ||
            le32(h + 20) != s.raw_offset) return false;
    }
    return true;
}
// Reads the module's file once: its SHA-256, its first 4 KB and the hash of each 4 KB block (the
// first four bytes of the block's SHA-256, as tools\Get-ClientBlocks.ps1 writes them).
bool read_client(const wchar_t* path, unsigned char (&digest)[32], std::vector<unsigned char>& head, std::vector<std::uint32_t>& blocks) {
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE whole = nullptr;
    bool ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0;
    if (ok) ok = BCryptCreateHash(alg, &whole, nullptr, 0, nullptr, 0, 0) >= 0;
    unsigned char block[client_block_size];
    while (ok) {
        DWORD got = 0; // a block is read whole unless the file ends
        while (ok && got < sizeof(block)) {
            DWORD part = 0;
            if (!ReadFile(file, block + got, static_cast<DWORD>(sizeof(block) - got), &part, nullptr)) ok = false;
            else if (!part) break;
            got += part;
        }
        if (!ok || !got) break;
        if (head.empty()) head.assign(block, block + got);
        ok = BCryptHashData(whole, block, got, 0) >= 0;
        BCRYPT_HASH_HANDLE one = nullptr;
        unsigned char part_digest[32];
        if (ok) ok = BCryptCreateHash(alg, &one, nullptr, 0, nullptr, 0, 0) >= 0 && BCryptHashData(one, block, got, 0) >= 0 &&
                     BCryptFinishHash(one, part_digest, sizeof(part_digest), 0) >= 0;
        if (one) BCryptDestroyHash(one);
        if (ok) blocks.push_back(le32(part_digest));
    }
    if (ok) ok = BCryptFinishHash(whole, digest, sizeof(digest), 0) >= 0;
    if (whole) BCryptDestroyHash(whole);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    CloseHandle(file);
    return ok;
}
void client_log(const char* message) { if (host) host->log(message); }
bool check_client_file(const wchar_t* path) {
    unsigned char digest[32] = {};
    std::vector<unsigned char> head;
    std::vector<std::uint32_t> blocks;
    if (!read_client(path, digest, head, blocks)) { client_log("client.dll could not be read: the client fixes stay off."); return false; }
    if (!std::memcmp(digest, client_sha256, 32) || !std::memcmp(digest, client_up12_sha256, 32)) return true;
    if (!same_client_layout(head.data(), head.size())) {
        client_log("client.dll is not the analyzed build: the client fixes stay off.");
        return false;
    }
    const std::size_t total = _countof(client_blocks);
    std::size_t changed = 0;
    for (std::size_t i = 0; i < (blocks.size() > total ? blocks.size() : total); ++i)
        if (i >= total || i >= blocks.size() || blocks[i] != client_blocks[i]) ++changed;
    char message[200];
    if (changed > total / 10) {
        sprintf_s(message, "client.dll has the analyzed build's layout, but %u of its %u blocks of 4 KB differ: "
                  "too much for a patch that edits it in place, so the client fixes stay off.",
                  static_cast<unsigned>(changed), static_cast<unsigned>(total));
        client_log(message);
        return false;
    }
    sprintf_s(message, "client.dll: the analyzed build, edited in place by a patch (%u of %u blocks of 4 KB differ); "
              "each client fix checks its code before patching.", static_cast<unsigned>(changed), static_cast<unsigned>(total));
    client_log(message);
    return true;
}
bool check_client(HMODULE module) {
    wchar_t path[MAX_PATH];
    const DWORD length = GetModuleFileNameW(module, path, MAX_PATH);
    if (!length || length >= MAX_PATH) { client_log("client.dll could not be found: the client fixes stay off."); return false; }
    return check_client_file(path);
}
HMODULE checked_module = nullptr;
bool checked_result = false;
bool supported(HMODULE module) {
    if (!module) return false;
    if (module != checked_module) { checked_result = check_client(module); checked_module = module; }
    return checked_result;
}

#include "restart_startup.inl"

std::uintptr_t server_base;
std::uintptr_t client;

// --- NPC idle pool: NPCs must not pick the player's pc_idles animations ---
using CollectSequences = int (__cdecl*)(const void*, int, int*, int*, int, int, int, int);
CollectSequences original_collect;
bool live_npc_idle_pool = true;
bool npc_idle_pool_installed = false;
bool exclude_player_idle(const void* model, int activity, int is_npc) {
    if (!model || !(is_npc & 0xff) || activity != 1) return false;
    const auto words = static_cast<const std::uint32_t*>(model);
    if (words[0] != 0x54534449 || words[1] != 2531 || words[68] != 1 || words[101] != 0) return false;
    const auto name = static_cast<const char*>(model) + 12;
    const char male[] = "character/shared/male/pc_idles.mdl";
    const char female[] = "character/shared/female/pc_idles.mdl";
    return (words[2] == 0x05bbf60e && !std::memcmp(name, male, sizeof(male))) ||
           (words[2] == 0x716e5125 && !std::memcmp(name, female, sizeof(female)));
}
int __cdecl collect_npc_sequences(const void* model, int activity, int* sequences, int* weights,
                                  int offset, int is_player, int is_npc, int skill) {
    if (live_npc_idle_pool && exclude_player_idle(model, activity, is_npc)) return 0;
    return original_collect(model, activity, sequences, weights, offset, is_player, is_npc, skill);
}
void install_npc_idle_pool() {
    if (npc_idle_pool_installed) return;
    if (!server_profile_supported()) { host->log("NPC idle pool fix disabled: unsupported server profile."); return; }
    const auto module = GetModuleHandleW(L"vampire.dll");
    if (!module) return;
    const unsigned char expected[] = {0x51,0x8b,0x44,0x24,0x0c,0x56};
    void* trampoline = nullptr;
    if (host->hook_function(host->context, reinterpret_cast<unsigned char*>(module) + 0x427df0,
            expected, sizeof(expected), reinterpret_cast<void*>(collect_npc_sequences), &trampoline) != BLSE_HOOK_OK) {
        host->log("NPC idle pool fix disabled: byte check or hook conflict."); return;
    }
    original_collect = reinterpret_cast<CollectSequences>(trampoline);
    npc_idle_pool_installed = true;
    host->log("NPC idle pool fix enabled.");
}

// --- Same-tick walk phase: walk -> idle -> walk within one simulation tick keeps the walk phase ---
// vampire.dll 0x10272490 (SetActivityAndSequence) is only called for NPCs; it reads the same NPC
// fields itself, so the offsets below stay inside the object.
using SetActivitySequence = int (__thiscall*)(void*, int, int, int, int);
SetActivitySequence original_activity_sequence;
bool live_walk_phase = true;
bool walk_phase_installed = false;
struct WalkPhase {
    void* entity = nullptr;
    float time = 0, cycle = 0, event_check = 0;
    int activity = 0, sequence = -1, idle_sequence = -1;
    unsigned char finished = 0;
};
WalkPhase walk_phases[256];

int transition_at(void* self, int activity, int sequence, int translated, int weapon, float time) {
    auto words = static_cast<int*>(self);
    auto values = static_cast<float*>(self);
    auto bytes = static_cast<unsigned char*>(self);
    auto& slot = walk_phases[(reinterpret_cast<std::uintptr_t>(self) >> 4) % 256];
    const WalkPhase previous = slot;
    slot.entity = nullptr; // every unrelated transition invalidates the pending phase
    const int old_activity = words[1019];
    const bool allowed = words[5936] != 4 && words[5936] != 7; // not scripted / dead
    const bool returning = allowed && previous.entity == self && previous.time == time &&
        old_activity == 1 && activity == previous.activity && sequence == previous.sequence &&
        words[444] == previous.idle_sequence && std::isfinite(values[446]) &&
        values[446] >= 0.0f && values[446] < 1.0f && !bytes[1628];
    WalkPhase outgoing;
    const bool stopping = allowed && (old_activity == 9 || old_activity == 19) && activity == 1 &&
        std::isfinite(values[446]) && values[446] >= 0.0f && values[446] <= 1.0f;
    if (stopping) outgoing = {self, time, values[446], values[406], old_activity, words[444], sequence, bytes[1628]};
    const int result = original_activity_sequence(self, activity, sequence, translated, weapon);
    if (words[1019] == activity && words[444] == sequence) {
        if (returning) {
            // Same simulation time proves the temporary idle has not occupied a later simulated
            // frame. Internal animation maintenance can advance its cycle within this call chain
            // (captured: 0.0054); requiring zero would lose the phase.
            values[446] = previous.cycle;
            values[406] = previous.event_check; // avoid replaying already passed animation events
            bytes[1628] = previous.finished;
        } else if (stopping && values[446] == 0.0f && !bytes[1628]) {
            slot = outgoing;
        }
    }
    return result;
}
int __fastcall activity_sequence(void* self, void*, int activity, int sequence, int translated, int weapon) {
    if (!live_walk_phase) return original_activity_sequence(self, activity, sequence, translated, weapon);
    const auto globals = *reinterpret_cast<const unsigned char**>(server_base + 0x70b228);
    const float time = *reinterpret_cast<const float*>(globals + 12);
    return transition_at(self, activity, sequence, translated, weapon, time);
}
void install_walk_phase() {
    if (walk_phase_installed) return;
    if (!server_profile_supported()) { host->log("Walk phase fix disabled: unsupported server profile."); return; }
    const auto module = GetModuleHandleW(L"vampire.dll");
    if (!module) return;
    server_base = reinterpret_cast<std::uintptr_t>(module);
    const unsigned char expected[] = {0x8b,0x44,0x24,0x0c,0x83,0xec,0x0c};
    void* trampoline = nullptr;
    if (host->hook_function(host->context, reinterpret_cast<void*>(server_base + 0x272490), expected, sizeof(expected),
            reinterpret_cast<void*>(activity_sequence), &trampoline) != BLSE_HOOK_OK) {
        host->log("Walk phase fix disabled: byte check or hook conflict.");
        return;
    }
    original_activity_sequence = reinterpret_cast<SetActivitySequence>(trampoline);
    walk_phase_installed = true;
    host->log("Same-tick walk phase preservation enabled.");
}

// --- Idle sequence consistency: idle reselection must also update the ideal sequence ---
using ResetSequence = int (__thiscall*)(void*, int);
ResetSequence original_idle_reset;
bool live_idle_consistency = true;
bool idle_consistency_installed = false;
int __fastcall reset_idle_consistently(void* self, void*, int sequence) {
    if (!live_idle_consistency) return original_idle_reset(self, sequence);
    auto words = static_cast<int*>(self);
    const int old_ideal = words[5939];
    const bool idle = words[1019] == 1 && words[1020] == 1 && words[444] == old_ideal;
    const int result = original_idle_reset(self, sequence);
    // Only adopt the idle playback choice when nothing changed the AI intent in the call.
    if (idle && sequence >= 0 && words[444] == sequence && words[5939] == old_ideal &&
        words[1019] == 1 && words[1020] == 1) words[5939] = sequence;
    return result;
}
void install_idle_consistency() {
    if (idle_consistency_installed) return;
    if (!server_profile_supported()) { host->log("Idle sequence consistency fix disabled: unsupported server profile."); return; }
    const auto module = GetModuleHandleW(L"vampire.dll");
    if (!module) return;
    auto site = reinterpret_cast<unsigned char*>(module) + 0x26c635;
    const unsigned char expected[] = {0xe8,0x78,0x0a,0xda,0xff};
    if (std::memcmp(site, expected, sizeof(expected))) { host->log("Idle sequence consistency fix disabled: call bytes differ."); return; }
    void* target = nullptr;
    if (host->hook_call(host->context, site, reinterpret_cast<void*>(reset_idle_consistently), &target) != BLSE_HOOK_OK) {
        host->log("Idle sequence consistency fix disabled: hook refused."); return;
    }
    original_idle_reset = reinterpret_cast<ResetSequence>(target);
    idle_consistency_installed = true;
    host->log("Idle sequence consistency fix enabled.");
}

#include "pose_interpolation.inl"
#include "posture_blend.inl"
#include "npc_steering.inl"
#include "eye_glance.inl"
#include "feeding_fixes.inl"

// --- Client pose build (client.dll 0x100979b0): scope for NPC pose interpolation ---
using PoseBuild = int (__thiscall*)(void*, int, int, int);
PoseBuild original_pose_build;
int __fastcall pose_build(void* self, void*, int a, int b, int c) {
    PoseBlendScope pose_scope;
    begin_pose_blend(self, pose_scope);
    const int result = original_pose_build(self, a, b, c);
    end_pose_blend(pose_scope);
    return result;
}
bool verify_client_npc_class(const unsigned char* base) {
    __try {
        const auto get_class = base + 0x8e7e0;
        std::uint32_t cls = 0;
        std::memcpy(&cls, get_class + 1, 4);
        const char* name = get_class[0] == 0xb8 && get_class[5] == 0xc3 && cls ? *reinterpret_cast<const char* const*>(cls + 8) : nullptr;
        return name && !std::strcmp(name, "CAI_BaseNPCTroika") &&
               reinterpret_cast<const unsigned char* const*>(base + 0x22cfd4)[2] == get_class;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool pose_build_installed = false;
void install_pose_interpolation() {
    pose_interpolation_ms = setting_number("npc_pose_interpolation_ms", "100", 10.0f, 500.0f);
    if (pose_build_installed) {
        pose_interpolation = true;
        return;
    }
    const auto module = GetModuleHandleW(L"client.dll");
    const auto server = GetModuleHandleW(L"vampire.dll");
    if (!module || !supported(module) || !server_profile_supported() || !server) {
        host->log("NPC pose interpolation disabled: unsupported or unavailable game build.");
        return;
    }
    // Process split: NPCs are known by their client class (the world's entities are in the other process).
    // Checked first: CAI_BaseNPCTroika's GetClientClass (mov eax, offset ClientClass; ret) and the name.
    pose_client_side = split_screen_only();
    if (pose_client_side) {
        const auto base = reinterpret_cast<const unsigned char*>(module);
        if (!verify_client_npc_class(base)) {
            pose_client_side = false;
            host->log("NPC pose interpolation disabled: the client's NPC class differs (process split).");
            return;
        }
        pose_client = reinterpret_cast<std::uintptr_t>(module);
    }
    const unsigned char expected[] = {0xb8,0xe0,0x26,0x00,0x00};
    void* trampoline = nullptr;
    if (host->hook_function(host->context, reinterpret_cast<unsigned char*>(module) + 0x979b0,
            expected, sizeof(expected), reinterpret_cast<void*>(pose_build), &trampoline) != BLSE_HOOK_OK) {
        host->log("NPC pose interpolation disabled: byte check or hook conflict.");
        return;
    }
    original_pose_build = reinterpret_cast<PoseBuild>(trampoline);
    server_base = reinterpret_cast<std::uintptr_t>(server);
    pose_build_installed = true;
    pose_interpolation = true;
    host->log("NPC pose interpolation enabled.");
}

// --- Eye target blend clamp (client.dll 0x100c412f) ---
// The client blends the old and new eye target with alpha = (client time - stamp) * 10, which is
// about -0.8 on every target change, so the eyes first jump the wrong way for a frame. Entered
// right after alpha is computed in ST(0); clamps it to [0,1]. NaN passes through unchanged.
// Flags and EAX are preserved because the displaced FLD changes neither.
void* original_eye_blend;
unsigned char live_eye_blend = 1;
bool eye_blend_installed = false;
__declspec(naked) void eye_blend_clamp() {
    __asm {
        pushfd
        cmp byte ptr [live_eye_blend], 0
        je eye_bypass
        push eax
        fld1
        fcom st(1)
        fnstsw ax
        sahf
        jp eye_unordered
        jb eye_clamped
        fstp st(0)
        fldz
        fcom st(1)
        fnstsw ax
        sahf
        ja eye_clamped
    eye_unordered:
        fstp st(0)
        pop eax
        popfd
        jmp dword ptr [original_eye_blend]
    eye_clamped:
        fstp st(1)
        pop eax
        popfd
        jmp dword ptr [original_eye_blend]
    eye_bypass:
        popfd
        jmp dword ptr [original_eye_blend]
    }
}
bool install_eye_blend() {
    if (eye_blend_installed) return true;
    const auto module = GetModuleHandleW(L"client.dll");
    if (!module || !supported(module)) {
        host->log("Eye target interpolation fix disabled: unsupported or unavailable client.dll.");
        return false;
    }
    const auto base = reinterpret_cast<std::uintptr_t>(module);
    // 1.0.1: the constant the displaced instruction loads must still be 1.0f (a patch could change
    // the value without changing the instruction).
    if (*reinterpret_cast<const std::uint32_t*>(base + 0x1e34ec) != 0x3f800000u) {
        host->log("Eye target interpolation fix disabled: its constant differs.");
        return false;
    }
    // Displaced instruction: fld dword ptr [client + 0x1e34ec] (constant 1); operand relocated for ASLR.
    unsigned char expected[6] = {0xd9, 0x05};
    const auto operand = static_cast<std::uint32_t>(base + 0x1e34ec);
    std::memcpy(expected + 2, &operand, sizeof(operand));
    if (host->hook_function(host->context, reinterpret_cast<void*>(base + 0xc412f),
            expected, sizeof(expected), reinterpret_cast<void*>(eye_blend_clamp), &original_eye_blend) != BLSE_HOOK_OK) {
        host->log("Eye target interpolation fix disabled: byte check or hook conflict.");
        return false;
    }
    eye_blend_installed = true;
    host->log("Eye target interpolation fix enabled.");
    return true;
}

// --- Orphaned attached particles and the Presence halo (client.dll 0x100af150, particle think) ---
using Think = unsigned int (__thiscall*)(void*);
using Cleanup = int (__thiscall*)(void*);
Think original_think;
Cleanup cleanup;
#include "presence_halo.inl"
#include "unseen_particles.inl"
bool clean_orphans = true; // [Fixes] orphan_particles
bool particle_cleanup_installed = false;
unsigned int __fastcall particle_think(void* self, void*) {
    auto words = static_cast<std::uint32_t*>(self);
    if (unseen_particles::skip(words, GetTickCount())) {
        if (unseen_particles::skipped == 1) host->log("Unseen effects: a rain, fire or other box out of sight now stands still.");
        return 0;
    }
    if (!clean_orphans) return original_think(self);
    const bool dead_presence = presence_dead_vampire(words);
    bool orphan = false;
    if (words[283]) {
        // Networkable subobject's type accessor; mirrors the game's own type-11 guard.
        auto networkable = reinterpret_cast<void*>(reinterpret_cast<std::uintptr_t>(self) + 12);
        auto vtable = *reinterpret_cast<std::uintptr_t**>(networkable);
        using ClassID = int (__thiscall*)(void*);
        if (reinterpret_cast<ClassID>(vtable[8])(networkable) == 11) {
            const auto handle = words[98];
            const auto entries = *reinterpret_cast<std::uint32_t**>(client + 0x2b8e98);
            const auto index = (handle & 0x1fff) * 3;
            orphan = handle == 0xffffffff || !entries || entries[index + 2] != (handle >> 13) || !entries[index + 1];
        }
    }
    // Keep the game's detach, disable and scheduling behavior, then free the orphaned instance.
    const auto result = original_think(self);
    if ((orphan || dead_presence) && words[283]) {
        cleanup(self);
        if (dead_presence && presence_cleanup_logs < 16) {
            char message[192];
            sprintf_s(message, "Presence halo cleaned after vampire death: effect=0x%08x follow=0x%08x", words[57], words[98]);
            host->log(message);
            ++presence_cleanup_logs;
        }
    }
    return result;
}
bool install_particle_cleanup() {
    const auto module = GetModuleHandleW(L"client.dll");
    if (!module || !supported(module)) {
        host->log("Orphan particle fix disabled: unsupported or unavailable client.dll.");
        return false;
    }
    client = reinterpret_cast<std::uintptr_t>(module);
    // 1.0.1: the cleanup function called from the hook is checked too (push esi; mov esi,ecx;
    // mov eax,[esi+46Ch]; test eax,eax; je), so an edited one leaves the fix off.
    const unsigned char cleanup_code[] = {0x56,0x8b,0xf1,0x8b,0x86,0x6c,0x04,0x00,0x00,0x85,0xc0,0x74,0x16};
    if (std::memcmp(reinterpret_cast<const void*>(client + 0xaeed0), cleanup_code, sizeof(cleanup_code)) != 0) {
        host->log("Orphan particle fix disabled: cleanup bytes differ.");
        return false;
    }
    cleanup = reinterpret_cast<Cleanup>(client + 0xaeed0);
    const unsigned char expected[] = {0x83,0xec,0x44,0x53,0x56};
    void* trampoline = nullptr;
    if (host->hook_function(host->context, reinterpret_cast<void*>(client + 0xaf150),
            expected, sizeof(expected), reinterpret_cast<void*>(particle_think), &trampoline) != BLSE_HOOK_OK) {
        host->log("Orphan particle fix disabled: hook byte check or patch conflict.");
        return false;
    }
    original_think = reinterpret_cast<Think>(trampoline);
    particle_cleanup_installed = true;
    unseen_particles::forget();
    unseen_particles::on = enabled("pause_unseen_particles", "1");
    if (unseen_particles::on) host->log("Unseen effects: rain, fire and other boxes out of sight stand still.");
    clean_orphans = enabled("orphan_particles");
    if (!clean_orphans) return true;
    if (split_screen_only()) host->log("Presence halo death cleanup: not in a split game (it reads the world's entities, in the other process).");
    else install_presence_lifetime();
    host->log("Orphan particle fix enabled.");
    return true;
}

// --- NPC move_yaw blend: the game ships with debug_npc_move_yaw_snap on ---
bool live_move_yaw_blend = true;
bool apply_move_yaw_blend(bool enable = true) {
    if (!BLSE_HOST_HAS(host, cvar_set) || !host->cvar_get || !host->cvar_set) return false;
    char before[64] = {}, after[64] = {};
    size_t size = 0;
    if (!host->cvar_get(host->context, "debug_npc_move_yaw_snap", before, sizeof before, &size) || size >= sizeof before) return false;
    const char* wanted = enable ? "0" : "1";
    if (!host->cvar_set(host->context, "debug_npc_move_yaw_snap", wanted)) return false;
    if (!host->cvar_get(host->context, "debug_npc_move_yaw_snap", after, sizeof after, &size) || size >= sizeof after) return false;
    char* end = nullptr;
    const double number = std::strtod(after, &end);
    return end != after && end && !*end && number == (enable ? 0.0 : 1.0);
}
void BLSE_CALL refresh_move_yaw(const char*, const void*, size_t, void*) {
    if (!apply_move_yaw_blend(live_move_yaw_blend)) host->log("NPC move_yaw blend: CVar unavailable or change not verified.");
}
void install_move_yaw_blend() {
    const auto module = GetModuleHandleW(L"client.dll");
    if (!module || !supported(module)) { host->log("NPC move_yaw blend disabled: unsupported client build."); return; }
    if (!apply_move_yaw_blend(live_move_yaw_blend)) { host->log("NPC move_yaw blend disabled: CVar unavailable or change not verified."); return; }
    // Reapply on lifecycle changes only, not every frame. Subscribed once: installing again after
    // an engine restart must not add a second pair.
    static bool subscribed = false;
    if (!subscribed) {
        const auto level_sub = host->subscribe(host->context, BLSE_MSG_LEVEL_INIT, refresh_move_yaw, nullptr);
        const auto load_sub = level_sub ? host->subscribe(host->context, BLSE_MSG_GAME_LOADED, refresh_move_yaw, nullptr) : 0;
        if (level_sub && load_sub) subscribed = true;
        else {
            if (level_sub) host->unsubscribe(host->context, level_sub);
            host->log("NPC move_yaw blend: lifecycle subscription failed; initial change only.");
        }
    }
    host->log(live_move_yaw_blend ? "NPC move_yaw blend enabled (debug_npc_move_yaw_snap 0)."
                                  : "NPC move_yaw blend disabled (debug_npc_move_yaw_snap 1).");
}

void forget_drawn_level(); // what attached_parts and perf_render remember about the level
// Per-NPC state is keyed by object address or entity index. A new map reuses both, so clear it.
void BLSE_CALL reset_npc_state(const char*, const void*, size_t, void*) {
    for (auto& s : walk_phases) s = {};
    for (auto& s : steering_states) s = {};
    for (auto& s : clamp_guards) s = {};
    for (auto& s : waypoint_progress) s = {};
    for (auto& s : move_yaw_states) s = {};
    for (auto& s : pose_blends) s = {};
    unseen_particles::forget();
    forget_drawn_level();
}

#include "loading_probe.inl"
#include "loading_signon.inl"
#include "loading_restore.inl"
#include "loading_sound_tables.inl"
#include "loading_model_names.inl"
#include "loading_loose_stat.inl"
#include "loading_sound_precache.inl"
#include "knox_eyes.inl"
#include "water_clip_plane.inl"
#include "model_materials.inl"
#include "attached_parts.inl"
#include "perf_math.inl"
#include "perf_runtime.inl"
#include "perf_render.inl"
#include "dsp_audio.inl"
#include "mcm_message.h"
void forget_drawn_level() {
    attached_parts::forget();
    perf_render::trace_memory.forget(); // its answers name the level's entity
}
std::uint64_t startup_subscription = 0;
bool shutdown_subscribed = false;
bool fixes_started = false;
bool water_tried = false, dsp_tried = false; // since the last start of the engine

void reload_live_settings(const char* changed_section = nullptr, const char* changed_key = nullptr, const char* changed_val = nullptr) {
    if (!host || !fixes_started) return;
    const int role = split_role();
    const bool world = !split_screen_only();
    const bool screen = role != BLSE_SPLIT_WORLD;

    if (screen) {
        const bool orphans = enabled("orphan_particles"), unseen = enabled("pause_unseen_particles", "1");
        if (particle_cleanup_installed) { clean_orphans = orphans; unseen_particles::on = unseen; }
        else if (orphans || unseen) install_particle_cleanup();
        attached_parts::on = enabled("attached_parts", "1");
        if (attached_parts::on && !attached_parts::installed) attached_parts::install();

        live_eye_blend = enabled("eye_target_interpolation") ? 1 : 0;
        if (live_eye_blend && !eye_blend_installed) install_eye_blend();

        const bool want_yaw_blend = enabled("npc_move_yaw_blend");
        if (want_yaw_blend != live_move_yaw_blend) {
            live_move_yaw_blend = want_yaw_blend;
            install_move_yaw_blend();
        }

        const bool want_pose = enabled("npc_pose_interpolation");
        pose_interpolation_ms = setting_number("npc_pose_interpolation_ms", "100", 10.0f, 500.0f);
        if (want_pose) {
            if (!pose_build_installed) install_pose_interpolation();
            else pose_interpolation = true;
        } else {
            pose_interpolation = false;
            for (auto& s : pose_blends) s = {};
        }

        perf_runtime::g_live_npc_anim_time_fix = enabled("npc_anim_time_fix", "1");
        if (perf_runtime::g_live_npc_anim_time_fix && !perf_runtime::g_npc_anim_time_installed) {
            perf_runtime::install_npc_anim_time_fix(GetModuleHandleW(L"client.dll"));
        }

        live_posture_blend = enabled("npc_posture_blend");
        posture_blend_seated = setting_number("npc_posture_blend_seated", "0.75", 0.2f, 2.0f);
        posture_blend_low = setting_number("npc_posture_blend_low", "0.85", 0.2f, 2.0f);
        posture_blend_lying = setting_number("npc_posture_blend_lying", "1.00", 0.2f, 2.5f);
        if (live_posture_blend && !posture_blend_installed) install_posture_blend();

        feeding_fixes::install_screen();

        water_clip_plane::live_enabled = enabled("water_clip_plane");
        if (water_clip_plane::live_enabled && !water_tried) { water_tried = true; water_clip_plane::install(); }

        dsp_audio::live_enabled = enabled("dsp_spatial_fix");
        if (dsp_audio::live_enabled && !dsp_tried) { dsp_tried = true; dsp_audio::install(); }

        knox_eyes::install();
    }

    if (world) {
        live_idle_consistency = enabled("idle_sequence_consistency");
        if (live_idle_consistency && !idle_consistency_installed) install_idle_consistency();

        live_walk_phase = enabled("same_tick_walk_phase");
        if (!live_walk_phase) {
            for (auto& s : walk_phases) s = {};
        } else if (!walk_phase_installed) {
            install_walk_phase();
        }

        live_npc_idle_pool = enabled("npc_idle_pool");
        if (live_npc_idle_pool && !npc_idle_pool_installed) install_npc_idle_pool();

        live_steering_damping = enabled("npc_steering_damping");
        steering_turn_rate = setting_number("npc_steering_turn_rate", "360", 30.0f, 3600.0f);
        steering_max_leg_angle = setting_number("npc_steering_max_leg_angle", "30", 0.0f, 180.0f);
        steering_follow = setting_number("npc_steering_follow", "0.4", 0.05f, 1.0f);
        if (!live_steering_damping) {
            for (auto& s : steering_states) s = {};
            for (auto& s : clamp_guards) s = {};
            for (auto& s : waypoint_progress) s = {};
        } else if (!steering_damping_installed) {
            install_steering_damping();
        }

        live_move_yaw_smoothing = enabled("npc_move_yaw_smoothing");
        move_yaw_rate = setting_number("npc_move_yaw_rate", "360", 30.0f, 3600.0f);
        walk_max_move_yaw = setting_number("npc_walk_max_move_yaw", "10", 0.0f, 180.0f);
        walk_move_yaw_rate = setting_number("npc_walk_move_yaw_rate", "120", 15.0f, 3600.0f);
        if (!live_move_yaw_smoothing) {
            for (auto& s : move_yaw_states) s = {};
        } else if (!move_yaw_smoothing_installed) {
            install_move_yaw_smoothing();
        }

        feeding_fixes::install_world();
        install_eye_glance();
    }

    // Loading optimizations (apply on the next map/save load)
    loading::signon::reload();
    loading::sound_tables::reload();
    loading::sound_precache::reload();
    loading::loose_stat::reload();
    loading::model_names::reload();

    if (changed_section && changed_key && changed_val) {
        char msg[256];
        sprintf_s(msg, mcm_message::needs_restart(changed_section, changed_key) ? "Engine Fixes: [%s] %s = %s is used from the next start of the game."
                                                                                : "Engine Fixes: live reload applied [%s] %s = %s.",
                  changed_section, changed_key, changed_val);
        host->log(msg);
    } else {
        host->log("Engine Fixes: live settings reloaded from engine_fixes.ini.");
    }
}

void BLSE_CALL on_mcm_changed(const char*, const void* payload, size_t size, void*) {
    // GiltUI's mod menu sends this after writing the ini, in both processes of a split game.
    mcm_message::Change c;
    if (!mcm_message::read(payload, size, c) || _stricmp(c.mod, "engine_fixes") != 0) return;
    reload_live_settings(c.section[0] ? c.section : nullptr, c.key[0] ? c.key : nullptr, c.value[0] ? c.value : nullptr);
}

void BLSE_CALL cmd_ef_reload(int, const char* const*, const char*, void*) {
    reload_live_settings();
}

void BLSE_CALL start_when_ready(const char*, const void*, size_t, void*) {
    // Process split: the world's process has no client.dll (its first game frame is the moment); the
    // window's process, while it shows the world process's level, has no world.
    const int role = split_role();
    const bool world = !split_screen_only();
    const bool screen = role != BLSE_SPLIT_WORLD;
    if (screen && !GetModuleHandleW(L"client.dll")) return;
    host->unsubscribe(host->context, startup_subscription);
    startup_subscription = 0;
    if (role != BLSE_SPLIT_NONE)
        host->log(world && screen ? "Memory Expansion's process split: not connected, all fixes here."
                  : world ? "Memory Expansion's process split: the world's process: its fixes here (vampire.dll); the client's in the game window's process."
                          : "Memory Expansion's process split: the game window's process: its fixes here (client.dll); the world's in the world's process.");
    live_eye_blend = enabled("eye_target_interpolation") ? 1 : 0;
    live_idle_consistency = enabled("idle_sequence_consistency");
    live_walk_phase = enabled("same_tick_walk_phase");
    live_npc_idle_pool = enabled("npc_idle_pool");
    live_move_yaw_blend = enabled("npc_move_yaw_blend");
    live_steering_damping = enabled("npc_steering_damping");
    live_move_yaw_smoothing = enabled("npc_move_yaw_smoothing");
    live_posture_blend = enabled("npc_posture_blend");
    water_clip_plane::live_enabled = enabled("water_clip_plane");
    dsp_audio::live_enabled = enabled("dsp_spatial_fix");

    if (screen && (enabled("orphan_particles") || enabled("pause_unseen_particles", "1"))) install_particle_cleanup();
    if (screen && live_eye_blend) install_eye_blend();
    if (world && live_idle_consistency) install_idle_consistency();
    if (world && live_walk_phase) install_walk_phase();
    if (world && live_npc_idle_pool) install_npc_idle_pool();
    if (screen && live_move_yaw_blend) install_move_yaw_blend();
    if (world && live_steering_damping) install_steering_damping();
    if (world && live_move_yaw_smoothing) install_move_yaw_smoothing();
    if (screen && enabled("npc_pose_interpolation")) install_pose_interpolation();
    if (screen && live_posture_blend) install_posture_blend();
    if (world) feeding_fixes::install_world();
    if (screen) feeding_fixes::install_screen();
    if (screen && water_clip_plane::live_enabled) { water_tried = true; water_clip_plane::install(); }
    if (screen && dsp_audio::live_enabled) { dsp_tried = true; dsp_audio::install(); }
    if (world) install_eye_glance(); // [EyeGlances] enabled=1/0
    if (screen) knox_eyes::install(); // [Tweaks] knox_relaxed_eyes
    perf_math::install(); // [Performance] fast_math, fast_memcpy, fast_stricmp across loaded game DLLs
    perf_runtime::install_common(); // [Performance] fast_timer, fast_cvar_lookup, fast_delta_bits, fast_prop_codec, fast_vstdlib
    if (screen) perf_runtime::install_screen(GetModuleHandleW(L"client.dll"));
    if (screen) model_materials::install(); // [Performance] fast_missing_materials
    if (screen) perf_render::install_screen(); // [Performance] fast_models, fast_shader_constants, remember_traces, fast_view, fast_memory_checks
    if (screen) attached_parts::install(); // [Fixes] attached_parts
    if (world) perf_runtime::install_world();
    fixes_started = true;
    if (!shutdown_subscribed) {
        shutdown_subscribed = host->subscribe(host->context, BLSE_MSG_LEVEL_SHUTDOWN, reset_npc_state, nullptr) != 0;
        // Rays sent while the level was loading, before its own entity was there.
        host->subscribe(host->context, BLSE_MSG_LEVEL_INIT, [](const char*, const void*, size_t, void*) { perf_render::trace_memory.forget(); }, nullptr);
    }
}

// 1.0.1: after an engine restart (the console's _restart, or a settings change that restarts the
// engine) the game loads client.dll and vampire.dll again, usually at other addresses. The hooks
// went with the old modules (BLSE forgets them), so everything is checked and installed again once
// the new client.dll is there. The build check is redone even if Windows reuses the old address.
void BLSE_CALL rearm_after_restart(const char*, const void*, size_t, void*) {
    checked_module = nullptr;
    checked_result = false;
    fixes_started = false;
    particle_cleanup_installed = false;
    attached_parts::installed = false;
    water_tried = dsp_tried = false;
    npc_idle_pool_installed = false;
    walk_phase_installed = false;
    idle_consistency_installed = false;
    pose_build_installed = false;
    eye_blend_installed = false;
    posture_blend_installed = false;
    steering_damping_installed = false;
    move_yaw_smoothing_installed = false;
    knox_eyes::client = 0; // the trampoline stays: a last frame of the old client may still use it
    pose_interpolation = false;
    pose_client_side = false;
    pose_client = 0;
    presence_server = 0;
    server_base = 0;
    client = 0;
    glance_server = 0;
    feeding_fixes::reset_on_restart();
    perf_runtime::reset_on_restart();
    reset_npc_state(nullptr, nullptr, 0, nullptr);
    if (!startup_subscription) startup_subscription = host->subscribe(host->context, BLSE_MSG_GAME_FRAME, start_when_ready, nullptr);
    host->log(startup_subscription ? "Engine restarted: the fixes are installed again when client.dll is ready."
                                   : "Engine restarted: could not wait for client.dll; the fixes stay off until the game restarts.");
}
}

extern "C" BLSE_EXPORT int BLSE_CALL BLSE_PluginLoad(const BLSE_HostAPI* api) {
    // BLSE's rule: check every field after `log` with BLSE_HOST_HAS before reading it.
    if (!api || api->api_version != BLSE_API_VERSION || !api->log) return 0;
    if (!BLSE_HOST_HAS(api, subscribe) || !BLSE_HOST_HAS(api, unsubscribe) || !BLSE_HOST_HAS(api, build_profile) ||
        !BLSE_HOST_HAS(api, hook_function) || !BLSE_HOST_HAS(api, hook_call) || !BLSE_HOST_HAS(api, hook_pointer) || !BLSE_HOST_HAS(api, unhook) ||
        !BLSE_HOST_HAS(api, ini_get) || !api->subscribe || !api->unsubscribe || !api->hook_function ||
        !api->hook_call || !api->hook_pointer || !api->unhook || !api->ini_get) {
        api->log("Engine Fixes not loaded: this BLSE is too old (0.6.1 or newer is required).");
        return 0;
    }
    host = api;
    restart_startup::install();
    startup_subscription = host->subscribe(host->context, BLSE_MSG_GAME_FRAME, start_when_ready, nullptr);
    if (!startup_subscription) return 0;
    if (!host->subscribe(host->context, BLSE_MSG_ENGINE_RESTART, rearm_after_restart, nullptr))
        host->log("Engine restart not followed: after one, the fixes stay off until the game restarts.");
    loading::install(); // [Loading] loading_trace=1
    loading::signon::install(); // [Loading] signon_fps_max / loading_trace
    loading::restore::install(); // [Loading] restore_trace (needs loading_trace=1)
    loading::sound_tables::install(); // [Loading] server_sound_tables (default off)
    loading::model_names::install(); // [Loading] model_name_cache (default off)
    loading::loose_stat::install(); // [Loading] loose_stat_fast (default off)
    loading::sound_precache::install(); // [Loading] sound_precache_index (default off)
    host->subscribe(host->context, "mcm.changed", on_mcm_changed, nullptr);
    if (BLSE_HOST_HAS(api, add_command) && api->add_command) {
        api->add_command(api->context, "ef_reload", "Reload Engine Fixes live settings from engine_fixes.ini", cmd_ef_reload, nullptr);
    }
    host->log("Waiting for client.dll before installing fixes.");
    return 1;
}
