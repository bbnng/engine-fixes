// Engine Fixes and Tweaks for Vampire: The Masquerade - Bloodlines.
// Copyright (c) 2026 bigbannng. GPL-3.0-only with additional terms: see LICENSE and NOTICE.
// Functions of the Unofficial Patch's Vampire.exe, wherever they are.
//
// The patch's Vampire.exe is built anew for most releases. A function that did not change then
// has the same instructions at another address, and the addresses inside them (calls, variables)
// differ. So nothing here is looked up at a fixed address: the callers follow the pointer or jump
// the patch itself wrote into the game, and compare the function with those addresses left out.
// A function whose instructions differ is refused. Only reads.
#ifndef ENGINE_FIXES_MOVED_CODE_H
#define ENGINE_FIXES_MOVED_CODE_H
#include <windows.h>
#include <cstdint>
#include <cstring>
namespace moved_code {
struct Image {
    std::uintptr_t base = 0, code = 0, code_end = 0, end = 0;
    bool in_code(std::uintptr_t at, std::size_t size = 1) const { return at >= code && at < code_end && size <= code_end - at; }
    bool holds(std::uintptr_t at, std::size_t size = 4) const { return at >= base && at < end && size <= end - at; }
};
// The loaded program's extent and its (first) code section.
inline bool read_image(std::uintptr_t base, Image& out) {
    __try {
        out = Image{};
        const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (!base || dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
        const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC) return false;
        const auto section = IMAGE_FIRST_SECTION(nt);
        for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) if (section[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) {
            out.base = base; out.end = base + nt->OptionalHeader.SizeOfImage;
            out.code = base + section[i].VirtualAddress; out.code_end = out.code + section[i].Misc.VirtualSize;
            return out.code_end > out.code && out.code_end <= out.end;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return false;
}
inline std::uint32_t dword(const void* at) { std::uint32_t v; std::memcpy(&v, at, 4); return v; }
inline std::uint32_t dword(std::uintptr_t at) { return dword(reinterpret_cast<const void*>(at)); }
// The bytes at `at` are `code`, apart from the four bytes at each of the `open` offsets (ascending).
inline bool same_code(std::uintptr_t at, const unsigned char* code, std::size_t size, const unsigned* open, std::size_t open_count) {
    __try {
        const auto live = reinterpret_cast<const unsigned char*>(at); std::size_t from = 0;
        for (std::size_t i = 0; i < open_count; ++i) {
            if (open[i] < from || open[i] + 4 > size || std::memcmp(live + from, code + from, open[i] - from)) return false;
            from = open[i] + 4;
        }
        return !std::memcmp(live + from, code + from, size - from);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// Where a call or jump with a relative operand at `operand` goes.
inline std::uintptr_t relative_target(std::uintptr_t operand) { return operand + 4 + dword(operand); }

// The patch's "Loading Wait For Enter": its wait function sets a byte before its loop and clears
// it afterwards; the byte behind it says whether the wait is installed, and is read at the start.
struct Wait { std::uintptr_t set = 0, waiting = 0, installed = 0; };
inline bool find_wait(std::uintptr_t code, std::uintptr_t code_end, Wait& out) {
    __try {
        unsigned found = 0;
        for (auto p = code + 0x400; p + 0x500 < code_end; ++p) {
            const auto b = reinterpret_cast<const unsigned char*>(p);
            if (b[0] != 0xc6 || b[1] != 0x05 || b[6] != 1) continue;                       // mov byte [waiting],1
            const std::uint32_t waiting = dword(b + 2), installed = waiting + 1;
            bool cleared = false, read = false;
            for (unsigned i = 0x100; i < 0x4f8 && !cleared; ++i) cleared = b[i] == 0xc6 && b[i + 1] == 0x05 && b[i + 6] == 0 && dword(b + i + 2) == waiting;
            for (unsigned i = 0x100; i < 0x400 && !read; ++i) { const auto r = b - i; read = r[0] == 0xa0 && dword(r + 1) == installed; } // mov al,[installed]
            if (cleared && read) { out = Wait{p, waiting, installed}; ++found; }
        }
        return found == 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
} // namespace moved_code
#endif
