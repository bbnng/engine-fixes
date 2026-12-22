// Engine Fixes and Tweaks for Vampire: The Masquerade - Bloodlines.
// Copyright (c) 2026 bigbannng. GPL-3.0-only with additional terms: see LICENSE and NOTICE.
// Is a game function, as loaded, the analyzed one? Compares a fingerprint of all its bytes. The
// 4 bytes at every address in the DLL's relocation table count relative to the module's base, so
// the value is the same wherever Windows loaded the DLL. A function that another plugin or a patch
// changed anywhere does not match.
#pragma once
#include <windows.h>
#include <cstdint>
#include <cstring>

namespace code_check {
struct Function { std::uint32_t rva, size, hash; };

inline std::uint32_t fingerprint(HMODULE module, std::uint32_t rva, std::uint32_t size) {
    unsigned char code[4096];
    if (!module || size < 5 || size > sizeof code) return 0;
    __try {
        const auto base = reinterpret_cast<const unsigned char*>(module);
        const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
        const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
        const std::uint32_t image = nt->OptionalHeader.SizeOfImage;
        if (rva >= image || size > image - rva) return 0;
        std::memcpy(code, base + rva, size);
        const auto& table = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
        if (!table.VirtualAddress || table.VirtualAddress >= image || table.Size > image - table.VirtualAddress) return 0;
        for (std::uint32_t at = 0; at + 8 <= table.Size;) {
            const auto block = reinterpret_cast<const IMAGE_BASE_RELOCATION*>(base + table.VirtualAddress + at);
            if (block->SizeOfBlock < 8 || block->SizeOfBlock > table.Size - at) break;
            if (block->VirtualAddress < rva + size && block->VirtualAddress + 0x1000 > rva) {
                const auto entries = reinterpret_cast<const WORD*>(block + 1);
                for (std::uint32_t i = 0; i < (block->SizeOfBlock - 8) / 2; ++i) {
                    const std::uint32_t where = block->VirtualAddress + (entries[i] & 0xfff);
                    if (entries[i] >> 12 != IMAGE_REL_BASED_HIGHLOW || where < rva || where + 4 > rva + size) continue;
                    std::uint32_t value;
                    std::memcpy(&value, code + where - rva, 4);
                    value -= static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(base));
                    std::memcpy(code + where - rva, &value, 4);
                }
            }
            at += block->SizeOfBlock;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    std::uint32_t hash = 0x811c9dc5u;
    for (std::uint32_t i = 0; i < size; ++i) hash = (hash ^ code[i]) * 0x01000193u;
    return hash;
}
inline bool matches(HMODULE module, const Function& f) { return fingerprint(module, f.rva, f.size) == f.hash; }
// Does the jump (0xe9) or call (0xe8) at `site` go to `target`? Tells a hook that is still in place
// after an engine restart, which not every Vampire.exe does by loading all DLLs again.
inline bool goes_to(const void* site, unsigned char opcode, const void* target) {
    __try {
        const auto code = static_cast<const unsigned char*>(site);
        std::int32_t way;
        std::memcpy(&way, code + 1, 4);
        return code[0] == opcode && reinterpret_cast<std::uintptr_t>(code) + 5 + way == reinterpret_cast<std::uintptr_t>(target);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
template <std::size_t N> bool all_match(HMODULE module, const Function (&list)[N]) {
    for (const auto& f : list) if (!matches(module, f)) return false;
    return true;
}
} // namespace code_check
