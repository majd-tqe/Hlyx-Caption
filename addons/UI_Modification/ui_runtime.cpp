/* Optional UI Modification plugin. SPDX-License-Identifier: GPL-3.0-or-later */
#include "renderer.h"
#include "hud_text_fix.h"
#include "tutorial_text_fix.h"
#include "ui_primitives.h"
#include "minhook-detours-src/MinHook.h"
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <vector>

CRITICAL_SECTION Renderer::m_CS;
std::atomic<bool> Renderer::m_CSInitialized{false};
std::atomic<bool> Renderer::m_ShuttingDown{false};
UiConfiguration g_Config;
const HlyxHost* g_Host = nullptr;
HlyxQueryViewport g_QueryViewport = nullptr;

namespace {
std::atomic<int> frameWidth{0}, frameHeight{0};
struct Snapshot {
    uintptr_t identity = 0;
    HlyxResource image = 0;
    int width = 0, height = 0, screenWidth = 0, screenHeight = 0;
    float x = 0, y = 0, opacity = 1;
    double observed = 0, interval = 1.0 / 60.0;
};
std::vector<Snapshot> snapshots;
// Render-thread copy: it stays usable if a game callback holds the plugin lock
// while waiting for the host renderer lock.
std::vector<Snapshot> frameSnapshots;

double Now() { return double(GetTickCount64()) / 1000.0; }
bool SupportedScript(const std::string& text) {
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                          text.data(), (int)text.size(), nullptr, 0);
    if (count <= 0 || count > 1023) return false;
    std::vector<wchar_t> chars(size_t(count), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                            (int)text.size(), chars.data(), count) != count) return false;
    for (wchar_t c : chars) {
        if ((c >= 0x0020 && c <= 0x007E) || (c >= 0x00A0 && c <= 0x024F) ||
            (c >= 0x0300 && c <= 0x036F) || (c >= 0x0600 && c <= 0x06FF) ||
            (c >= 0x0750 && c <= 0x077F) || (c >= 0x08A0 && c <= 0x08FF) ||
            (c >= 0x2000 && c <= 0x206F) || (c >= 0x20A0 && c <= 0x20CF) ||
            (c >= 0xFB50 && c <= 0xFDFF) || (c >= 0xFE70 && c <= 0xFEFF)) continue;
        return false;
    }
    return true;
}
void Release(HlyxResource handle) {
    if (handle && g_Host) g_Host->release(g_Host->host_context, handle);
}
struct ResourceGuard {
    HlyxResource id = 0;
    ~ResourceGuard() { Release(id); }
};
struct Lock {
    Lock() { EnterCriticalSection(&Renderer::m_CS); }
    ~Lock() { LeaveCriticalSection(&Renderer::m_CS); }
};
float Anchor(float n, float extent, float content) {
    float p = n == -1.0f ? (extent - content) * 0.5f :
              n >= 0.0f ? n * extent : (n + 1.0f) * extent - content;
    if (p + content > extent) p = extent - content;
    return (std::max)(0.0f, p);
}
void ClearAt(size_t index) {
    Release(snapshots[index].image);
    snapshots.erase(snapshots.begin() + index);
}
}

bool UiSupportedScript(const std::string& text) { return SupportedScript(text); }
void UiRelease(HlyxResource handle) { Release(handle); }
bool UiViewport(int& width, int& height) {
    width = height = 0;
    if (!g_QueryViewport || Renderer::m_ShuttingDown.load(std::memory_order_acquire)) return false;
    HlyxViewport viewport{sizeof(viewport), HLYX_PLUGIN_ABI, 0, 0};
    if (!g_QueryViewport(&viewport) || viewport.abi_version != HLYX_PLUGIN_ABI ||
        viewport.width != (uint32_t)frameWidth.load(std::memory_order_acquire) ||
        viewport.height != (uint32_t)frameHeight.load(std::memory_order_acquire)) return false;
    width = (int)viewport.width; height = (int)viewport.height;
    return true;
}
bool UiHookEntryAvailable(uintptr_t target) {
    unsigned char bytes[2]{};
    __try {
        if (!target) return false;
        std::memcpy(bytes, reinterpret_cast<const void*>(target), sizeof(bytes));
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    return bytes[0] != 0xE9 && bytes[0] != 0xEB && bytes[0] != 0xCC &&
           !(bytes[0] == 0xFF && bytes[1] == 0x25) &&
           !(bytes[0] == 0x48 && bytes[1] == 0xB8);
}

void UL_LogToFile(const char* format, ...) {
    char buffer[1024]{};
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    OutputDebugStringA(buffer);
    OutputDebugStringA("\n");
}

void Renderer::ClearHudText(uintptr_t identity) {
    if (!m_CSInitialized.load(std::memory_order_acquire)) return;
    Lock lock;
    for (size_t i = snapshots.size(); i-- > 0;)
        if (snapshots[i].identity == identity) ClearAt(i);
}

bool Renderer::TrySetHudText(const HudTextMessage& message) {
    if (!m_CSInitialized.load(std::memory_order_acquire) ||
        m_ShuttingDown.load(std::memory_order_acquire) || !g_Host) return false;
    Lock lock;
    if (m_ShuttingDown.load(std::memory_order_acquire)) return false;

    // The API currently exposes single-line, uniform-color shaping. Anything that
    // needs native boxes, per-character colors or multiline layout stays native.
    if (message.localizedText.empty() || message.localizedText.size() > 4096 ||
        message.localizedText.find('\n') != std::string::npos ||
        message.localizedText.find('\r') != std::string::npos ||
        message.hasBox || (message.effect != 0 && message.effect != 1) ||
        !SupportedScript(message.localizedText) ||
        message.fontHeight < 1 || message.fontHeight > 256) return false;
    const int sw = frameWidth.load(std::memory_order_acquire);
    const int sh = frameHeight.load(std::memory_order_acquire);
    if (sw <= 0 || sh <= 0 || (message.tutorial &&
        (message.viewportWidth != sw || message.viewportHeight != sh))) return false;

    size_t units = 0;
    if (!HudTextFixLogic::CountUtf16CodeUnits(message.localizedText, units) ||
        !units || units > 511) return false;
    HlyxShapeInfo info{};
    ResourceGuard shape;
    // Choose the largest pixel-em size whose primary line metrics fit the
    // engine's line height. Failure or out-of-box ink leaves the engine draw.
    int lo = 1, hi = 256, best = 0;
    while (lo <= hi) {
        int size = (lo + hi) / 2;
        HlyxShapeInfo candidate{}; candidate.struct_size = sizeof(candidate);
        HlyxResource id = 0;
        if (!g_Host->shape_utf8(g_Host->host_context, message.localizedText.data(),
                                (uint32_t)message.localizedText.size(), float(size), &candidate, &id)) return false;
        Release(id);
        if (candidate.primary_line_height > 0 && candidate.primary_line_height <= message.fontHeight) {
            best = size; lo = size + 1;
        } else hi = size - 1;
    }
    if (!best) return false;
    info.struct_size = sizeof(info);
    if (!g_Host->shape_utf8(g_Host->host_context, message.localizedText.data(),
                            (uint32_t)message.localizedText.size(), float(best), &info, &shape.id) ||
        info.ink_width <= 0 || info.ink_height <= 0 || info.ink_height > message.fontHeight ||
        info.advance_width < 0 || !info.glyph_count) return false;
    const int contentWidth = (std::max)(info.ink_width, info.advance_width);
    const int width = contentWidth + 8, height = message.fontHeight + 8;
    if (width <= 8 || width > 4096 || height > 4096) return false;
    const float fadeStart = message.fadeIn + message.holdTime;
    const int fade = HudTextFixLogic::ComputeFadeAlpha(
        message.effect, message.elapsed, message.fadeIn, fadeStart, message.fadeOut);
    const auto color = HudTextFixLogic::ComputeUniformColor(message.color1, fade);
    std::vector<uint8_t> pixels(size_t(width) * height * 4, 0);
    bool ink = false;
    for (uint32_t i = 0; i < info.glyph_count; ++i) {
        HlyxGlyphInfo glyph{}; glyph.struct_size = sizeof(glyph);
        if (!g_Host->glyph(g_Host->host_context, shape.id, i, &glyph, nullptr, 0)) return false;
        if (!glyph.bitmap_bytes) continue;
        if (glyph.width <= 0 || glyph.height <= 0 ||
            uint64_t(glyph.width) * glyph.height != glyph.bitmap_bytes) return false;
        std::vector<uint8_t> alpha(glyph.bitmap_bytes);
        if (!g_Host->glyph(g_Host->host_context, shape.id, i, &glyph,
                           alpha.data(), (uint32_t)alpha.size())) return false;
        for (int gy = 0; gy < glyph.height; ++gy) for (int gx = 0; gx < glyph.width; ++gx) {
            int x = 4 + glyph.x + gx;
            int y = 4 + (message.fontHeight - info.ink_height) / 2 + glyph.y + gy;
            if (x < 0 || y < 0 || x >= width || y >= height) return false;
            const uint8_t a = alpha[size_t(gy) * glyph.width + gx];
            if (!a) continue;
            ink = true;
            const size_t dst = (size_t(y) * width + x) * 4;
            pixels[dst] = color.r; pixels[dst + 1] = color.g; pixels[dst + 2] = color.b;
            pixels[dst + 3] = (std::max)(pixels[dst + 3], a);
        }
    }
    if (!ink) return false;
    HlyxBitmap bitmap{sizeof(bitmap), (uint32_t)width, (uint32_t)height,
                        (uint32_t)width * 4, pixels.data(), (uint32_t)pixels.size()};
    ResourceGuard prepared;
    if (!g_Host->prepare_rgba(g_Host->host_context, &bitmap, &prepared.id) ||
        !g_Host->ready(g_Host->host_context, prepared.id)) return false;

    Snapshot value;
    value.identity = message.identity; value.image = prepared.id;
    value.width = width; value.height = height; value.screenWidth = sw; value.screenHeight = sh;
    value.opacity = 1.0f - float(fade) / 255.0f;
    if (message.tutorial) {
        value.x = float(TutorialTextFix::Anchor(message.x, sw, contentWidth, contentWidth) - 4);
        value.y = float(TutorialTextFix::Anchor(message.y, sh, message.fontHeight, message.fontHeight) - 4);
    } else {
        value.x = Anchor(message.x, float(sw), float(contentWidth)) - 4.0f;
        value.y = Anchor(message.y, float(sh), float(message.fontHeight)) - 4.0f;
    }
    value.observed = Now();
    for (size_t i = snapshots.size(); i-- > 0;) {
        if (value.observed < snapshots[i].observed || value.observed - snapshots[i].observed > 0.25)
            ClearAt(i);
    }
    auto old = std::find_if(snapshots.begin(), snapshots.end(),
                            [&](const Snapshot& v) { return v.identity == value.identity; });
    if (old != snapshots.end()) {
        const double interval = value.observed - old->observed;
        if (interval > 0 && interval <= 0.25) value.interval = interval;
        Release(old->image);
        *old = value;
    } else {
        if (snapshots.size() >= 16) return false;
        snapshots.push_back(value);
    }
    prepared.id = 0;
    return true;
}

static void HLYX_PLUGIN_CALL OnFrame(void*, const HlyxFrame* frame) {
    if (!frame || frame->struct_size < sizeof(*frame) ||
        !std::isfinite(frame->width) || !std::isfinite(frame->height) ||
        frame->width < 1 || frame->width > 32768 || frame->height < 1 || frame->height > 32768) return;
    frameWidth.store((int)frame->width, std::memory_order_release);
    frameHeight.store((int)frame->height, std::memory_order_release);
    if (Renderer::m_ShuttingDown.load(std::memory_order_acquire)) return;
    const double now = Now();
    if (TryEnterCriticalSection(&Renderer::m_CS)) {
        for (size_t i = snapshots.size(); i-- > 0;) {
            const auto& s = snapshots[i];
            if (now < s.observed || now - s.observed > 0.25 ||
                s.screenWidth != (int)frame->width || s.screenHeight != (int)frame->height ||
                !g_Host->ready(g_Host->host_context, s.image))
                ClearAt(i);
        }
        frameSnapshots = snapshots; // both vectors reserve their full bounded capacity
        UiCopyWeaponNames();
        LeaveCriticalSection(&Renderer::m_CS);
    }
    for (const auto& s : frameSnapshots) {
        if (s.screenWidth != (int)frame->width || s.screenHeight != (int)frame->height ||
            !g_Host->ready(g_Host->host_context, s.image)) continue;
        if (!HudTextFixLogic::IsObservationLive(now, s.observed, s.interval) || s.opacity <= 0) continue;
        HlyxDraw draw{}; draw.struct_size = sizeof(draw);
        draw.x = s.x; draw.y = s.y; draw.width = float(s.width); draw.height = float(s.height);
        draw.rgba = 0xFFFFFF00u | uint32_t((std::max)(0.0f, (std::min)(1.0f, s.opacity)) * 255.0f);
        g_Host->draw(g_Host->host_context, s.image, &draw);
    }
    UiDrawWeaponNames();
}
static void HLYX_PLUGIN_CALL OnShutdown(void*) {
    Renderer::m_ShuttingDown.store(true, std::memory_order_release);
    // The host holds its render lock here. Never wait for a game callback that
    // could be waiting for that lock; resources are also invalidated by host.
    if (TryEnterCriticalSection(&Renderer::m_CS)) {
        while (!snapshots.empty()) ClearAt(snapshots.size() - 1);
        UiClearWeaponNames();
        LeaveCriticalSection(&Renderer::m_CS);
    }
}

extern "C" __declspec(dllexport) int HLYX_PLUGIN_CALL HlyxPlugin_Initialize(
    const HlyxHost* host, const HlyxPluginContext* context, HlyxPlugin* out) {
    if (!host || host->struct_size < sizeof(*host) || host->abi_version != HLYX_PLUGIN_ABI ||
        !host->host_context || !host->shape_utf8 || !host->glyph || !host->prepare_rgba ||
        !host->ready || !host->draw || !host->release || !context ||
        context->struct_size < sizeof(*context) || context->abi_version != HLYX_PLUGIN_ABI ||
        !context->settings_path || !out || out->struct_size < sizeof(*out)) return 0;
    try {
        g_Host = host;
        InitializeCriticalSection(&Renderer::m_CS);
        Renderer::m_CSInitialized.store(true, std::memory_order_release);
        snapshots.reserve(16);
        frameSnapshots.reserve(16);
        UiInitExtras();
        const wchar_t* path = context->settings_path;
        if (context->mod_directory) {
            std::wstring core = context->mod_directory;
            if (!core.empty() && core.back() != L'\\' && core.back() != L'/') core += L'\\';
            core += L"wininet.dll";
            HMODULE module = GetModuleHandleW(core.c_str());
            if (module) g_QueryViewport = reinterpret_cast<HlyxQueryViewport>(
                GetProcAddress(module, HLYX_VIEWPORT_QUERY));
        }
        const bool enabled = GetPrivateProfileIntW(L"UIModification", L"Enabled", 0, path) == 1;
        g_Config.hud_text_fix_enabled = enabled && GetPrivateProfileIntW(L"UIModification", L"HUDMessages", 0, path) == 1;
        g_Config.tutorial_text_fix_enabled = enabled && GetPrivateProfileIntW(L"UIModification", L"TutorialMessages", 0, path) == 1;
        g_Config.weapon_selection_text_fix_enabled = enabled && GetPrivateProfileIntW(L"UIModification", L"WeaponNames", 0, path) == 1;
        out->struct_size = sizeof(*out); out->abi_version = HLYX_PLUGIN_ABI;
        out->user_data = nullptr; out->on_frame = &OnFrame; out->on_shutdown = &OnShutdown;
        if (g_Config.hud_text_fix_enabled || g_Config.tutorial_text_fix_enabled ||
            g_Config.weapon_selection_text_fix_enabled) {
            if (MH_Initialize() == MH_OK) {
                if (g_Config.hud_text_fix_enabled || g_Config.tutorial_text_fix_enabled) InitializeHudTextFix();
                if (g_Config.weapon_selection_text_fix_enabled) WeaponSelectionTextFix::Initialize();
            }
            else UL_LogToFile("[UIModification] hook initialization failed; native text retained");
        }
        return 1;
    } catch (...) {
        Renderer::m_ShuttingDown.store(true, std::memory_order_release);
        return 0;
    }
}
