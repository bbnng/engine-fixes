// Engine Fixes and Tweaks for Vampire: The Masquerade - Bloodlines.
// Copyright (c) 2026 bigbannng. GPL-3.0-only with additional terms: see LICENSE and NOTICE.
// A model's materials are looked up when the model is first drawn (in Memory Limit Expansion's split
// mode for every model, while playing). StudioRender's loader (+0x136f0) asks for each texture in each
// of the model's material folders, again for every level of detail, and the material system searches
// every folder and pack again for a name it has just not found: about ten times the same answer, on
// the main thread. This remembers the names StudioRender did not find for a quarter of a second.
// Only its silent lookup (complain off, result flag wanted) is answered from memory, with the result
// the game gave itself; the final lookup that writes the warning stays native. The one call of the
// silent lookup in StudioRender is replaced, not the material system's function: BLSE and other mods
// compare that function and its table entry with the game's own before they use them.
#ifndef ENGINE_FIXES_MODEL_MATERIALS_INL
#define ENGINE_FIXES_MODEL_MATERIALS_INL
// Needs <new>, <string> and <unordered_map> (this file is included inside a namespace).
namespace model_materials {
// CMaterialSystem::FindMaterial(name, bool* found, bool complain), entry 25 of its table.
using Find = void* (__fastcall*)(void*, void*, const char*, bool*, int);
constexpr unsigned find_entry = 25;
constexpr code_check::Function loader = {0x136f0, 0x373, 0xaffe124cu};
constexpr unsigned site_rva = 0x1386c, resume_rva = 0x13874; // push the name, call: to behind the call
constexpr DWORD keep_ms = 250;
constexpr std::size_t max_names = 4096, max_length = 260;
std::uintptr_t resume = 0;
DWORD thread = 0, began = 0;
std::unordered_map<std::string, void*> missing; // name as asked -> what the game returned for it
unsigned long long asked = 0, answered = 0;

void forget() { missing.clear(); }

void* __fastcall find(void* self, void* edx, const char* name, bool* found, int complain) {
    const auto original = reinterpret_cast<Find>((*static_cast<void***>(self))[find_entry]);
    if (!name || !found || (complain & 0xff) || GetCurrentThreadId() != thread) return original(self, edx, name, found, complain);
    ++asked;
    const DWORD now = GetTickCount();
    if (!missing.empty() && now - began > keep_ms) forget();
    const std::size_t length = strnlen(name, max_length);
    if (length == max_length) return original(self, edx, name, found, complain);
    try {
        const std::string key(name, length);
        const auto known = missing.find(key);
        if (known != missing.end()) { ++answered; *found = false; return known->second; }
        void* result = original(self, edx, name, found, complain);
        if (!*found && result && missing.size() < max_names) {
            if (missing.empty()) began = now;
            missing.emplace(key, result);
        }
        return result;
    } catch (const std::bad_alloc&) { return original(self, edx, name, found, complain); }
}

// In place of StudioRender.dll+0x1386c: lea eax,[esp+30h]; push eax; call [edx+64h]. ECX is the
// material system; the flag's address and "complain" are on the stack already.
__declspec(naked) void silent_lookup() {
    __asm {
        lea     eax, [esp + 30h]
        push    eax
        call    find
        jmp     dword ptr [resume]
    }
}

// Called when the window's fixes start, again after an engine restart (the DLLs may be new ones).
void install() {
    forget();
    if (!enabled("fast_missing_materials", "1")) return;
    const auto studio = GetModuleHandleW(L"StudioRender.dll");
    if (!studio) return;
    const auto base = reinterpret_cast<std::uintptr_t>(studio);
    const auto site = reinterpret_cast<unsigned char*>(base + site_rva);
    thread = GetCurrentThreadId();
    if (code_check::goes_to(site, 0xe9, reinterpret_cast<void*>(&silent_lookup))) return; // still in place
    if (!code_check::matches(studio, loader)) {
        host->log("Missing model materials: off, StudioRender.dll's code differs.");
        return;
    }
    const unsigned char expected[] = {0x8d, 0x44, 0x24, 0x30, 0x50};
    void* unused = nullptr;
    resume = base + resume_rva; // before the hook: it is live as soon as it is written
    if (host->hook_function(host->context, site, expected, sizeof expected, reinterpret_cast<void*>(&silent_lookup), &unused) != BLSE_HOOK_OK) {
        host->log("Missing model materials: off, the hook was refused.");
        return;
    }
    host->log("Missing model materials are searched once per model instead of about ten times.");
}
} // namespace model_materials
#endif
