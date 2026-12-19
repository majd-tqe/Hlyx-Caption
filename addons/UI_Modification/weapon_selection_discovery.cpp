/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "weapon_selection_text_fix.h"
#include "hud_text_fix_logic.h"
#include <Psapi.h>
#include <algorithm>
#include <cstring>

namespace WeaponSelectionTextFix {
namespace {
bool Copy(uintptr_t at, void* to, size_t n) {
    if (!at || at > UINTPTR_MAX - n) return false;
    __try { std::memcpy(to, reinterpret_cast<void*>(at), n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool Readable(uintptr_t at, size_t n) {
    if (!at || at > UINTPTR_MAX - n) return false;
    const uintptr_t end = at + n;
    while (at < end) {
        MEMORY_BASIC_INFORMATION m{};
        if (!VirtualQuery(reinterpret_cast<void*>(at), &m, sizeof(m)) || m.State != MEM_COMMIT ||
            (m.Protect & (PAGE_GUARD | PAGE_NOACCESS))) return false;
        const DWORD p = m.Protect & 0xff;
        if (p != PAGE_READONLY && p != PAGE_READWRITE && p != PAGE_WRITECOPY &&
            p != PAGE_EXECUTE_READ && p != PAGE_EXECUTE_READWRITE && p != PAGE_EXECUTE_WRITECOPY) return false;
        const uintptr_t next = reinterpret_cast<uintptr_t>(m.BaseAddress) + m.RegionSize;
        if (next <= at) return false;
        at = (std::min)(next, end);
    }
    return true;
}
struct Image {
    uintptr_t base = 0, text = 0;
    size_t size = 0, textSize = 0;
    IMAGE_DATA_DIRECTORY exception{};
    std::vector<IMAGE_SECTION_HEADER> sections;
    bool Within(uintptr_t at, size_t n) const {
        return at >= base && n <= size && at - base <= size - n;
    }
    bool Read(uintptr_t at, void* to, size_t n) const {
        return Within(at, n) && Copy(at, to, n);
    }
};
struct Range { uintptr_t begin = 0, end = 0; };
bool Root(const Image& im, RUNTIME_FUNCTION item, RUNTIME_FUNCTION& root) {
    for (int depth = 0; depth < 32; ++depth) {
        if (item.BeginAddress >= item.EndAddress || item.EndAddress > im.size || !item.UnwindData) return false;
        uint8_t h[4]{};
        if (!im.Read(im.base + item.UnwindData, h, 4) || (h[0] & 7) != 1) return false;
        const unsigned flags = h[0] >> 3;
        if (!(flags & UNW_FLAG_CHAININFO)) { root = item; return true; }
        if (flags & (UNW_FLAG_EHANDLER | UNW_FLAG_UHANDLER)) return false;
        RUNTIME_FUNCTION parent{};
        if (!im.Read(im.base + item.UnwindData + 4 + ((size_t(h[2]) + 1) & ~size_t(1)) * 2,
                     &parent, sizeof(parent)) || parent.BeginAddress >= item.BeginAddress ||
                     parent.EndAddress > item.BeginAddress) return false;
        item = parent;
    }
    return false;
}
bool Extent(const Image& im, uintptr_t at, Range& out) {
    if (!im.Within(at, 1)) return false;
    const size_t count = im.exception.Size / sizeof(RUNTIME_FUNCTION);
    size_t lo = 0, hi = count;
    RUNTIME_FUNCTION item{}, root{};
    while (lo < hi) {
        const size_t i = lo + (hi - lo) / 2;
        if (!im.Read(im.base + im.exception.VirtualAddress + i * sizeof(item), &item, sizeof(item))) return false;
        if (at - im.base < item.BeginAddress) hi = i;
        else if (at - im.base >= item.EndAddress) lo = i + 1;
        else {
            if (!Root(im, item, root)) return false;
            size_t first = i;
            RUNTIME_FUNCTION prev = item;
            while (prev.BeginAddress != root.BeginAddress) {
                if (!first) return false;
                RUNTIME_FUNCTION r{}, p{};
                if (!im.Read(im.base + im.exception.VirtualAddress + (--first) * sizeof(p), &p, sizeof(p)) ||
                    p.EndAddress != prev.BeginAddress || !Root(im, p, r) ||
                    std::memcmp(&r, &root, sizeof(r))) return false;
                prev = p;
            }
            if (std::memcmp(&prev, &root, sizeof(root))) return false;
            uint32_t end = item.EndAddress;
            for (size_t next = i + 1; next < count; ++next) {
                RUNTIME_FUNCTION r{}, p{};
                if (!im.Read(im.base + im.exception.VirtualAddress + next * sizeof(p), &p, sizeof(p))) return false;
                if (p.BeginAddress != end) break;
                if (!Root(im, p, r)) return false;
                if (std::memcmp(&r, &root, sizeof(r))) break;
                end = p.EndAddress;
            }
            out = {im.base + root.BeginAddress, im.base + end};
            return out.begin >= im.text && out.end <= im.text + im.textSize;
        }
    }
    return false;
}
uintptr_t Unique(uintptr_t at, size_t n, const char* signature) {
    const auto pattern = HudTextFixLogic::ParseSignature(signature);
    if (pattern.empty() || pattern.size() > n) return 0;
    const auto* data = reinterpret_cast<const uint8_t*>(at);
    if (HudTextFixLogic::CountPatternMatches(data, n, pattern) != 1) return 0;
    for (size_t i = 0; i <= n - pattern.size(); ++i) {
        bool match = true;
        for (size_t j = 0; j < pattern.size(); ++j)
            if (pattern[j] >= 0 && data[i+j] != pattern[j]) { match = false; break; }
        if (match) return at + i;
    }
    return 0;
}
uintptr_t Rip(const Image& im, uintptr_t at, size_t offset, size_t length) {
    int32_t d = 0;
    if (!im.Read(at + offset, &d, 4)) return 0;
    const uintptr_t value = at + length + d;
    return im.Within(value, 8) ? value : 0;
}
// All fixed bytes below were compared against both actual DLLs. RVAs are
// evidence in the compatibility report only, never installation inputs.
struct Profile {
    const char* name; const char* entry; const char* localize;
    const char* convert; const char* measure; const char* anchor;
    const char* scan; const char* draw; const char* paintAbi; const char* callAbi;
    size_t callOffset;
};
const Profile profiles[] = {
 {"client64-weapon-selection-2020",
  "40 55 56 41 54 41 55 41 56 48 8D AC 24 50 FF FF FF 48 81 EC B0 01 00 00",
  "48 8B 48 10 48 8D 3D ?? ?? ?? ?? 48 85 C9 48 8B D7 48 0F 45 D1 48 8B 0D ?? ?? ?? ?? 4C 8B 01 41 FF 50 78 41 B9 04 00 00 00 48 8D 54 24 60 41 B8 00 01 00 00",
  "49 8B 46 10 48 85 C0 48 0F 45 F8 48 8B CF FF 15 ?? ?? ?? ?? 48 8B 06 8B D3 48 8B CE FF 90 C0 00 00 00 48 8B 06 48 8B CE 41 8B 95 14 02 00 00 FF 50 68",
  "48 8B 06 41 8B 95 14 02 00 00 44 0F B7 C1 48 8B CE FF 90 B8 01 00 00",
  "F3 41 0F 2C 8D 64 02 00 00 48 8B 06 F3 41 0F 10 8D 2C 02 00 00 03 8D 08 01 00 00 66 41 0F 6E C6 44 8B C1 0F 5B C0 89 8D F8 00 00 00 48 8B CE F3 0F 5C C8 66 0F 6E 85 00 01 00 00 0F 5B C0 F3 41 0F 59 CA F3 0F 58 C8 F3 0F 2C D1 FF 90 D0 00 00 00",
  "66 41 0F 6E C4 4C 8D 74 24 60 0F 5B C0 F3 41 0F 59 85 A4 02 00 00 F3 44 0F 2C F8",
  "66 83 FA 0D 74 12 48 8B 06 45 33 C0 48 8B CE FF 90 E0 00 00 00 41 FF CF 49 83 C6 02 45 85 FF",
  "48 8B 41 A0 48 83 C1 A0 FF 50 78",
  "44 89 7C 24 30 48 8D 4E A0 4C 8B C2 C7 44 24 28 00 00 00 00 49 8B D5 44 89 64 24 20 E8 ?? ?? ?? ??", 28},
 {"client64-weapon-selection-2026",
  "48 8B C4 48 89 58 10 48 89 70 18 44 88 48 20 55 57 41 54 41 55 41 57 48 8D A8 28 FF FF FF 48 81 EC B0 01 00 00",
  "4C 8B 40 10 48 8D 35 ?? ?? ?? ?? 48 8B 0D ?? ?? ?? ?? 4D 85 C0 48 8B 11 4C 8B 4A 78 48 8B D6 49 0F 45 D0 41 FF D1 48 8D 54 24 60 41 B9 04 00 00 00 41 B8 00 01 00 00",
  "49 8B 46 10 48 85 C0 48 0F 45 F0 48 8B CE FF 15 ?? ?? ?? ?? 48 8B 07 8B D3 48 8B CF FF 90 C0 00 00 00 48 8B 07 48 8B CF 41 8B 95 14 02 00 00 FF 50 68",
  "48 8B 07 41 8B 95 14 02 00 00 44 0F B7 C1 48 8B CF FF 90 B8 01 00 00",
  "F3 41 0F 2C 8D 64 02 00 00 48 8B 07 F3 41 0F 10 8D 2C 02 00 00 03 8D 08 01 00 00 66 0F 6E C3 44 8B C1 0F 5B C0 89 8D F8 00 00 00 48 8B CF F3 0F 5C C8 66 0F 6E 85 00 01 00 00 0F 5B C0 F3 41 0F 59 CA F3 0F 58 C8 F3 0F 2C D1 FF 90 D0 00 00 00",
  "66 41 0F 6E C4 4C 8D 74 24 60 0F 5B C0 F3 41 0F 59 85 A4 02 00 00 F3 44 0F 2C F8",
  "66 83 FA 0D 74 12 48 8B 07 45 33 C0 48 8B CF FF 90 E0 00 00 00 41 FF CF 49 83 C6 02 45 85 FF",
  "48 8B 41 A0 48 83 C1 A0 FF 50 78",
  "89 4C 24 38 48 8D 4D A0 89 54 24 30 49 8B D4 44 89 6C 24 28 44 89 7C 24 20 E8 ?? ?? ?? ??", 25}
};
// RTTI: x64 CompleteObjectLocator, offset +60h VGUI secondary base,
// type descriptor name, self RVA, and slot 107 paint. No presumed vtable RVA.
bool VerifyRtti(const Image& im, uintptr_t box, const Profile& profile,
                uintptr_t& paint, uintptr_t& table) {
    size_t count = 0;
    for (const auto& section : im.sections) {
        if (std::memcmp(section.Name, ".rdata", 6)) continue;
        const uintptr_t start = im.base + section.VirtualAddress;
        const size_t n = section.Misc.VirtualSize;
        for (size_t offset = 0; offset + 8 + 108 * 8 <= n; offset += 8) {
            uintptr_t col = 0;
            uint32_t fields[6]{};
            if (!im.Read(start + offset, &col, 8) || !im.Read(col, fields, sizeof(fields)) ||
                fields[0] != 1 || fields[1] != 0x60 || fields[2] != 0 ||
                im.base + fields[5] != col) continue;
            constexpr char name[] = ".?AVCHudWeaponSelection@@";
            char actual[sizeof(name)]{};
            if (!im.Read(im.base + fields[3] + 16, actual, sizeof(actual)) ||
                std::memcmp(actual, name, sizeof(name))) continue;
            uintptr_t candidate = 0;
            Range range;
            if (!im.Read(start + offset + 8 + 107 * 8, &candidate, 8) ||
                !Extent(im, candidate, range) || range.begin != candidate) continue;
            const size_t length = range.end - range.begin;
            // Distinct register profiles and complete argument stores are proved
            // separately below; do not assume every E8 byte is an instruction.
            if (!Unique(range.begin, length, profile.paintAbi)) continue;
            uintptr_t call = Unique(range.begin, length, profile.callAbi);
            if (!call || !profile.callOffset) continue;
            int32_t displacement = 0;
            if (!im.Read(call + profile.callOffset + 1, &displacement, 4) ||
                call + profile.callOffset + 5 + displacement != box) continue;
            ++count; paint = candidate; table = start + offset + 8;
        }
    }
    return count == 1;
}
bool Discover(HMODULE client, RuntimeSites& accepted, std::string& reason) {
    Image im;
    MODULEINFO info{};
    if (!client || !GetModuleInformation(GetCurrentProcess(), client, &info, sizeof(info))) return false;
    im.base = reinterpret_cast<uintptr_t>(info.lpBaseOfDll); im.size = info.SizeOfImage;
    IMAGE_DOS_HEADER dos{}; IMAGE_NT_HEADERS64 nt{};
    if (!im.Read(im.base, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 ||
        !im.Read(im.base + dos.e_lfanew, &nt, sizeof(nt)) || nt.Signature != IMAGE_NT_SIGNATURE ||
        nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 || nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt.OptionalHeader.SizeOfImage != im.size || !nt.FileHeader.NumberOfSections || nt.FileHeader.NumberOfSections > 96 ||
        nt.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXCEPTION) return false;
    im.exception = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (!im.exception.Size || im.exception.Size % sizeof(RUNTIME_FUNCTION) ||
        !im.Within(im.base + im.exception.VirtualAddress, im.exception.Size)) return false;
    const uintptr_t sectionTable = im.base + dos.e_lfanew + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) + nt.FileHeader.SizeOfOptionalHeader;
    for (WORD i = 0; i < nt.FileHeader.NumberOfSections; ++i) {
        IMAGE_SECTION_HEADER s{};
        if (!im.Read(sectionTable + i * sizeof(s), &s, sizeof(s)) ||
            !im.Within(im.base + s.VirtualAddress, s.Misc.VirtualSize) ||
            (!std::memcmp(s.Name, ".text", 5) && !Readable(im.base + s.VirtualAddress, s.Misc.VirtualSize))) return false;
        im.sections.push_back(s);
        if (!std::memcmp(s.Name, ".text", 5) && (s.Characteristics & IMAGE_SCN_MEM_EXECUTE)) {
            if (im.text) return false;
            im.text = im.base + s.VirtualAddress; im.textSize = s.Misc.VirtualSize;
        }
    }
    if (!im.text || !im.textSize) return false;
    const Profile* chosen = nullptr; uintptr_t entry = 0;
    for (const auto& p : profiles) {
        auto pattern = HudTextFixLogic::ParseSignature(p.entry);
        const size_t count = HudTextFixLogic::CountPatternMatches(reinterpret_cast<uint8_t*>(im.text), im.textSize, pattern);
        if (count > 1 || (count == 1 && chosen)) { reason = "ambiguous box entry profiles"; return false; }
        if (count == 1) { chosen = &p; entry = Unique(im.text, im.textSize, p.entry); }
    }
    if (!chosen) { reason = "no verified box entry profile"; return false; }
    Range box;
    if (!Extent(im, entry, box) || box.begin != entry) { reason = "box unwind structure missing"; return false; }
    const size_t length = box.end - box.begin;
    const auto localize = Unique(entry, length, chosen->localize);
    const auto convert = Unique(entry, length, chosen->convert);
    const auto measure = Unique(entry, length, chosen->measure);
    const auto anchor = Unique(entry, length, chosen->anchor);
    const auto scan = Unique(entry, length, chosen->scan);
    const auto draw = Unique(entry, length, chosen->draw);
    if (!(localize && convert && measure && anchor && scan && draw &&
          localize < convert && convert < measure && measure < anchor && anchor < scan && scan < draw)) {
        reason = "name localization/conversion/font/geometry/TextScan/draw structures changed"; return false;
    }
    // Complete HUD field/color, weapon-info virtual method and selected-only
    // branch, plus exact initial register saves prove the incoming box ABI.
    const char* abi = chosen == &profiles[0] ?
        "45 0F B6 E1 4D 8B F0 48 8B F2 4C 8B E9 45 84 C9" :
        "45 0F B6 F9 49 8B F0 48 8B FA 4C 8B E9 45 84 C9";
    const char* weapon = chosen == &profiles[0] ?
        "49 8B 06 49 8B CE 41 8B 9D 79 02 00 00 FF 90 D0 0A 00 00 4C 8B F0 45 84 E4" :
        "48 8B 06 48 8B CE 41 8B 9D 79 02 00 00 FF 90 D0 0A 00 00 4C 8B F0 45 84 FF";
    const auto weaponAt = Unique(entry, length, weapon);
    const auto fastAt = Unique(entry, length, "83 78 58 02 0F 84 ?? ?? ?? ??");
    if (!Unique(entry, length, abi) || !weaponAt || !fastAt) {
        reason = "selected-only weapon-info ABI or fastswitch guard changed"; return false;
    }
    const uintptr_t selectedBranch = weaponAt + HudTextFixLogic::ParseSignature(weapon).size();
    uint16_t opcode = 0; int32_t selectedSkip = 0, fastSkip = 0;
    const uintptr_t exit = draw + 21 + 12; // after complete verified loop tail
    if (!im.Read(selectedBranch, &opcode, 2) || opcode != 0x840f ||
        !im.Read(selectedBranch + 2, &selectedSkip, 4) || selectedBranch + 6 + selectedSkip != exit ||
        !im.Read(fastAt + 6, &fastSkip, 4) || fastAt + 10 + fastSkip != exit ||
        !im.Within(exit, 1) || exit >= box.end) {
        reason = "selected-only/fastswitch branches do not skip exactly the verified name loop"; return false;
    }
    // The centering multiply must still be 0.5, not just a RIP load opcode.
    const auto halfLoad = Unique(entry, length, "F3 44 0F 10 15 ?? ?? ?? ??");
    const auto halfSlot = halfLoad ? Rip(im, halfLoad, 5, 9) : 0;
    float half = 0;
    if (!halfSlot || !im.Read(halfSlot, &half, 4) || half != 0.5f) return false;
    uintptr_t paint = 0, table = 0;
    if (!VerifyRtti(im, entry, *chosen, paint, table)) {
        reason = "unique CHudWeaponSelection +60 RTTI/paint slot/call ABI relationship missing"; return false;
    }
    const uintptr_t call = convert + 14;
    const auto import = Rip(im, call, 2, 6);
    // Verify named import, not a coincidental FF15 targeting a different ABI.
    const auto imports = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    bool named = false;
    for (size_t offset = 0; offset + sizeof(IMAGE_IMPORT_DESCRIPTOR) <= imports.Size; offset += sizeof(IMAGE_IMPORT_DESCRIPTOR)) {
        IMAGE_IMPORT_DESCRIPTOR d{};
        if (!im.Read(im.base + imports.VirtualAddress + offset, &d, sizeof(d))) return false;
        if (!d.Name) break;
        if (!d.OriginalFirstThunk || !d.FirstThunk) continue;
        if (import < im.base + d.FirstThunk) continue;
        const size_t index = (import - im.base - d.FirstThunk) / 8;
        if ((import - im.base - d.FirstThunk) % 8) continue;
        uint64_t thunk = 0;
        if (!im.Read(im.base + d.OriginalFirstThunk + index * 8, &thunk, 8) || !thunk || IMAGE_SNAP_BY_ORDINAL64(thunk)) continue;
        constexpr char symbol[] = "V_UTF8ToUTF16"; char actual[sizeof(symbol)]{};
        if (im.Read(im.base + static_cast<uintptr_t>(thunk) + 2, actual, sizeof(actual)) && !std::memcmp(symbol, actual, sizeof(symbol))) named = true;
    }
    if (!named) { reason = "conversion target is not the named V_UTF8ToUTF16 import"; return false; }
    accepted.boxFunction = entry; accepted.paintFunction = paint; accepted.selectionVtable = table;
    accepted.conversionImportSlot = import; accepted.conversionReturn = call + 6;
    accepted.nameDrawReturn = draw + 21;
    accepted.peTimestamp = nt.FileHeader.TimeDateStamp; accepted.imageSize = nt.OptionalHeader.SizeOfImage;
    accepted.profile = chosen->name;
    reason = "unique entry, chained unwind, RTTI +60/paint slot107, call ABI and full name path verified";
    return true;
}
}
bool DiscoverClientSites(HMODULE client, RuntimeSites& sites, std::string& reason) {
    sites = {}; reason = "untrusted x64 PE structure";
    RuntimeSites candidate;
    try { if (!Discover(client, candidate, reason)) return false; }
    catch (...) { reason = "discovery allocation failure"; return false; }
    sites = candidate; return true;
}
}
