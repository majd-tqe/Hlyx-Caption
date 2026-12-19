/*
 * Hlyx Caption — original project source
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Hlyx Caption Contributors
 */

#include "hud_text_fix.h"

#include "config.h"
#include "renderer.h"

#include <Psapi.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

namespace HudTextFix {
namespace {

constexpr const char* kSignatureChoice = "client64-game_text-all-language-effects-v2";
constexpr size_t kMaxSections = 96;
constexpr size_t kMaxLocalizedBytes = 4096;

// These signatures are grounded in the inspected x64 client.dll control path:
// the render entry reads [R8+38h], calls localization vtable+78h, falls back to
// that key, converts UTF-8 to UTF-16, and later issues the per-character draw
// call. RIP-relative and direct-call displacements are wildcarded.
constexpr const char* kRenderEntrySignature =
    "40 55 41 54 41 55 41 56 41 57 48 81 EC ?? ?? ?? ?? "
    "48 8D 6C 24 ?? 48 89 9D ?? ?? ?? ?? 4D 8B E8 "
    "48 89 B5 ?? ?? ?? ?? 48 8B D9 48 89 BD ?? ?? ?? ?? "
    "48 8B F2 49 8B 50 38";

constexpr const char* kLocalizationAndUtf8Signature =
    "48 8B 0D ?? ?? ?? ?? 49 8B D6 48 8B 01 FF 50 78 "
    "41 B9 04 00 00 00 48 8D 95 ?? ?? ?? ?? 41 B8 00 08 00 00 "
    "48 8B C8 48 85 C0 75 04 49 8B 4D 38 FF 15 ?? ?? ?? ??";

constexpr const char* kFontHandleSignature =
    "49 8B 45 28 48 89 83 10 03 00 00 8B 05 ?? ?? ?? ?? "
    "89 83 18 03 00 00";

constexpr const char* kFontMetricSignature =
    "8B 93 18 03 00 00 48 8B CE 44 89 BB F0 02 00 00 "
    "48 8B 06 FF 90 98 01 00 00";

constexpr const char* kCharacterMeasureSignature =
    "48 8B 06 FF 90 B8 01 00 00";

constexpr const char* kCharacterDrawSignature =
    "4C 8B 11 44 8B 83 F8 02 00 00 66 89 44 24 28 "
    "89 54 24 20 8B 93 F4 02 00 00 41 FF 52 08";

constexpr const char* kActiveLoopSignature =
    "48 8B C4 48 89 50 10 55 41 57 48 81 EC 98 00 00 00 "
    "48 89 58 18 48 8B E9 48 89 70 E8 48 89 78 E0";

constexpr const char* kActiveCallSiteSignature =
    "48 8D 4D B0 4C 8B C3 49 8B D7 E8 ?? ?? ?? ?? "
    "8B BC 24 B0 00 00 00 FF C7";

constexpr const char* kFadeHelperSignature =
    "48 89 5C 24 08 57 48 83 EC 20 48 8B F9 48 8B 89 C8 02 00 00 "
    "8B 01 85 C0 0F 88 ?? ?? ?? ?? 83 F8 01 7E ?? 83 F8 02 "
    "0F 85 ?? ?? ?? ?? 66 0F 6E 8F F0 02 00 00 F3 0F 10 97 D0 02 00 00";
constexpr const char* kColorHelperSignature =
    "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 "
    "48 8B 81 C8 02 00 00 33 D2 44 8B D2 44 8B DA 8B DA "
    "41 B8 FF 00 00 00 44 8B 08 0F B6 78 04 0F B6 70 05 0F B6 68 06";
constexpr const char* kFadeBehaviorSignature =
    "F3 0F 58 51 14 F3 0F 10 8F D0 02 00 00 F3 0F 11 97 0C 03 00 00 "
    "F3 0F 10 59 14 0F 2F CB 73 ?? 0F 28 C3 F3 0F 5C C1 F3 0F 5E C3";
constexpr const char* kColorBehaviorSignature =
    "F3 0F 10 40 14 F3 0F 58 81 08 03 00 00 F3 0F 10 91 D0 02 00 00 "
    "0F 2F C2 F3 0F 11 81 08 03 00 00 76 ?? 8B EA 8B F2 8B FA EB ??";
constexpr const char* kColorBlendSignature =
    "44 2B C2 0F AF DA 41 8B C0 44 0F AF DA 0F AF C7 48 8B 7C 24 20 "
    "44 0F AF D2 03 C3 48 8B 5C 24 08 C1 F8 08 89 81 F4 02 00 00";

// The inspected 6AAB9124 client inlines the two effects helpers and allocates
// the lookup-key copy dynamically. Discover by localization in the function
// body, recover its entry through .pdata, then prove the ABI and every path we
// replace. This is a separate structural profile, not a relaxed prologue.
constexpr const char* kInlineLocalizationSignature =
    "48 8B 0D ?? ?? ?? ?? 48 8B D3 48 8B 01 FF 50 78 "
    "41 B9 04 00 00 00 48 8D 95 ?? ?? ?? ?? 41 B8 00 08 00 00 "
    "48 8B C8 48 85 C0 75 04 49 8B 4F 38 FF 15 ?? ?? ?? ??";
constexpr const char* kInlineAbiSignature =
    "4D 8B 48 38 48 8B F9 0F 29 B5 ?? ?? ?? ?? 4D 8B F8 "
    "0F 29 BD ?? ?? ?? ?? 0F 28 F3 44 0F 29 85 ?? ?? ?? ?? 4C 8B E2";
constexpr const char* kInlineFontSignature =
    "49 8B 47 28 48 89 87 10 03 00 00 8B 05 ?? ?? ?? ?? 89 87 18 03 00 00";
constexpr const char* kInlineMetricSignature =
    "8B 97 18 03 00 00 49 8B CC 44 89 B7 F0 02 00 00 "
    "49 8B 04 24 FF 90 98 01 00 00";
constexpr const char* kInlineMeasureSignature =
    "49 8B 04 24 8B 97 18 03 00 00 44 0F B7 C1 49 8B CC FF 90 B8 01 00 00";
constexpr const char* kInlineActiveCallSignature =
    "F3 0F 10 5F 34 F3 0F 5C 1E 48 8D 4D B0 4C 8B C3 49 8B D6 E8 ?? ?? ?? ??";
constexpr const char* kInlineFadeSignature =
    "F3 0F 10 41 1C F3 0F 58 41 14 F3 0F 10 8F D0 02 00 00 "
    "F3 0F 11 87 0C 03 00 00 F3 0F 10 51 14 0F 2F CA 73 ?? "
    "0F 28 C2 F3 0F 5C C1 F3 0F 5E C2";
constexpr const char* kInlineFadeOutSignature =
    "F3 0F 10 51 18 0F 2F D7 76 ?? F3 0F 5C C8 F3 0F 5E CA "
    "F3 41 0F 59 C8 F3 0F 2C C1 89 87 04 03 00 00";
constexpr const char* kInlineTypewriterFadeSignature =
    "8B 11 85 D2 74 ?? 83 EA 01 74 ?? 83 FA 01 0F 85 ?? ?? ?? ?? "
    "66 0F 6E 8F F0 02 00 00 F3 0F 10 87 D0 02 00 00 0F 5B C9 "
    "F3 0F 59 49 14 F3 0F 58 49 1C 0F 2F C1 F3 0F 11 8F 0C 03 00 00 "
    "76 ?? F3 0F 10 51 18 0F 2F D7 76 ?? F3 0F 5C C1 F3 0F 5E C2";
constexpr const char* kInlineColorSignature =
    "85 D2 0F 84 ?? ?? ?? ?? 83 EA 01 0F 84 ?? ?? ?? ?? 83 FA 01 0F 85 ?? ?? ?? ?? "
    "F3 0F 10 41 14 33 C0 F3 0F 58 87 08 03 00 00 F3 0F 10 97 D0 02 00 00 "
    "0F 2F C2 F3 0F 11 87 08 03 00 00 76 ?? 44 8B F8 44 8B F0 8B D8 44 8B C8";
constexpr const char* kInlineFxSignature =
    "F3 0F 10 41 20 0F 2F C8 76 ?? 44 8B C8 EB ?? "
    "44 0F B6 41 08 44 0F B6 59 09 44 0F B6 51 0A F3 0F 5E C8";
constexpr const char* kInlineBlendDrawSignature =
    "41 8B C1 66 44 89 6C 24 28 41 0F AF C0 B9 FF 00 00 00 41 2B C9 "
    "45 8B C1 8B D1 45 0F AF CA 0F AF D3 45 0F AF C3 03 D0 8B C1 "
    "41 0F AF C6 41 0F AF CF C1 FA 08 89 97 F4 02 00 00 44 03 C0 "
    "B8 FF 00 00 00 2B 87 04 03 00 00 44 03 C9 48 8B 0D ?? ?? ?? ?? "
    "41 C1 F8 08 41 C1 F9 08 44 89 87 F8 02 00 00 44 89 8F FC 02 00 00 "
    "4C 8B 11 89 44 24 20 41 FF 52 08";

bool IsReadableRange(const void* address, size_t length) {
    if (!address || length == 0) return address != nullptr;
    uintptr_t current = reinterpret_cast<uintptr_t>(address);
    if (current > UINTPTR_MAX - length) return false;
    size_t remaining = length;
    while (remaining > 0) {
        MEMORY_BASIC_INFORMATION mbi = {};
        if (VirtualQuery(reinterpret_cast<const void*>(current), &mbi, sizeof(mbi)) != sizeof(mbi) ||
            mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) {
            return false;
        }
        const DWORD access = mbi.Protect & 0xFF;
        if (access != PAGE_READONLY && access != PAGE_READWRITE &&
            access != PAGE_WRITECOPY && access != PAGE_EXECUTE_READ &&
            access != PAGE_EXECUTE_READWRITE && access != PAGE_EXECUTE_WRITECOPY) {
            return false;
        }
        const uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (regionEnd <= current) return false;
        const size_t available = static_cast<size_t>(std::min<uintptr_t>(regionEnd - current, remaining));
        current += available;
        remaining -= available;
    }
    return true;
}

// Keep SEH in a POD-only helper (MSVC disallows __try in functions with C++
// objects requiring unwinding).
bool SafeCopyBytes(const void* source, void* destination, size_t length) {
    if (!source || !destination || length == 0 || !IsReadableRange(source, length)) return false;
    __try {
        std::memcpy(destination, source, length);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeReadAt(const void* base, size_t offset, void* destination, size_t length) {
    const uintptr_t address = reinterpret_cast<uintptr_t>(base);
    if (!base || address > UINTPTR_MAX - offset) return false;
    return SafeCopyBytes(reinterpret_cast<const void*>(address + offset), destination, length);
}

bool SafeReadCString(const char* source, std::string& out, size_t maxBytes) {
    out.clear();
    if (!source || maxBytes == 0) return false;
    char chunk[128];
    size_t offset = 0;
    while (offset < maxBytes) {
        const uintptr_t address = reinterpret_cast<uintptr_t>(source);
        if (address > UINTPTR_MAX - offset) return false;
        const char* current = reinterpret_cast<const char*>(address + offset);
        MEMORY_BASIC_INFORMATION mbi = {};
        if (VirtualQuery(current, &mbi, sizeof(mbi)) != sizeof(mbi) ||
            mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) {
            return false;
        }
        const uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        const uintptr_t currentAddress = reinterpret_cast<uintptr_t>(current);
        if (regionEnd <= currentAddress) return false;
        const size_t available = std::min<size_t>(
            sizeof(chunk), std::min<size_t>(regionEnd - currentAddress, maxBytes - offset));
        if (available == 0 || !SafeCopyBytes(current, chunk, available)) return false;
        const void* nul = std::memchr(chunk, '\0', available);
        if (nul) {
            out.append(chunk, static_cast<const char*>(nul) - chunk);
            return true;
        }
        out.append(chunk, available);
        offset += available;
    }
    return false;
}

bool IsExecutableAddress(const void* address) {
    MEMORY_BASIC_INFORMATION mbi = {};
    if (!address || VirtualQuery(address, &mbi, sizeof(mbi)) != sizeof(mbi) ||
        mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) {
        return false;
    }
    const DWORD access = mbi.Protect & 0xFF;
    return access == PAGE_EXECUTE || access == PAGE_EXECUTE_READ ||
           access == PAGE_EXECUTE_READWRITE || access == PAGE_EXECUTE_WRITECOPY;
}

struct ImageText {
    uintptr_t base = 0;
    uintptr_t textStart = 0;
    size_t textSize = 0;
    uint32_t exceptionRva = 0;
    uint32_t exceptionSize = 0;
    uint32_t timestamp = 0;
    uint32_t imageSize = 0;
};

struct PeRuntimeFunction {
    uint32_t beginAddress;
    uint32_t endAddress;
    uint32_t unwindInfoAddress;
};

struct FunctionRange {
    uintptr_t start = 0;
    uintptr_t end = 0;
};

bool ReadImageText(HMODULE module, ImageText& out, std::string& reason) {
    MODULEINFO moduleInfo = {};
    if (!module || !GetModuleInformation(GetCurrentProcess(), module, &moduleInfo, sizeof(moduleInfo)) ||
        !moduleInfo.lpBaseOfDll || moduleInfo.SizeOfImage < sizeof(IMAGE_DOS_HEADER)) {
        reason = "client.dll module information unavailable";
        return false;
    }

    const uintptr_t base = reinterpret_cast<uintptr_t>(moduleInfo.lpBaseOfDll);
    IMAGE_DOS_HEADER dos = {};
    if (!SafeCopyBytes(reinterpret_cast<const void*>(base), &dos, sizeof(dos)) ||
        dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 ||
        static_cast<uint32_t>(dos.e_lfanew) > moduleInfo.SizeOfImage - sizeof(IMAGE_NT_HEADERS64)) {
        reason = "client.dll DOS header invalid/unreadable";
        return false;
    }

    IMAGE_NT_HEADERS64 nt = {};
    const uintptr_t ntAddress = base + static_cast<uint32_t>(dos.e_lfanew);
    if (!SafeCopyBytes(reinterpret_cast<const void*>(ntAddress), &nt, sizeof(nt)) ||
        nt.Signature != IMAGE_NT_SIGNATURE || nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt.OptionalHeader.SizeOfImage != moduleInfo.SizeOfImage ||
        nt.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXCEPTION ||
        nt.FileHeader.NumberOfSections == 0 || nt.FileHeader.NumberOfSections > kMaxSections) {
        reason = "client.dll PE headers are not a trusted x64 image";
        return false;
    }

    const IMAGE_DATA_DIRECTORY exceptionDirectory =
        nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (exceptionDirectory.VirtualAddress == 0 ||
        exceptionDirectory.Size < sizeof(PeRuntimeFunction) ||
        exceptionDirectory.Size % sizeof(PeRuntimeFunction) != 0 ||
        exceptionDirectory.VirtualAddress >= moduleInfo.SizeOfImage ||
        exceptionDirectory.Size > moduleInfo.SizeOfImage - exceptionDirectory.VirtualAddress) {
        reason = "client.dll x64 function table is missing or malformed";
        return false;
    }

    const uintptr_t sectionTable = ntAddress + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) +
                                   nt.FileHeader.SizeOfOptionalHeader;
    bool foundText = false;
    for (WORD i = 0; i < nt.FileHeader.NumberOfSections; ++i) {
        IMAGE_SECTION_HEADER section = {};
        const uintptr_t sectionAddress = sectionTable + i * sizeof(IMAGE_SECTION_HEADER);
        if (!SafeCopyBytes(reinterpret_cast<const void*>(sectionAddress), &section, sizeof(section))) {
            reason = "client.dll section table unreadable";
            return false;
        }
        if (std::memcmp(section.Name, ".text", 5) != 0 ||
            (section.Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0) {
            continue;
        }
        const size_t virtualSize = std::max<size_t>(section.Misc.VirtualSize, section.SizeOfRawData);
        if (section.VirtualAddress >= moduleInfo.SizeOfImage ||
            virtualSize == 0 || virtualSize > moduleInfo.SizeOfImage - section.VirtualAddress) {
            reason = "client.dll executable section bounds invalid";
            return false;
        }
        const uintptr_t textAddress = base + section.VirtualAddress;
        if (!IsReadableRange(reinterpret_cast<const void*>(textAddress), virtualSize)) {
            reason = "client.dll executable section is not fully readable";
            return false;
        }
        out.base = base;
        out.textStart = textAddress;
        out.textSize = virtualSize;
        out.exceptionRva = exceptionDirectory.VirtualAddress;
        out.exceptionSize = exceptionDirectory.Size;
        out.timestamp = nt.FileHeader.TimeDateStamp;
        out.imageSize = nt.OptionalHeader.SizeOfImage;
        foundText = true;
        break;
    }
    if (!foundText) {
        reason = "client.dll executable .text section not found";
        return false;
    }
    return true;
}

bool ResolveUnwindRoot(const ImageText& image, PeRuntimeFunction item,
                       PeRuntimeFunction& root) {
    for (size_t depth = 0; depth < 32; ++depth) {
        if (item.beginAddress >= item.endAddress || item.endAddress > image.imageSize ||
            item.unwindInfoAddress == 0 || item.unwindInfoAddress > image.imageSize - 4)
            return false;
        uint8_t header[4] = {};
        if (!SafeCopyBytes(reinterpret_cast<const void*>(image.base + item.unwindInfoAddress),
                           header, sizeof(header)) || (header[0] & 7) != 1) return false;
        const unsigned flags = header[0] >> 3;
        if (!(flags & UNW_FLAG_CHAININFO)) { root = item; return true; }
        if (flags & (UNW_FLAG_EHANDLER | UNW_FLAG_UHANDLER)) return false;
        const size_t chainOffset = 4 + ((static_cast<size_t>(header[2]) + 1) & ~size_t{1}) * 2;
        if (chainOffset + sizeof(PeRuntimeFunction) > image.imageSize - item.unwindInfoAddress)
            return false;
        PeRuntimeFunction parent = {};
        if (!SafeCopyBytes(reinterpret_cast<const void*>(image.base + item.unwindInfoAddress + chainOffset),
                           &parent, sizeof(parent)) || parent.beginAddress >= item.beginAddress ||
            parent.endAddress > item.beginAddress) return false;
        item = parent;
    }
    return false;
}

// Resolve an exact x64 function extent from the PE exception directory. The
// candidate functions have stack frames and must have unwind entries; if they
// do not, runtime scanning fails closed instead of treating nearby bytes as
// proof of function membership.
bool FindRuntimeFunction(const ImageText& image, uintptr_t address,
                         FunctionRange& range) {
    range = {};
    if (address < image.base || address - image.base >= image.imageSize ||
        image.exceptionSize == 0 ||
        image.exceptionSize % sizeof(PeRuntimeFunction) != 0) return false;

    const uintptr_t table = image.base + image.exceptionRva;
    if (!IsReadableRange(reinterpret_cast<const void*>(table), image.exceptionSize))
        return false;
    const uint32_t targetRva = static_cast<uint32_t>(address - image.base);
    size_t low = 0;
    size_t high = image.exceptionSize / sizeof(PeRuntimeFunction);
    while (low < high) {
        const size_t middle = low + (high - low) / 2;
        PeRuntimeFunction item = {};
        const uintptr_t itemAddress = table + middle * sizeof(PeRuntimeFunction);
        if (!SafeCopyBytes(reinterpret_cast<const void*>(itemAddress), &item, sizeof(item)) ||
            item.beginAddress >= item.endAddress || item.endAddress > image.imageSize ||
            item.unwindInfoAddress == 0 ||
            item.unwindInfoAddress >= image.imageSize) return false;

        if (targetRva < item.beginAddress) {
            high = middle;
        } else if (targetRva >= item.endAddress) {
            low = middle + 1;
        } else {
            // MSVC can describe one contiguous function with chained entries
            // for its prologue/body/epilogue. Only merge adjacent records whose
            // validated unwind chain resolves to the same canonical root.
            PeRuntimeFunction root = {};
            if (!ResolveUnwindRoot(image, item, root)) return false;
            size_t first = middle;
            PeRuntimeFunction firstItem = item;
            while (firstItem.beginAddress != root.beginAddress) {
                if (first == 0) return false;
                PeRuntimeFunction preceding = {}, precedingRoot = {};
                if (!SafeCopyBytes(reinterpret_cast<const void*>(table + (--first) * sizeof(item)),
                                   &preceding, sizeof(preceding)) ||
                    preceding.endAddress != firstItem.beginAddress ||
                    !ResolveUnwindRoot(image, preceding, precedingRoot) ||
                    std::memcmp(&precedingRoot, &root, sizeof(root)) != 0) return false;
                firstItem = preceding;
            }
            if (std::memcmp(&firstItem, &root, sizeof(root)) != 0) return false;
            uint32_t end = item.endAddress;
            const size_t count = image.exceptionSize / sizeof(item);
            for (size_t next = middle + 1; next < count; ++next) {
                PeRuntimeFunction following = {}, followingRoot = {};
                if (!SafeCopyBytes(reinterpret_cast<const void*>(table + next * sizeof(item)),
                                   &following, sizeof(following))) return false;
                if (following.beginAddress != end) break;
                if (!ResolveUnwindRoot(image, following, followingRoot)) return false;
                if (std::memcmp(&followingRoot, &root, sizeof(root)) != 0) break;
                end = following.endAddress;
            }
            range.start = image.base + root.beginAddress;
            range.end = image.base + end;
            return true;
        }
    }
    return false;
}

struct UniqueMatch {
    uintptr_t address = 0;
    size_t count = 0;
};

UniqueMatch ScanPattern(uintptr_t start, size_t size, const char* signature) {
    UniqueMatch result;
    const std::vector<int> pattern = HudTextFixLogic::ParseSignature(signature ? signature : "");
    if (!start || pattern.empty() || pattern.size() > size ||
        !IsReadableRange(reinterpret_cast<const void*>(start), size)) return result;
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(start);
    result.count = HudTextFixLogic::CountPatternMatches(bytes, size, pattern);
    if (result.count != 1) return result;

    for (size_t i = 0; i <= size - pattern.size(); ++i) {
        bool match = true;
        for (size_t j = 0; j < pattern.size(); ++j) {
            if (pattern[j] != -1 && bytes[i + j] != static_cast<uint8_t>(pattern[j])) {
                match = false;
                break;
            }
        }
        if (match) {
            result.address = start + i;
            break;
        }
    }
    return result;
}

bool RequireUnique(uintptr_t start, size_t size, const char* signature,
                   const char* label, uintptr_t& address, std::string& reason) {
    const UniqueMatch found = ScanPattern(start, size, signature);
    if (!HudTextFixLogic::AcceptExactlyOneMatch(found.count)) {
        reason = std::string(label) + " signature match count=" +
                 std::to_string(found.count) + " (required exactly one)";
        return false;
    }
    address = found.address;
    return address != 0;
}

bool ResolveRipSlot(uintptr_t instruction, uintptr_t displacementOffset,
                    uintptr_t instructionLength, uintptr_t imageBase,
                    uint32_t imageSize, uintptr_t& slot) {
    int32_t displacement = 0;
    if (!SafeCopyBytes(reinterpret_cast<const void*>(instruction + displacementOffset),
                       &displacement, sizeof(displacement))) return false;
    const int64_t next = static_cast<int64_t>(instruction) + instructionLength;
    const int64_t resolved = next + displacement;
    const int64_t base = static_cast<int64_t>(imageBase);
    const int64_t lastPointerOffset = static_cast<int64_t>(imageSize) -
                                      static_cast<int64_t>(sizeof(void*));
    if (resolved < base || resolved - base > lastPointerOffset)
        return false;
    slot = static_cast<uintptr_t>(resolved);
    return IsReadableRange(reinterpret_cast<const void*>(slot), sizeof(void*));
}

bool ResolveDirectCallTarget(uintptr_t callInstruction, uintptr_t& target) {
    uint8_t opcode = 0;
    if (!SafeCopyBytes(reinterpret_cast<const void*>(callInstruction), &opcode, sizeof(opcode)) ||
        opcode != 0xE8) return false;
    int32_t displacement = 0;
    if (!SafeCopyBytes(reinterpret_cast<const void*>(callInstruction + 1),
                       &displacement, sizeof(displacement))) return false;
    const int64_t resolved = static_cast<int64_t>(callInstruction) + 5 + displacement;
    if (resolved <= 0) return false;
    target = static_cast<uintptr_t>(resolved);
    return true;
}

bool ReadFloatAt(const void* object, size_t offset, float& value) {
    return SafeReadAt(object, offset, &value, sizeof(value));
}

bool IsFiniteRange(float value, float minimum, float maximum) {
    return std::isfinite(value) && value >= minimum && value <= maximum;
}

bool DiscoverInlineSites(const ImageText& image, uintptr_t localization,
                         RuntimeSites& out, std::string& reason) {
    out.signatureChoice = "client64-game_text-inline-effects-v3";
    FunctionRange render, loop;
    if (!FindRuntimeFunction(image, localization, render) ||
        render.start < image.textStart || render.end > image.textStart + image.textSize) {
        reason = "inline localization candidate has no trusted x64 function extent";
        return false;
    }
    const size_t length = render.end - render.start;
    uintptr_t abi = 0, font = 0, metric = 0, measure = 0, draw = 0;
    // Registers below prove RCX=drawState, RDX=fontRenderer, R8=message and
    // XMM3=elapsed; the saved message and elapsed then feed the inline effects.
    if (!RequireUnique(render.start, length, kInlineAbiSignature, "inline renderer ABI", abi, reason) ||
        !RequireUnique(render.start, length, kInlineFontSignature, "inline font", font, reason) ||
        !RequireUnique(render.start, length, kInlineMetricSignature, "inline font height", metric, reason) ||
        !RequireUnique(render.start, length, kInlineMeasureSignature, "inline character width", measure, reason) ||
        !RequireUnique(render.start, length, kInlineBlendDrawSignature, "inline RGB blend/draw", draw, reason))
        return false;
    if (!(abi < localization && localization < font && font < measure && measure < metric && metric < draw)) {
        reason = "inline renderer instruction relationships are inconsistent";
        return false;
    }
    const char* required[] = {
        "0F B6 44 1E FF 3C 1F 76 04 3C 7F 75 05 C6 44 1E FF 00", // lookup-key normalization
        "F3 0F 11 B7 D0 02 00 00 41 8B DD C7 87 E8 02 00 00 01 00 00 00 4C 89 BF C8 02 00 00",
        "F3 41 0F 10 4F 10 E8 ?? ?? ?? ??", // y from message+10
        "F3 41 0F 10 4F 0C 48 98", // x from message+0C
        "45 38 6F 40 0F 84 ?? ?? ?? ??", // background flag+40
        "48 8B 8F C8 02 00 00 44 8B C8 45 0F B7 2C 24 44 8B D0 44 89 AF 00 03 00 00 44 8B D8 44 8B C0 8B 11 0F B6 59 04 44 0F B6 71 05 44 0F B6 79 06",
        kInlineFadeSignature, kInlineFadeOutSignature, kInlineTypewriterFadeSignature,
        kInlineColorSignature, kInlineFxSignature,
        "83 39 01 75 ?? BA 63 00 00 00 33 C9 FF 15 ?? ?? ?? ?? 83 F8 0A 7D ?? C7 87 08 03 00 00 00 00 80 3F",
        "44 8B 8F 04 03 00 00 41 81 F9 FF 00 00 00 7E ?? 41 B9 FF 00 00 00 EB ?? 45 85 C9 79 ?? 45 33 C9",
        "49 83 C4 02 3B B7 EC 02 00 00 0F 8C ?? ?? ?? ??" // UTF-16 effects traversal
    };
    for (const char* signature : required) {
        uintptr_t checked = 0;
        if (!RequireUnique(render.start, length, signature, "inline message/effect structure", checked, reason))
            return false;
    }
    // Both floating-point constants used by the fade and FX math must still
    // have the inspected values, not merely the same RIP-load opcodes.
    const char* constants[] = { "F3 44 0F 10 05 ?? ?? ?? ?? 0F 57 FF 89 87 D8 02 00 00",
                                "F3 0F 10 35 ?? ?? ?? ?? 0F B7 0E 41 8B C5 44 89 AF EC 02 00 00" };
    const float values[] = { 255.0f, 254.5f };
    for (size_t i = 0; i < 2; ++i) {
        uintptr_t load = 0, slot = 0;
        float value = 0;
        if (!RequireUnique(render.start, length, constants[i], "inline effect constant", load, reason) ||
            !ResolveRipSlot(load, i == 0 ? 5 : 4, i == 0 ? 9 : 8,
                            image.base, image.imageSize, slot) ||
            !SafeCopyBytes(reinterpret_cast<void*>(slot), &value, sizeof(value)) || value != values[i]) {
            reason = "inline effect constant changed";
            return false;
        }
    }
    uintptr_t call = 0, target = 0, array = 0;
    if (!RequireUnique(image.textStart, image.textSize, kInlineActiveCallSignature,
                       "inline active-message call", call, reason) ||
        !FindRuntimeFunction(image, call, loop) || loop.start < image.textStart ||
        loop.end > image.textStart + image.textSize || call + 24 > loop.end ||
        !ResolveDirectCallTarget(call + 19, target) || target != render.start ||
        !RequireUnique(loop.start, loop.end - loop.start,
            "48 8D B5 38 02 00 00 4C 8D BD B8 01 00 00 41 BD 10 00 00 00",
            "inline active-message arrays", array, reason) || array >= call) {
        reason = "inline active-message loop/call relationship changed";
        return false;
    }
    uintptr_t localizationSlot = 0, fontSlot = 0;
    if (!ResolveRipSlot(localization, 3, 7, image.base, image.imageSize, localizationSlot) ||
        !ResolveRipSlot(font + 11, 2, 6, image.base, image.imageSize, fontSlot)) {
        reason = "inline interface/font global slots do not resolve inside client.dll";
        return false;
    }
    out.renderFunction = render.start;
    out.localizationGlobalSlot = localizationSlot;
    out.defaultFontHandleSlot = fontSlot;
    reason = "accepted: unique interior localization, unwind entry, ABI/message/font structures, "
             "inline effects/constants and active-loop call target verified";
    return true;
}

} // namespace

bool DiscoverClientSites(HMODULE client, RuntimeSites& out, std::string& reason) {
    out = {};
    ImageText image;
    if (!ReadImageText(client, image, reason)) return false;
    out.peTimestamp = image.timestamp;
    out.imageSize = image.imageSize;
    out.signatureChoice = kSignatureChoice;

    const UniqueMatch renderEntry = ScanPattern(image.textStart, image.textSize, kRenderEntrySignature);
    const UniqueMatch inlineLocalization = ScanPattern(image.textStart, image.textSize, kInlineLocalizationSignature);
    if (inlineLocalization.count != 0) {
        if (inlineLocalization.count != 1 || renderEntry.count != 0) {
            reason = "ambiguous renderer structural profiles (required exactly one candidate)";
            return false;
        }
        return DiscoverInlineSites(image, inlineLocalization.address, out, reason);
    }
    if (!HudTextFixLogic::AcceptExactlyOneMatch(renderEntry.count) || !renderEntry.address) {
        reason = std::string("localized render-entry signature match count=") +
                 std::to_string(renderEntry.count) + " (required exactly one)";
        return false;
    }
    const uintptr_t renderFunction = renderEntry.address;
    FunctionRange renderRange;
    if (!FindRuntimeFunction(image, renderFunction, renderRange) ||
        renderRange.start != renderFunction ||
        renderRange.start < image.textStart ||
        renderRange.end > image.textStart + image.textSize) {
        reason = "localized renderer signature is not an exact x64 function entry";
        return false;
    }

    uintptr_t localizationPattern = 0;
    uintptr_t fontHandlePattern = 0;
    uintptr_t fontMetricPattern = 0;
    uintptr_t charMeasurePattern = 0;
    uintptr_t charDrawPattern = 0;
    const size_t handlerWindow = renderRange.end - renderFunction;
    if (!RequireUnique(renderFunction, handlerWindow, kLocalizationAndUtf8Signature,
                       "localization + UTF-8 conversion", localizationPattern, reason) ||
        !RequireUnique(renderFunction, handlerWindow, kFontHandleSignature,
                       "default font handle", fontHandlePattern, reason) ||
        !RequireUnique(renderFunction, handlerWindow, kFontMetricSignature,
                       "font-height vtable call", fontMetricPattern, reason) ||
        !RequireUnique(renderFunction, handlerWindow, kCharacterMeasureSignature,
                       "UTF-16 character measurement", charMeasurePattern, reason) ||
        !RequireUnique(renderFunction, handlerWindow, kCharacterDrawSignature,
                       "per-character draw call", charDrawPattern, reason)) {
        return false;
    }

    uintptr_t activeLoop = 0;
    const UniqueMatch activeLoopMatch = ScanPattern(image.textStart, image.textSize, kActiveLoopSignature);
    if (!HudTextFixLogic::AcceptExactlyOneMatch(activeLoopMatch.count) || !activeLoopMatch.address) {
        reason = std::string("active-message loop signature match count=") +
                 std::to_string(activeLoopMatch.count) + " (required exactly one)";
        return false;
    }
    activeLoop = activeLoopMatch.address;
    FunctionRange activeLoopRange;
    if (!FindRuntimeFunction(image, activeLoop, activeLoopRange) ||
        activeLoopRange.start != activeLoop ||
        activeLoopRange.start < image.textStart ||
        activeLoopRange.end > image.textStart + image.textSize) {
        reason = "active-message loop signature is not an exact x64 function entry";
        return false;
    }

    uintptr_t activeCall = 0;
    if (!RequireUnique(image.textStart, image.textSize, kActiveCallSiteSignature,
                       "active-message call-site", activeCall, reason)) return false;
    const size_t callInstructionOffset = 10; // Signature: LEA RCX, MOV R8, MOV RDX, CALL rel32.
    if (activeCall < activeLoopRange.start ||
        activeCall > activeLoopRange.end ||
        callInstructionOffset + 5 > activeLoopRange.end - activeCall) {
        reason = "candidate call site is not inside the uniquely matched active-message loop";
        return false;
    }
    uintptr_t callTarget = 0;
    if (!ResolveDirectCallTarget(activeCall + callInstructionOffset, callTarget) ||
        callTarget != renderFunction) {
        reason = "active-message call target does not resolve to the localized renderer candidate";
        return false;
    }

    uintptr_t localizationSlot = 0;
    // Validate the inspected effects path as well as its drawing entry. A
    // changed helper/call relationship must not silently use old effect math.
    const char* helperSignatures[] = { kFadeHelperSignature, kColorHelperSignature };
    const char* behaviorSignatures[] = { kFadeBehaviorSignature, kColorBehaviorSignature };
    const char* callSignatures[] = { "48 8D BD 00 04 00 00 E8 ?? ?? ?? ??",
                                    "89 83 00 03 00 00 E8 ?? ?? ?? ??" };
    const size_t callOffsets[] = { 7, 6 };
    for (size_t i = 0; i < 2; ++i) {
        uintptr_t helper = 0, call = 0, target = 0, behavior = 0;
        FunctionRange helperRange;
        if (!RequireUnique(image.textStart, image.textSize, helperSignatures[i],
                           "effect helper", helper, reason) ||
            !FindRuntimeFunction(image, helper, helperRange) || helperRange.start != helper ||
            !RequireUnique(helperRange.start, helperRange.end - helperRange.start, behaviorSignatures[i],
                           "effect behavior", behavior, reason) ||
            (i == 1 && !RequireUnique(helperRange.start, helperRange.end - helperRange.start,
                                     kColorBlendSignature, "effect RGB blending", behavior, reason)) ||
            !RequireUnique(renderFunction, handlerWindow, callSignatures[i],
                           "effect-helper call", call, reason) ||
            !ResolveDirectCallTarget(call + callOffsets[i], target) || target != helper) {
            reason = "effect helper structure or render-call relationship changed";
            return false;
        }
    }
    if (!ResolveRipSlot(localizationPattern, 3, 7, image.base, image.imageSize, localizationSlot)) {
        reason = "localization interface global slot does not resolve inside client.dll";
        return false;
    }
    // The font-handle signature's RIP-relative load is at +11: 8B 05 disp32.
    uintptr_t fontHandleSlot = 0;
    if (!ResolveRipSlot(fontHandlePattern + 11, 2, 6,
                        image.base, image.imageSize, fontHandleSlot)) {
        reason = "default font handle global slot does not resolve inside client.dll";
        return false;
    }

    out.renderFunction = renderFunction;
    out.localizationGlobalSlot = localizationSlot;
    out.defaultFontHandleSlot = fontHandleSlot;
    reason = "accepted: unique entry, unique localization/UTF conversion and font/draw structures, "
             "and active-loop call target verified";
    return true;
}

bool DiscoverTutorialSites(HMODULE client, const RuntimeSites& shared,
                          uintptr_t& titleSlot, uintptr_t& surfaceSlot, std::string& reason) {
    titleSlot = 0;
    surfaceSlot = 0;
    ImageText image;
    FunctionRange render, callback;
    if (!shared.renderFunction || !ReadImageText(client, image, reason) ||
        !FindRuntimeFunction(image, shared.renderFunction, render) ||
        render.start != shared.renderFunction) return false;
    // Whole inspected box branch, not just the background flag: padding,
    // x/y, fade alpha, RGBA bytes, dimensions, and the panel draw ABI. Only
    // relocation/direct-call displacements and local branch distances vary.
    const char* oldBox =
        "45 38 7D 40 0F 84 ?? ?? ?? ?? 44 8B 83 DC 02 00 00 45 8B C8 F3 41 0F 10 4D 0C "
        "66 41 0F 6E F6 0F 5B F6 F3 41 0F 59 75 44 E8 ?? ?? ?? ?? 44 8B 83 E0 02 00 00 "
        "F3 41 0F 10 4D 10 66 0F 6E C0 0F 5B C0 F3 0F 5C C6 F3 44 0F 2C F0 E8 ?? ?? ?? ?? "
        "F3 0F 10 25 ?? ?? ?? ?? 0F 28 C6 F3 0F 10 15 ?? ?? ?? ?? F3 0F 10 1D ?? ?? ?? ?? "
        "F3 0F 59 C4 66 0F 6E C8 0F 5B C9 F3 0F 5C C8 66 0F 6E 83 04 03 00 00 0F 5B C0 "
        "F3 44 0F 2C C9 F3 0F 5C D0 0F 57 C9 F3 0F 59 15 ?? ?? ?? ?? 0F 2F D1 72 ?? "
        "0F 28 CA F3 0F 5D CB 41 0F B6 45 48 F3 0F 58 F6 4C 8B 5B 50 48 8D 4B 50 "
        "88 85 58 0C 00 00 45 8B C6 41 0F B6 45 49 88 85 59 0C 00 00 41 0F B6 45 4A "
        "88 85 5A 0C 00 00 41 0F B6 45 4B 44 88 7C 24 40 F3 0F 11 5C 24 38 66 0F 6E C0 "
        "0F 5B C0 F3 0F 59 C1 0F 28 CE F3 0F 59 CC F3 0F 2C C0 66 0F 6E 83 E0 02 00 00 "
        "0F 5B C0 88 85 5B 0C 00 00 8B 85 58 0C 00 00 89 44 24 30 F3 0F 58 C8 F3 44 0F 2C D1 "
        "66 0F 6E 8B DC 02 00 00 0F 5B C9 44 89 54 24 28 F3 0F 58 CE F3 0F 2C D1 "
        "89 54 24 20 48 8B D6 41 FF 93 00 04 00 00";
    const char* newBox =
        "45 38 6F 40 0F 84 ?? ?? ?? ?? 44 8B 87 DC 02 00 00 45 8B C8 F3 41 0F 10 4F 0C "
        "66 41 0F 6E F6 0F 5B F6 F3 41 0F 59 77 44 E8 ?? ?? ?? ?? 44 8B 87 E0 02 00 00 "
        "F3 41 0F 10 4F 10 66 0F 6E C0 0F 5B C0 F3 0F 5C C6 F3 0F 2C D8 E8 ?? ?? ?? ?? "
        "0F 28 C6 66 0F 6E C8 F3 0F 59 05 ?? ?? ?? ?? 0F 5B C9 F3 0F 5C C8 41 0F 28 C0 "
        "F3 44 0F 2C C9 66 0F 6E 8F 04 03 00 00 0F 5B C9 F3 0F 5C C1 F3 0F 10 0D ?? ?? ?? ?? "
        "F3 0F 59 05 ?? ?? ?? ?? 0F 2F C7 72 ?? 0F 28 F8 F3 0F 5D F9 41 0F B6 47 48 "
        "48 8D 4F 50 4C 8B 19 44 8B C3 88 85 A8 0C 00 00 41 0F B6 47 49 88 85 A9 0C 00 00 "
        "41 0F B6 47 4A 88 85 AA 0C 00 00 41 0F B6 47 4B 44 88 6C 24 40 F3 0F 11 4C 24 38 "
        "66 0F 6E C0 0F 5B C0 F3 0F 59 C7 F3 0F 2C C0 66 0F 6E 87 E0 02 00 00 0F 5B C0 "
        "88 85 AB 0C 00 00 8B 85 A8 0C 00 00 89 44 24 30 F3 0F 58 C6 F3 0F 58 F6 "
        "F3 44 0F 2C D0 66 0F 6E 87 DC 02 00 00 0F 5B C0 44 89 54 24 28 F3 0F 58 F0 "
        "F3 0F 2C D6 89 54 24 20 49 8B D4 41 FF 93 00 04 00 00";
    const bool inlined = std::strcmp(shared.signatureChoice, "client64-game_text-inline-effects-v3") == 0;
    uintptr_t box = 0, lookup = 0;
    if (!RequireUnique(render.start, render.end - render.start, inlined ? newBox : oldBox,
                       "tutorial complete native box branch", box, reason) ||
        !RequireUnique(image.textStart, image.textSize,
            "40 53 48 83 EC 20 48 8B 52 18 48 8B D9 48 83 7A 18 10 72 03 48 8B 12 "
            "80 3A 23 48 8B 0D ?? ?? ?? ?? 48 8B 01 75 03 48 FF C2 FF 50 58 "
            "48 8B D0 48 8B CB 48 83 C4 20 5B E9 ?? ?? ?? ??",
            "named HudText callback/title lookup", lookup, reason) ||
        !FindRuntimeFunction(image, lookup, callback) || callback.start != lookup) return false;
    const char* anchors[] = {
        "48 89 5C 24 20 48 89 4C 24 08 57 48 83 EC 50 48 8B 0D ?? ?? ?? ?? 41 8B D9 0F 29 74 24 40 41 8B "
        "F8 0F 28 F1 0F 2E 35 ?? ?? ?? ?? 48 8B 01 75 1F 4C 8D 44 24 24 48 8D 54 24 68 FF 90 C0 00 00 00 "
        "8B 44 24 68 2B C7 99 2B C2 D1 F8 8B D8 EB 68 0F 57 C0 0F 2F F0 73 3F 4C 8D 44 24 28 48 8D 54 24 "
        "70 FF 90 C0 00 00 00 F3 0F 58 35 ?? ?? ?? ?? 66 0F 6E 44 24 70 0F 57 D2 66 0F 6E CB F3 0F E6 C0 "
        "F3 0F 5A D6 F3 0F E6 C9 F2 0F 59 D0 F2 0F 5C D1 F2 0F 2C DA EB 21 4C 8D 44 24 2C 48 8D 54 24 60 "
        "FF 90 C0 00 00 00 66 0F 6E 44 24 60 0F 5B C0 F3 0F 59 C6 F3 0F 2C D8 48 8B 0D ?? ?? ?? ?? 4C 8D "
        "44 24 30 48 8D 54 24 20 48 8B 01 FF 90 C0 00 00 00 8D 04 3B 3B 44 24 20 7E 30 48 8B 0D ?? ?? ?? "
        "?? 4C 8D 44 24 70 48 8D 54 24 68 48 8B 01 FF 90 C0 00 00 00 8B 44 24 68 2B C7 48 8B 5C 24 78 0F "
        "28 74 24 40 48 83 C4 50 5F C3 0F 28 74 24 40 33 C0 85 DB 0F 48 D8 8B C3 48 8B 5C 24 78 48 83 C4 50 5F C3",
        "48 89 4C 24 08 53 57 48 83 EC 48 48 8B 0D ?? ?? ?? ?? 41 8B F8 0F 29 74 24 30 0F 28 F1 0F 2E 35 "
        "?? ?? ?? ?? 48 8B 01 75 2C 4C 8D 44 24 68 48 8D 54 24 20 FF 90 C0 00 00 00 8B 44 24 68 2B C7 66 "
        "0F 6E C0 F3 0F E6 C0 F2 0F 59 05 ?? ?? ?? ?? F2 0F 2C D8 EB 68 0F 57 C0 0F 2F F0 73 3F 4C 8D 44 "
        "24 70 48 8D 54 24 24 FF 90 C0 00 00 00 F3 0F 58 35 ?? ?? ?? ?? 66 0F 6E 44 24 70 0F 57 D2 F3 0F "
        "E6 C0 F3 0F 5A D6 66 0F 6E CF F3 0F E6 C9 F2 0F 59 D0 F2 0F 5C D1 F2 0F 2C DA EB 21 4C 8D 44 24 "
        "60 48 8D 54 24 28 FF 90 C0 00 00 00 66 0F 6E 44 24 60 0F 5B C0 F3 0F 59 C6 F3 0F 2C D8 48 8B 0D "
        "?? ?? ?? ?? 4C 8D 44 24 78 48 8D 54 24 2C 48 8B 01 FF 90 C0 00 00 00 8D 04 3B 3B 44 24 78 7E 2C "
        "48 8B 0D ?? ?? ?? ?? 4C 8D 44 24 68 48 8D 54 24 70 48 8B 01 FF 90 C0 00 00 00 8B 44 24 68 2B C7 "
        "0F 28 74 24 30 48 83 C4 48 5F 5B C3 0F 28 74 24 30 33 C0 85 DB 0F 48 D8 8B C3 48 83 C4 48 5F 5B C3"
    };
    uintptr_t surface = 0;
    for (size_t i = 0; i < 2; ++i) {
        uintptr_t helper = 0, target = 0;
        FunctionRange extent;
        if (!RequireUnique(image.textStart, image.textSize, anchors[i],
                           "tutorial complete native anchor helper", helper, reason) ||
            !FindRuntimeFunction(image, helper, extent) || extent.start != helper ||
            !ResolveDirectCallTarget(box + (i == 0 ? 40 : inlined ? 73 : 74), target) || target != helper)
            return false;
        uintptr_t screenSlot = 0;
        if (!ResolveRipSlot(helper + (i == 0 ? 15 : 11), 3, 7,
            image.base, image.imageSize, screenSlot) || (surface && surface != screenSlot)) return false;
        surface = screenSlot;
        const size_t screenLoads[] = {i == 0 ? 183u : 189u, i == 0 ? 218u : 224u};
        for (size_t offset : screenLoads) {
            uintptr_t repeated = 0;
            if (!ResolveRipSlot(helper + offset, 3, 7, image.base, image.imageSize, repeated) ||
                repeated != surface) return false;
        }
        // x/y use -1.0 for centering and +1.0 for far-edge normalization.
        const size_t compare = i == 0 ? 36 : 29;
        const size_t add = i == 0 ? 103 : 109;
        uintptr_t slot = 0;
        float value = 0;
        if (!ResolveRipSlot(helper + compare, 3, 7, image.base, image.imageSize, slot) ||
            !SafeCopyBytes(reinterpret_cast<void*>(slot), &value, 4) || value != -1.0f ||
            !ResolveRipSlot(helper + add, 4, 8, image.base, image.imageSize, slot) ||
            !SafeCopyBytes(reinterpret_cast<void*>(slot), &value, 4) || value != 1.0f) return false;
        if (i == 1) {
            double half = 0;
            if (!ResolveRipSlot(helper + 71, 4, 8, image.base, image.imageSize, slot) ||
                !SafeCopyBytes(reinterpret_cast<void*>(slot), &half, 8) || half != 0.5) return false;
        }
    }
    // Verify the actual constants behind each wildcarded box RIP operand.
    const size_t offsetsOld[] = {79, 90, 98, 144};
    const size_t offsetsNew[] = {85, 124, 132};
    const float valuesOld[] = {0.5f, 255.0f, 1.0f, 0.0039215689f};
    const float valuesNew[] = {0.5f, 1.0f, 0.0039215689f};
    const size_t* offsets = inlined ? offsetsNew : offsetsOld;
    const float* values = inlined ? valuesNew : valuesOld;
    for (size_t i = 0; i < (inlined ? 3u : 4u); ++i) {
        uintptr_t constant = 0;
        float value = 0;
        if (!ResolveRipSlot(box + offsets[i], 4, 8, image.base, image.imageSize, constant) ||
            !SafeCopyBytes(reinterpret_cast<void*>(constant), &value, 4) || value != values[i]) {
            reason = "tutorial box padding/alpha constant changed";
            return false;
        }
    }
    uintptr_t slot = 0;
    if (!ResolveRipSlot(lookup + 26, 3, 7, image.base, image.imageSize, slot)) {
        reason = "named-title interface slot invalid";
        return false;
    }
    // Prove the parameterized HudMsg source table and its title-name field.
    // Those objects also round-trip through the title interface: excluding
    // them is essential, even when body/localization/style match a tutorial.
    uintptr_t network = 0, names = 0, networkSlot = 0;
    const char* networkLookup = inlined ?
        "44 8B 42 20 4C 8D 35 ?? ?? ?? ?? 48 8B FA B8 AB AA AA AA 41 F7 E0 "
        "48 8B F1 48 8B 0D ?? ?? ?? ?? C1 EA 02 8D 04 52 03 C0 44 2B C0 "
        "48 8B 01 49 63 E8 49 8B 14 EE FF 50 58" :
        "44 8B 42 20 4C 8D 35 ?? ?? ?? ?? 48 8B FA B8 AB AA AA AA 41 F7 E0 "
        "48 8B E9 48 8B 0D ?? ?? ?? ?? C1 EA 02 8D 04 52 03 C0 44 2B C0 "
        "48 8B 01 49 63 F0 49 8B 14 F6 FF 50 58";
    if (!RequireUnique(image.textStart, image.textSize, networkLookup,
        "parameterized HudMsg six-source lookup", network, reason) ||
        !ResolveRipSlot(network + 4, 3, 7, image.base, image.imageSize, names) ||
        !ResolveRipSlot(network + 25, 3, 7, image.base, image.imageSize, networkSlot) || networkSlot != slot)
        return false;
    FunctionRange networkRange;
    uintptr_t assignment = 0;
    if (!FindRuntimeFunction(image, network, networkRange) ||
        !RequireUnique(networkRange.start, networkRange.end - networkRange.start,
            inlined ? "49 8B 04 EE 48 89 43 30 48 8B 57 18 48 83 7A 18 10 72 03 48 8B 12" :
                      "49 8B 04 F6 48 89 43 30 48 8B 57 18 48 83 7A 18 10 72 03 48 8B 12",
            "parameterized source name at message+30", assignment, reason)) return false;
    uintptr_t enqueueCall = 0, enqueueTarget = 0, nameRead = 0;
    int32_t enqueueJump = 0;
    FunctionRange enqueue;
    if (!RequireUnique(networkRange.start, networkRange.end - networkRange.start,
            inlined ? "48 8B D3 48 8B CE E8 ?? ?? ?? ??" : "48 8B D3 48 8B CD E8 ?? ?? ?? ??",
            "parameterized enqueue call", enqueueCall, reason) ||
        !ResolveDirectCallTarget(enqueueCall + 6, enqueueTarget) ||
        !SafeCopyBytes(reinterpret_cast<const void*>(lookup + 56), &enqueueJump, sizeof(enqueueJump)) ||
        static_cast<int64_t>(lookup + 60) + enqueueJump != static_cast<int64_t>(enqueueTarget) ||
        !FindRuntimeFunction(image, enqueueTarget, enqueue) || enqueue.start != enqueueTarget ||
        !RequireUnique(enqueue.start, enqueue.end - enqueue.start,
            "8B FB 48 8B 0E 48 85 C9 74 12 49 8B 56 50 48 8B 49 30 FF 15 ?? ?? ?? ?? 85 C0",
            "shared enqueue named-title field read at +30", nameRead, reason)) {
        reason = "named/parameterized enqueue relationship or title-name layout changed";
        return false;
    }
    for (size_t i = 0; i < 6; ++i) {
        const char* name = nullptr;
        std::string actual;
        if (!SafeCopyBytes(reinterpret_cast<const void*>(names + i * sizeof(void*)), &name, sizeof(name)) ||
            !SafeReadCString(name, actual, 32) || actual != "__NETMESSAGE__" + std::to_string(i + 1)) {
            reason = "parameterized source identities changed";
            return false;
        }
    }
    titleSlot = slot;
    surfaceSlot = surface;
    reason = "named HudText lookup and complete native box ABI/fields/constants verified";
    return true;
}

bool IsEnabled() {
    if (!Renderer::m_CSInitialized.load(std::memory_order_acquire)) return false;
    EnterCriticalSection(&Renderer::m_CS);
    const bool enabled = !Renderer::m_ShuttingDown.load(std::memory_order_acquire) &&
                         g_Config.hud_text_fix_enabled;
    LeaveCriticalSection(&Renderer::m_CS);
    return enabled;
}

bool CaptureMessage(void* messageObject,
                    const std::string& token,
                    const std::string& localizedText,
                    float elapsed,
                    int fontHeight,
                     HudTextMessage& out, bool allowBackground) {
    out = {};
    if (!messageObject ||
        localizedText.empty() || localizedText.size() > kMaxLocalizedBytes) {
        return false;
    }

    const uintptr_t identity = reinterpret_cast<uintptr_t>(messageObject);
    if (identity > UINTPTR_MAX - 0x4C) return false;

    // game_text fields copied by the verified message-construction routine:
    // effect +00, colors +04/+08, x/y +0C/+10, fade-in/out +14/+18,
    // hold +1C, and per-character FX time +20. The full token/display string
    // lives at +38. No example spawn values are used here.
    int32_t effect = -1;
    uint32_t color1 = 0;
    uint32_t color2 = 0;
    float x = 0.0f, y = 0.0f, fadeIn = 0.0f, fadeOut = 0.0f;
    float holdTime = 0.0f, fxTime = 0.0f;
    if (!SafeReadAt(messageObject, 0x00, &effect, sizeof(effect)) ||
        !SafeReadAt(messageObject, 0x04, &color1, sizeof(color1)) ||
        !SafeReadAt(messageObject, 0x08, &color2, sizeof(color2)) ||
        !ReadFloatAt(messageObject, 0x0C, x) ||
        !ReadFloatAt(messageObject, 0x10, y) ||
        !ReadFloatAt(messageObject, 0x14, fadeIn) ||
        !ReadFloatAt(messageObject, 0x18, fadeOut) ||
        !ReadFloatAt(messageObject, 0x1C, holdTime) ||
        !ReadFloatAt(messageObject, 0x20, fxTime)) {
        return false;
    }

    // This target path uses the default game font. A non-empty override is a
    // different renderer configuration; leave it to the engine rather than
    // guessing its metrics or silently changing its appearance.
    const char* fontOverride = nullptr;
    if (!SafeReadAt(messageObject, 0x28, &fontOverride, sizeof(fontOverride))) return false;
    if (fontOverride) {
        std::string fontName;
        if (!SafeReadCString(fontOverride, fontName, 256) || !fontName.empty()) return false;
    }
    uint8_t background = 0;
    if (!SafeReadAt(messageObject, 0x40, &background, sizeof(background)) ||
        (background && !allowBackground))
        return false; // Background panel styling is still owned by the engine.

    out.identity = identity;
    out.token = token;
    out.localizedText = localizedText;
    out.effect = effect;
    out.x = x;
    out.y = y;
    out.fadeIn = fadeIn;
    out.fadeOut = fadeOut;
    out.holdTime = holdTime;
    out.fxTime = fxTime;
    out.elapsed = elapsed;
    out.fontHeight = fontHeight;
    out.color1 = color1;
    out.color2 = color2;
    return true;
}

bool IsSupportedMessage(const HudTextMessage& message) {
    return !HudTextFixLogic::IsNoVrIconStream(message.localizedText) &&
        message.localizedText.size() <= kMaxLocalizedBytes &&
        HudTextFixLogic::IsValidUtf8(message.localizedText) &&
        (message.effect != 2 || HudTextFixLogic::IsValidBmpUtf8(message.localizedText)) &&
        HudTextFixLogic::IsSupportedEffect(message.effect) &&
        IsFiniteRange(message.x, -1.0f, 1.0f) && IsFiniteRange(message.y, -1.0f, 1.0f) &&
        IsFiniteRange(message.fadeIn, 0.0f, 60.0f) &&
        IsFiniteRange(message.fadeOut, 0.0f, 60.0f) &&
        IsFiniteRange(message.holdTime, 0.0f, 300.0f) &&
        IsFiniteRange(message.fxTime, 0.0f, 10.0f) &&
        IsFiniteRange(message.elapsed, 0.0f, 3600.0f) &&
        message.fontHeight >= 1 && message.fontHeight <= 256;
}

bool TryReplace(const HudTextMessage& message) {
    if (message.tutorial) return false; // Tutorial routing has its own independent opt-in.
    // Coverage in the replacement font cannot prove that ASCII/Latin-1 glyphs
    // have the engine's icon meaning. Check before preparing any texture, and
    // retire a previous prose snapshot if this object has been reused for icons.
    if (HudTextFixLogic::IsNoVrIconStream(message.localizedText)) {
        Renderer::ClearHudText(message.identity);
        return false;
    }
    const bool validText = message.localizedText.size() <= kMaxLocalizedBytes &&
        HudTextFixLogic::IsValidUtf8(message.localizedText) &&
        (message.effect != 2 || HudTextFixLogic::IsValidBmpUtf8(message.localizedText));
    const bool validFields = HudTextFixLogic::IsSupportedEffect(message.effect) &&
        IsFiniteRange(message.x, -1.0f, 1.0f) && IsFiniteRange(message.y, -1.0f, 1.0f) &&
        IsFiniteRange(message.fadeIn, 0.0f, 60.0f) &&
        IsFiniteRange(message.fadeOut, 0.0f, 60.0f) &&
        IsFiniteRange(message.holdTime, 0.0f, 300.0f) &&
        IsFiniteRange(message.fxTime, 0.0f, 10.0f) &&
        IsFiniteRange(message.elapsed, 0.0f, 3600.0f) &&
        message.fontHeight >= 1 && message.fontHeight <= 256;
    size_t utf16Units = 0;
    const bool validLength = HudTextFixLogic::CountUtf16CodeUnits(message.localizedText, utf16Units) &&
                             utf16Units > 0 && utf16Units <= 1023;

    if (!IsEnabled() || !validText || !validFields || !validLength) {
        Renderer::ClearHudText(message.identity);
        return false;
    }

    const bool prepared = Renderer::TrySetHudText(message);
    const HudTextFixLogic::SuppressionGate gate = {
        IsEnabled(),
        validText,
        HudTextFixLogic::IsSupportedEffect(message.effect),
        prepared, // Texture preparation includes shaped glyph coverage checks.
        prepared
    };
    if (!HudTextFixLogic::ShouldSuppress(gate)) {
        Renderer::ClearHudText(message.identity);
        return false;
    }
    return true;
}

void Clear(uintptr_t messageIdentity) {
    Renderer::ClearHudText(messageIdentity);
}

} // namespace HudTextFix
