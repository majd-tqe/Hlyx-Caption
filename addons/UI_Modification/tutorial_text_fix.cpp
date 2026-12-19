/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "tutorial_text_fix.h"
#include "renderer.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace TutorialTextFix {
namespace {
bool Executable(const void* address) {
    MEMORY_BASIC_INFORMATION info{};
    if (!address || VirtualQuery(address, &info, sizeof(info)) != sizeof(info) ||
        info.State != MEM_COMMIT || (info.Protect & (PAGE_GUARD | PAGE_NOACCESS))) return false;
    const DWORD access = info.Protect & 0xFF;
    return access == PAGE_EXECUTE || access == PAGE_EXECUTE_READ ||
        access == PAGE_EXECUTE_READWRITE || access == PAGE_EXECUTE_WRITECOPY;
}
// POD SEH boundary: no allocations or C++ destructors inside __try.
bool Copy(const void* source, void* destination, size_t bytes) {
    if (!source || !destination) return false;
    __try { std::memcpy(destination, source, bytes); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool VerifyNamedTitle(void* object, uintptr_t slot) {
    __try {
        if (!object || !slot || reinterpret_cast<uintptr_t>(object) > UINTPTR_MAX - 0x38) return false;
        const char* name = *reinterpret_cast<const char**>(static_cast<unsigned char*>(object) + 0x30);
        char key[256]{};
        if (!name) return false;
        size_t length = 0;
        for (; length < sizeof(key); ++length) {
            key[length] = name[length];
            if (!key[length]) break;
        }
        if (!length || length == sizeof(key)) return false;
        // HudMsg mutates these six title objects in place. They also round-trip
        // through lookup; exclude their verified SOURCE names, never their body.
        constexpr char networkPrefix[] = "__NETMESSAGE__";
        if (length == sizeof(networkPrefix) &&
            std::memcmp(key, networkPrefix, sizeof(networkPrefix) - 1) == 0 &&
            key[length - 1] >= '1' && key[length - 1] <= '6') return false;
        auto* titles = *reinterpret_cast<void**>(slot);
        if (!titles) return false;
        auto** table = *reinterpret_cast<void***>(titles);
        if (!table) return false;
        using Lookup = void*(__fastcall*)(void*, const char*);
        auto lookup = reinterpret_cast<Lookup>(table[0x58 / sizeof(void*)]);
        return Executable(reinterpret_cast<const void*>(lookup)) && lookup(titles, key) == object;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool ScreenSize(uintptr_t slot, int& width, int& height) {
    __try {
        void* surface = *reinterpret_cast<void**>(slot);
        if (!surface) return false;
        auto** table = *reinterpret_cast<void***>(surface);
        if (!table) return false;
        using GetSize = void(__fastcall*)(void*, int*, int*);
        auto method = reinterpret_cast<GetSize>(table[0xC0 / sizeof(void*)]);
        if (!Executable(reinterpret_cast<const void*>(method))) return false;
        method(surface, &width, &height);
        return width > 0 && width <= 32768 && height > 0 && height <= 32768;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
}
bool IsNamedMessage(void* object, uintptr_t slot) { return VerifyNamedTitle(object, slot); }
bool IsEnabled() {
    if (!Renderer::m_CSInitialized.load(std::memory_order_acquire)) return false;
    EnterCriticalSection(&Renderer::m_CS);
    const bool enabled = !Renderer::m_ShuttingDown.load(std::memory_order_acquire) &&
        g_Config.tutorial_text_fix_enabled;
    LeaveCriticalSection(&Renderer::m_CS);
    return enabled;
}
bool CaptureMessage(void* object, uintptr_t slot, uintptr_t surfaceSlot, const std::string& token,
                    const std::string& localized, float elapsed, int fontHeight,
                    HudTextMessage& out) {
    out = {};
    if (!surfaceSlot || localized.empty() || !IsNamedMessage(object, slot)) return false;
    if (!HudTextFix::CaptureMessage(object, token, localized, elapsed, fontHeight, out, true))
        return false;
    uint8_t background = 0;
    const auto* bytes = static_cast<const unsigned char*>(object);
    if (!Copy(bytes + 0x40, &background, 1) || background > 1) return false;
    out.hasBox = background == 1;
    if (out.hasBox && (!Copy(bytes + 0x44, &out.boxSize, 4) ||
        !Copy(bytes + 0x48, &out.boxColor, 4) ||
        !std::isfinite(out.boxSize) || out.boxSize < 0.0f || out.boxSize > 16.0f))
        return false;
    out.tutorial = true;
    if (!ScreenSize(surfaceSlot, out.viewportWidth, out.viewportHeight)) return false;
    return true;
}
bool TryReplace(const HudTextMessage& message) {
    size_t units = 0;
    const auto lines = HudTextFixLogic::SplitLinesPreservingOrder(message.localizedText);
    bool validLines = lines.size() <= 64;
    for (const auto& line : lines) {
        size_t lineUnits = 0;
        if (!HudTextFixLogic::CountUtf16CodeUnits(line, lineUnits) || lineUnits > 511) validLines = false;
    }
    if (!IsEnabled() || !message.tutorial ||
        !validLines ||
        !HudTextFixLogic::CountUtf16CodeUnits(message.localizedText, units) || units == 0 || units > 1023 ||
        message.viewportWidth <= 0 || message.viewportWidth > 32768 ||
        message.viewportHeight <= 0 || message.viewportHeight > 32768 ||
        !std::isfinite(message.boxSize) || message.boxSize < 0 || message.boxSize > 16 ||
        !HudTextFix::IsSupportedMessage(message)) {
        Renderer::ClearHudText(message.identity);
        return false;
    }
    // Caller holds renderer/config lock through preparation and suppression.
    if (!Renderer::TrySetHudText(message)) {
        Renderer::ClearHudText(message.identity);
        return false;
    }
    return true;
}
int Anchor(float n, int extent, int content, int block) {
    int position = n == -1.0f ? (extent - content) / 2 : n >= 0.0f ?
        static_cast<int>(static_cast<float>(extent) * n) :
        static_cast<int>(static_cast<double>(n + 1.0f) * extent - block);
    // Native overflow branch returns immediately, before the negative clamp.
    if (position + content > extent) return extent - content;
    return (std::max)(0, position);
}
Box ComputeBox(int x, int y, int width, int height, int fontHeight,
               float size, uint32_t color, int fade) {
    const float padding = static_cast<float>(fontHeight) * size;
    const float opacity = (std::max)(0.0f, (std::min)(1.0f,
        static_cast<float>(255 - fade) * 0.0039215689f));
    const uint32_t alpha = static_cast<uint32_t>(static_cast<float>(color >> 24) * opacity);
    return {static_cast<int>(static_cast<float>(x) - padding),
            static_cast<int>(static_cast<float>(y) - padding * 0.5f),
            static_cast<int>((padding + padding) + static_cast<float>(width)),
            static_cast<int>(static_cast<float>(height) + padding),
            (color & 0x00FFFFFFu) | (alpha << 24)};
}
}
