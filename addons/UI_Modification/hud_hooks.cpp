/* Adapted shared HUD/tutorial flow. SPDX-License-Identifier: GPL-3.0-or-later */
#include "renderer.h"
#include "hud_text_fix.h"
#include "tutorial_text_fix.h"
#include "minhook-detours-src/MinHook.h"
#include <algorithm>
#include <atomic>
#include <cstring>
#include <string>
using tHudTextRender = int64_t(__fastcall*)(void*, void*, void*, float);
static tHudTextRender oHudTextRender = nullptr;
static HudTextFix::RuntimeSites g_HudTextSites{};
static uintptr_t g_TutorialTitleSlot = 0;
static uintptr_t g_TutorialSurfaceSlot = 0;
static std::atomic<bool> g_HudTextFixReady{false};

namespace {
class HudHookRendererLock {
public:
    explicit HudHookRendererLock(CRITICAL_SECTION& section) : m_Section(section) {
        EnterCriticalSection(&m_Section);
    }
    ~HudHookRendererLock() { LeaveCriticalSection(&m_Section); }

    HudHookRendererLock(const HudHookRendererLock&) = delete;
    HudHookRendererLock& operator=(const HudHookRendererLock&) = delete;

private:
    CRITICAL_SECTION& m_Section;
};
} // namespace

static bool SafeReadGameMemory(const void* source, void* destination, size_t size) {
    if (!source || !destination || size == 0) return false;
    uintptr_t current = reinterpret_cast<uintptr_t>(source);
    if (current > UINTPTR_MAX - size) return false;
    size_t remaining = size;
    while (remaining > 0) {
        MEMORY_BASIC_INFORMATION mbi = {};
        if (VirtualQuery(reinterpret_cast<const void*>(current), &mbi, sizeof(mbi)) != sizeof(mbi) ||
            mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) return false;
        const DWORD protection = mbi.Protect & 0xff;
        if (protection != PAGE_READONLY && protection != PAGE_READWRITE &&
            protection != PAGE_WRITECOPY && protection != PAGE_EXECUTE_READ &&
            protection != PAGE_EXECUTE_READWRITE && protection != PAGE_EXECUTE_WRITECOPY) return false;
        const uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (regionEnd <= current) return false;
        const size_t available = static_cast<size_t>(std::min<uintptr_t>(regionEnd - current, remaining));
        __try {
            std::memcpy(destination, reinterpret_cast<const void*>(current), available);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
        current += available;
        destination = static_cast<uint8_t*>(destination) + available;
        remaining -= available;
    }
    return true;
}

static bool SafeReadGameString(const char* source, std::string& result, size_t maxBytes) {
    result.clear();
    if (!source || maxBytes == 0) return false;
    char chunk[128];
    size_t offset = 0;
    while (offset < maxBytes) {
        const uintptr_t address = reinterpret_cast<uintptr_t>(source);
        if (address > UINTPTR_MAX - offset) return false;
        const char* current = reinterpret_cast<const char*>(address + offset);
        MEMORY_BASIC_INFORMATION mbi = {};
        if (VirtualQuery(current, &mbi, sizeof(mbi)) != sizeof(mbi) ||
            mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) return false;
        const uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        const uintptr_t currentAddress = reinterpret_cast<uintptr_t>(current);
        if (regionEnd <= currentAddress) return false;
        const size_t available = std::min<size_t>(sizeof(chunk),
            std::min<size_t>(regionEnd - currentAddress, maxBytes - offset));
        if (available == 0 || !SafeReadGameMemory(current, chunk, available)) return false;
        const void* nul = std::memchr(chunk, '\0', available);
        if (nul) {
            result.append(chunk, static_cast<const char*>(nul) - chunk);
            return true;
        }
        result.append(chunk, available);
        offset += available;
    }
    return false;
}

static bool IsExecutableGameAddress(const void* address) {
    MEMORY_BASIC_INFORMATION mbi = {};
    if (!address || VirtualQuery(address, &mbi, sizeof(mbi)) != sizeof(mbi) ||
        mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) return false;
    const DWORD protection = mbi.Protect & 0xff;
    return protection == PAGE_EXECUTE || protection == PAGE_EXECUTE_READ ||
           protection == PAGE_EXECUTE_READWRITE || protection == PAGE_EXECUTE_WRITECOPY;
}

static const char* __fastcall InvokeLocalizationLookup(void* localizer, const char* key,
                                                        void* function) {
    using tLookup = const char* (__fastcall*)(void*, const char*);
    __try {
        return reinterpret_cast<tLookup>(function)(localizer, key);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

static bool ResolveLocalizedGameText(const char* key, std::string& localizedText) {
    localizedText.clear();
    if (!g_HudTextSites.localizationGlobalSlot) return false;
    void* localizer = nullptr;
    if (!SafeReadGameMemory(reinterpret_cast<const void*>(g_HudTextSites.localizationGlobalSlot),
                            &localizer, sizeof(localizer)) || !localizer) return false;
    void** vtable = nullptr;
    if (!SafeReadGameMemory(localizer, &vtable, sizeof(vtable)) || !vtable) return false;
    uintptr_t functionSlot = reinterpret_cast<uintptr_t>(vtable);
    if (functionSlot > UINTPTR_MAX - 0x78) return false;
    void* lookup = nullptr;
    if (!SafeReadGameMemory(reinterpret_cast<const void*>(functionSlot + 0x78),
                            &lookup, sizeof(lookup)) || !IsExecutableGameAddress(lookup)) return false;
    const char* localized = InvokeLocalizationLookup(localizer, key, lookup);
    if (!localized) return false;
    return SafeReadGameString(localized, localizedText, 4096);
}

static int __fastcall InvokeFontHeight(void* fontRenderer, uint32_t fontHandle, void* function) {
    using tFontHeight = int(__fastcall*)(void*, uint32_t);
    __try {
        return reinterpret_cast<tFontHeight>(function)(fontRenderer, fontHandle);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

static int ResolveGameFontHeight(void* fontRenderer) {
    if (!fontRenderer || !g_HudTextSites.defaultFontHandleSlot) return 0;
    int32_t fontHandle = -1;
    if (!SafeReadGameMemory(reinterpret_cast<const void*>(g_HudTextSites.defaultFontHandleSlot),
                            &fontHandle, sizeof(fontHandle)) || fontHandle < 0) return 0;
    void** vtable = nullptr;
    if (!SafeReadGameMemory(fontRenderer, &vtable, sizeof(vtable)) || !vtable) return 0;
    uintptr_t vtableAddress = reinterpret_cast<uintptr_t>(vtable);
    if (vtableAddress > UINTPTR_MAX - 0x198) return 0;
    void* fontHeightMethod = nullptr;
    if (!SafeReadGameMemory(reinterpret_cast<const void*>(vtableAddress + 0x198),
                            &fontHeightMethod, sizeof(fontHeightMethod)) ||
        !IsExecutableGameAddress(fontHeightMethod)) return 0;
    const int height = InvokeFontHeight(fontRenderer, static_cast<uint32_t>(fontHandle), fontHeightMethod);
    return height > 0 && height <= 256 ? height : 0;
}

static int64_t __fastcall hkHudTextRender(void* drawState, void* fontRenderer,
                                          void* messageObject, float elapsed) {
    if (!oHudTextRender) return 0;
    const auto forward = [&]() {
        return oHudTextRender(drawState, fontRenderer, messageObject, elapsed);
    };
    if (!g_HudTextFixReady.load(std::memory_order_acquire) || !messageObject)
        return forward();

    const uintptr_t identity = reinterpret_cast<uintptr_t>(messageObject);
    if (!HudTextFix::IsEnabled() && !TutorialTextFix::IsEnabled()) {
        HudTextFix::Clear(identity);
        return forward();
    }

    const uintptr_t textSlot = identity <= UINTPTR_MAX - 0x38 ? identity + 0x38 : 0;
    const char* keyPointer = nullptr;
    if (!textSlot || !SafeReadGameMemory(reinterpret_cast<const void*>(textSlot),
                                         &keyPointer, sizeof(keyPointer)) || !keyPointer) {
        HudTextFix::Clear(identity);
        return forward();
    }

    try {
        std::string token;
        if (!SafeReadGameString(keyPointer, token, 4096)) {
            HudTextFix::Clear(identity);
            return forward();
        }
        std::string localizedText;
        // Match the engine: lookup any input, then use the original UTF-8 when
        // localization has no entry. Ordinary game_text is not a missing token.
        std::string lookupKey = token;
        if (!lookupKey.empty() && (static_cast<unsigned char>(lookupKey.back()) <= 31 ||
                                  static_cast<unsigned char>(lookupKey.back()) == 127))
            lookupKey.pop_back();
        if (!ResolveLocalizedGameText(lookupKey.c_str(), localizedText)) localizedText = token;
        if (HudTextFixLogic::IsNoVrIconStream(localizedText)) {
            HudTextFix::Clear(identity);
            return forward(); // Keep engine icon fonts, including whitespace-only clears.
        }
        if (!localizedText.empty()) {
            const int fontHeight = ResolveGameFontHeight(fontRenderer);
            HudTextMessage message;
            if (TutorialTextFix::IsNamedMessage(messageObject, g_TutorialTitleSlot)) {
                if (fontHeight > 0 && TutorialTextFix::IsEnabled() &&
                    TutorialTextFix::CaptureMessage(messageObject, g_TutorialTitleSlot, g_TutorialSurfaceSlot,
                        token, localizedText, elapsed, fontHeight, message)) {
                    HudHookRendererLock lock(Renderer::m_CS);
                    if (TutorialTextFix::TryReplace(message)) return 0;
                }
                HudTextFix::Clear(identity);
                return forward();
            }
            if (fontHeight > 0 && HudTextFix::CaptureMessage(
                    messageObject, token, localizedText, elapsed, fontHeight, message)) {
                // Keep the prepared SRV alive through the suppression decision;
                // renderer reinitialization and config reset use the same lock.
                HudHookRendererLock lock(Renderer::m_CS);
                if (HudTextFix::TryReplace(message))
                    return 0; // Suppress only a covered, successfully prepared game_text call.
            }
        }
    } catch (...) {
        // Allocation/formatting failures fail open; the engine remains authoritative.
    }

    HudTextFix::Clear(identity);
    return forward();
}

void InitializeHudTextFix() {
    if (!HudTextFix::IsEnabled() && !TutorialTextFix::IsEnabled()) {
        UL_LogToFile("[HudTextFix/TutorialTextFix] disabled: both settings=0 (safe default; no shared hook installed)");
        return;
    }

    HMODULE client = GetModuleHandleA("client.dll");
    if (!client) {
        UL_LogToFile("[HudTextFix] rejected: client.dll is not loaded");
        return;
    }

    HudTextFix::RuntimeSites sites;
    std::string reason;
    if (!HudTextFix::DiscoverClientSites(client, sites, reason)) {
        UL_LogToFile("[HudTextFix] rejected: client timestamp=0x%08X imageSize=0x%X choice=%s reason=%s",
                     sites.peTimestamp, sites.imageSize,
                     sites.signatureChoice ? sites.signatureChoice : "none", reason.c_str());
        return;
    }

    UL_LogToFile("[HudTextFix] candidate client timestamp=0x%08X imageSize=0x%X signature=%s",
                 sites.peTimestamp, sites.imageSize, sites.signatureChoice);
    g_HudTextSites = sites;
    {
        std::string tutorialReason;
        const bool verified = HudTextFix::DiscoverTutorialSites(client, sites,
            g_TutorialTitleSlot, g_TutorialSurfaceSlot, tutorialReason);
        UL_LogToFile("[TutorialTextFix] %s: %s; scope=verified named titles (excluding parameterized network sources)",
            verified ? "accepted" : "rejected", tutorialReason.c_str());
        if (!verified && !HudTextFix::IsEnabled()) return;
    }
    // The add-on owns its own hook registry. Refuse common pre-existing entry
    // detours rather than stacking over another module's patch.
    unsigned char entry[2]{};
    if (!SafeReadGameMemory(reinterpret_cast<const void*>(sites.renderFunction), entry, sizeof(entry)) ||
        entry[0] == 0xE9 || entry[0] == 0xEB || entry[0] == 0xCC ||
        (entry[0] == 0xFF && entry[1] == 0x25) ||
        (entry[0] == 0x48 && entry[1] == 0xB8)) {
        UL_LogToFile("[UIModification] HUD entry already patched; native rendering retained");
        return;
    }
    MH_STATUS createStatus = MH_CreateHook(reinterpret_cast<LPVOID>(sites.renderFunction),
        &hkHudTextRender, reinterpret_cast<LPVOID*>(&oHudTextRender));
    if (createStatus != MH_OK || !oHudTextRender) {
        UL_LogToFile("[HudTextFix] rejected: MinHook create failed status=%d", createStatus);
        oHudTextRender = nullptr;
        return;
    }
    const MH_STATUS enableStatus = MH_EnableHook(reinterpret_cast<LPVOID>(sites.renderFunction));
    if (enableStatus != MH_OK) {
        MH_RemoveHook(reinterpret_cast<LPVOID>(sites.renderFunction));
        oHudTextRender = nullptr;
        UL_LogToFile("[HudTextFix] rejected: MinHook enable failed status=%d", enableStatus);
        return;
    }
    g_HudTextFixReady.store(true, std::memory_order_release);
    UL_LogToFile("[HudTextFix/TutorialTextFix] shared hook accepted: %s; unique signature and active-message call path verified; "
                 "all languages; unsupported/unavailable cases call the engine renderer",
                 reason.c_str());
}


