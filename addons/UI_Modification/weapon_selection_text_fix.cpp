/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "weapon_selection_text_fix.h"
#include "renderer.h"
#include "config.h"
#include "minhook-detours-src/MinHook.h"
#include <intrin.h>
#include <atomic>
#include <cstring>
#include <cmath>

extern void UL_LogToFile(const char* fmt, ...);
namespace WeaponSelectionTextFix {
namespace {
using BoxFn = int64_t(__fastcall*)(void*, void*, void*, uint8_t, int, int, int, int, uint32_t, float, int);
using ConvertFn = int(__fastcall*)(const char*, wchar_t*, int, int);
using DrawFn = void(__fastcall*)(void*, uint16_t, int);
using HeightFn = int(__fastcall*)(void*, uint32_t);
BoxFn originalBox = nullptr;
ConvertFn originalConvert = nullptr;
DrawFn originalDraw = nullptr;
RuntimeSites sites;
std::atomic<bool> ready{false};
std::atomic<uintptr_t> drawTarget{0};
SRWLOCK installLock = SRWLOCK_INIT; // never destroyed while callbacks may wait
struct Context {
    void* surface = nullptr;
    Name name;
    std::shared_ptr<Snapshot> snapshot;
    bool committed = false;
};
thread_local Context* context = nullptr;
struct Scope {
    Context* previous;
    explicit Scope(Context& c) : previous(context) { context = &c; }
    ~Scope() { context = previous; }
};
bool Read(const void* at, void* to, size_t n) {
    if (!at) return false;
    __try { std::memcpy(to, at, n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
template<typename T> bool Field(void* object, size_t offset, T& value) {
    const uintptr_t base = reinterpret_cast<uintptr_t>(object);
    return base && base <= UINTPTR_MAX - offset && Read(reinterpret_cast<void*>(base + offset), &value, sizeof(value));
}
bool Executable(uintptr_t at) {
    MEMORY_BASIC_INFORMATION info{};
    if (!at || !VirtualQuery(reinterpret_cast<void*>(at), &info, sizeof(info)) ||
        info.State != MEM_COMMIT || (info.Protect & (PAGE_GUARD | PAGE_NOACCESS))) return false;
    const DWORD p = info.Protect & 0xff;
    return p == PAGE_EXECUTE || p == PAGE_EXECUTE_READ || p == PAGE_EXECUTE_READWRITE || p == PAGE_EXECUTE_WRITECOPY;
}
bool Text(const char* input, std::string& out) {
    // Bounded full source capture. Never trust a UTF-16 destination that may
    // have been truncated by the native 256-byte buffer.
    char bytes[509]{};
    for (size_t i = 0; i < sizeof(bytes); ++i) {
        if (!Read(input + i, bytes + i, 1)) return false;
        if (!bytes[i]) { out.assign(bytes, i); return true; }
    }
    return false;
}
int Height(void* surface, uint32_t font) {
    uintptr_t table = 0, method = 0;
    if (!Read(surface, &table, 8) || !Read(reinterpret_cast<void*>(table + 0x198), &method, 8) || !Executable(method)) return 0;
    __try { return reinterpret_cast<HeightFn>(method)(surface, font); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
void __fastcall Draw(void* surface, uint16_t character, int mode) {
    const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
    auto* c = context;
    bool suppress = false;
    try {
        if (c && mode == 0 && IsNameCall(sites, caller, surface, c->surface, true, bool(c->snapshot))) {
            if (!c->committed) c->committed = Renderer::ObserveWeaponName(c->snapshot);
            suppress = c->committed;
        }
    } catch (...) { suppress = c && c->committed; }
    if (!suppress) originalDraw(surface, character, mode);
}
bool EnsureSurface(void* surface) {
    uintptr_t table = 0, method = 0;
    if (!Read(surface, &table, 8) || !Read(reinterpret_cast<void*>(table + 0xE0), &method, 8) || !Executable(method)) return false;
    const uintptr_t installed = drawTarget.load(std::memory_order_acquire);
    if (installed) return installed == method;
    AcquireSRWLockExclusive(&installLock);
    bool accepted = false;
    if (drawTarget.load(std::memory_order_relaxed)) accepted = drawTarget.load(std::memory_order_relaxed) == method;
    else if (UiHookEntryAvailable(method) &&
             MH_CreateHook(reinterpret_cast<void*>(method), &Draw, reinterpret_cast<void**>(&originalDraw)) == MH_OK) {
        // HudTextFix hooks only its game_text render entry, not this surface
        // method. A collision with ANY other owner rejects, never double-hooks.
        if (MH_EnableHook(reinterpret_cast<void*>(method)) == MH_OK) {
            drawTarget.store(method, std::memory_order_release); accepted = true;
            UL_LogToFile("[WeaponSelectionTextFix] surface draw hook ready; exact caller/context scope only");
        } else { MH_RemoveHook(reinterpret_cast<void*>(method)); originalDraw = nullptr; }
    }
    ReleaseSRWLockExclusive(&installLock);
    return accepted;
}
int __fastcall Convert(const char* source, wchar_t* output, int bytes, int policy) {
    const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
    const int result = originalConvert(source, output, bytes, policy);
    auto* c = context;
    if (c && caller == sites.conversionReturn && bytes == 256 && policy == 4 &&
        ready.load(std::memory_order_acquire)) {
        try {
            std::string text;
            if (source && Text(source, text)) {
                c->name.text = std::move(text);
                size_t units = 0, visible = 0;
                wchar_t expected[128]{}, observed[128]{};
                // Confirm the actual conversion produced the entire source;
                // malformed/truncated engine output must not be suppressed.
                if (c->surface && ValidateName(c->name, units, visible) &&
                    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, c->name.text.c_str(), -1,
                        expected, 128) == static_cast<int>(units + 1) &&
                    Read(output, observed, (units + 1) * sizeof(wchar_t)) &&
                    !std::memcmp(expected, observed, (units + 1) * sizeof(wchar_t)))
                    c->snapshot = Renderer::PrepareWeaponName(c->name);
            }
        } catch (...) { c->snapshot.reset(); }
    }
    return result;
}
int64_t __fastcall Box(void* hud, void* surface, void* weapon, uint8_t selected,
                       int x, int y, int width, int height, uint32_t color, float alpha, int slot) {
    Context c;
    // Nested calls get their own scope even when this invocation is ineligible;
    // they cannot inherit the enclosing invocation's suppression decision.
    Scope scope(c);
    try {
        if (ready.load(std::memory_order_acquire) && selected && weapon && IsEnabled()) {
            uintptr_t vtable = 0; uint32_t font = 0; float offset = 0;
            if (Field(hud, 0x60, vtable) && vtable == sites.selectionVtable &&
                Field(hud, 0x214, font) && Field(hud, 0x264, offset) &&
                std::isfinite(offset) && offset >= -4096 && offset <= 4096 && EnsureSurface(surface)) {
                c.surface = surface;
                c.name.hud = reinterpret_cast<uintptr_t>(hud); c.name.weapon = reinterpret_cast<uintptr_t>(weapon);
                c.name.x = x;
                // Native cast applies to TextY before adding the integer box y.
                if (y >= -12000 && y <= 12000) c.name.y = y + int(offset);
                else c.name.y = 32768;
                c.name.fontHeight = Height(surface, font);
                if (!Field(hud, 0x22C, c.name.boxWidth) || !Field(hud, 0x2A4, c.name.scan) ||
                    !Field(hud, 0x279, c.name.color)) c.surface = nullptr;
            }
        }
    } catch (...) { c.surface = nullptr; }
    // Native box/icon/slot drawing always executes, including failed captures.
    const int64_t result = originalBox(hud, surface, weapon, selected, x, y, width, height, color, alpha, slot);
    if (selected && weapon && !c.committed) {
        try { Renderer::ClearWeaponName(reinterpret_cast<uintptr_t>(hud), reinterpret_cast<uintptr_t>(weapon)); }
        catch (...) {} // no allocation/renderer exception escapes the hook
    }
    return result;
}
}
bool IsEnabled() {
    if (!Renderer::m_CSInitialized.load(std::memory_order_acquire)) return false;
    EnterCriticalSection(&Renderer::m_CS);
    const bool enabled = !Renderer::m_ShuttingDown.load(std::memory_order_acquire) && g_Config.weapon_selection_text_fix_enabled;
    LeaveCriticalSection(&Renderer::m_CS);
    return enabled;
}
void Initialize() {
    if (!IsEnabled()) {
        UL_LogToFile("[WeaponSelectionTextFix] disabled: enabled=0; no hooks installed"); return;
    }
    try {
        std::string reason;
        RuntimeSites discovered;
        if (!DiscoverClientSites(GetModuleHandleW(L"client.dll"), discovered, reason)) {
            UL_LogToFile("[WeaponSelectionTextFix] rejected: %s", reason.c_str()); return;
        }
        uintptr_t convert = 0;
        if (!Read(reinterpret_cast<void*>(discovered.conversionImportSlot), &convert, 8) || !Executable(convert) ||
            !UiHookEntryAvailable(convert) || !UiHookEntryAvailable(discovered.boxFunction)) {
            UL_LogToFile("[WeaponSelectionTextFix] rejected: conversion import is unresolved/non-executable"); return;
        }
        // Existing host hooks are process-lifetime and have no coordinated DLL
        // unload protocol. Pin only when opting into new hooks, preventing stale
        // detours from ever pointing into an unloaded module. No game object is
        // retained beyond its scoped invocation; only copied data/COM refs survive.
        HMODULE self = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                reinterpret_cast<LPCWSTR>(&Initialize), &self)) return;
        sites = discovered;
        if (MH_CreateHook(reinterpret_cast<void*>(convert), &Convert, reinterpret_cast<void**>(&originalConvert)) != MH_OK) {
            UL_LogToFile("[WeaponSelectionTextFix] rejected: conversion hook collision/create failure"); return;
        }
        if (MH_CreateHook(reinterpret_cast<void*>(sites.boxFunction), &Box, reinterpret_cast<void**>(&originalBox)) != MH_OK) {
            MH_RemoveHook(reinterpret_cast<void*>(convert)); originalConvert = nullptr; return;
        }
        if (MH_EnableHook(reinterpret_cast<void*>(convert)) != MH_OK) {
            MH_RemoveHook(reinterpret_cast<void*>(sites.boxFunction)); MH_RemoveHook(reinterpret_cast<void*>(convert)); return;
        }
        if (MH_EnableHook(reinterpret_cast<void*>(sites.boxFunction)) != MH_OK) {
            MH_DisableHook(reinterpret_cast<void*>(convert));
            // Do not delete an enabled trampoline after a racing callback may
            // have entered it. Retain the disabled allocation until process exit.
            MH_RemoveHook(reinterpret_cast<void*>(sites.boxFunction)); return;
        }
        ready.store(true, std::memory_order_release);
        UL_LogToFile("[WeaponSelectionTextFix] accepted timestamp=%08X size=%X profile=%s: %s; surface hook deferred until actual selected draw",
            sites.peTimestamp, sites.imageSize, sites.profile, reason.c_str());
    } catch (...) { UL_LogToFile("[WeaponSelectionTextFix] rejected: initialization exception"); }
}
}
