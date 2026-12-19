/* Generic plugin resource services. SPDX-License-Identifier: GPL-3.0-or-later */
#include "plugin_resources.h"
#include "plugin_host.h"
#include "renderer.h"
#include "shaper.h"
#include <cmath>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>

namespace {
struct Guard {
    Guard() { EnterCriticalSection(&Renderer::m_CS); }
    ~Guard() { LeaveCriticalSection(&Renderer::m_CS); }
};
struct ClipGuard {
    ImDrawList* list;
    bool active = false;
    ~ClipGuard() { if (active) list->PopClipRect(); }
};
struct Resource {
    void* owner = nullptr;
    ShapedTextResult shape;
    ID3D11ShaderResourceView* view = nullptr;
    size_t bytes = 0;
    ~Resource() { if (view) view->Release(); }
};
std::unordered_map<HlyxResource, std::unique_ptr<Resource>> resources;
std::vector<ID3D11ShaderResourceView*> frameViews;
uint64_t nextId = 1;
size_t totalBytes = 0;
constexpr size_t kBudget = 64u * 1024u * 1024u;

bool Available() {
    return Renderer::m_CSInitialized.load(std::memory_order_acquire) &&
           !Renderer::m_ShuttingDown.load(std::memory_order_acquire);
}
bool DeviceReady() {
    return Available() && Renderer::m_ImguiInitialized.load(std::memory_order_acquire) &&
        Renderer::m_Device && !(Renderer::m_Device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED) &&
        SUCCEEDED(Renderer::m_Device->GetDeviceRemovedReason());
}
Resource* Find(void* owner, HlyxResource id) {
    auto it = resources.find(id);
    return it != resources.end() && it->second->owner == owner ? it->second.get() : nullptr;
}
bool Store(std::unique_ptr<Resource> value, HlyxResource* out) {
    if (resources.size() >= 64 || value->bytes > kBudget - totalBytes || !nextId) return false;
    const uint64_t id = nextId++;
    const size_t bytes = value->bytes;
    resources.emplace(id, std::move(value));
    totalBytes += bytes;
    *out = id;
    return true;
}
}

int HLYX_PLUGIN_CALL PluginResources::Shape(void* owner, const char* text, uint32_t length,
                                            float fontSize, HlyxShapeInfo* info, HlyxResource* out) {
    if (out) *out = 0;
    if (!owner || !text || !info || info->struct_size != sizeof(*info) || !out ||
        !length || length > 4096 || !std::isfinite(fontSize) || fontSize < 1 || fontSize > 256 ||
        memchr(text, 0, length) || memchr(text, '\n', length) || memchr(text, '\r', length) ||
        !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, (int)length, nullptr, 0) || !Available()) return 0;
    try {
        Guard lock;
        if (!DeviceReady() || !PluginHost::IsActive(owner) ||
            !Renderer::m_Shaper || !Renderer::m_Shaper->IsInitialized()) return 0;
        auto value = std::make_unique<Resource>();
        value->owner = owner;
        value->shape = Renderer::m_Shaper->ShapePluginLine({{std::string(text, length)}}, fontSize, true);
        auto& shape = value->shape;
        if (!shape.completeCoverage || shape.glyphs.empty() || shape.glyphs.size() > 4096 ||
            shape.normalizedText.size() > 16384 ||
            shape.totalWidth < 0 || shape.totalHeight < 0 ||
            shape.totalWidth > 4096 || shape.totalHeight > 1024) return 0;
        value->bytes = shape.normalizedText.size();
        for (const auto& glyph : shape.glyphs) {
            if (glyph.w < 0 || glyph.h < 0 || glyph.w > 4096 || glyph.h > 1024 ||
                glyph.bitmap.size() != size_t(glyph.w) * glyph.h) return 0;
            value->bytes += glyph.bitmap.size();
            if (value->bytes > kBudget) return 0;
        }
        HlyxShapeInfo result{sizeof(result), (uint32_t)shape.glyphs.size(), (uint32_t)shape.normalizedText.size(),
            shape.totalWidth, shape.totalHeight, shape.advanceWidth, shape.primaryLineHeight,
            shape.primaryAscender, shape.primaryDescender};
        if (!Store(std::move(value), out)) return 0;
        *info = result;
        return 1;
    } catch (...) { return 0; }
}

int HLYX_PLUGIN_CALL PluginResources::Glyph(void* owner, HlyxResource id, uint32_t index,
                                            HlyxGlyphInfo* info, uint8_t* alpha, uint32_t capacity) {
    if (!owner || !info || info->struct_size != sizeof(*info) || (!alpha && capacity) || !Available()) return 0;
    try {
        Guard lock;
        if (!DeviceReady() || !PluginHost::IsActive(owner)) return 0;
        Resource* value = Find(owner, id);
        if (!value || value->view || index >= value->shape.glyphs.size()) return 0;
        const auto& g = value->shape.glyphs[index];
        HlyxGlyphInfo result{sizeof(result), g.x, g.y, g.w, g.h, g.advance,
                               g.logicalCluster, (uint32_t)g.bitmap.size()};
        *info = result;
        if (!alpha) return 1;
        if (capacity < g.bitmap.size()) return 0;
        if (!g.bitmap.empty()) memcpy(alpha, g.bitmap.data(), g.bitmap.size());
        return 1;
    } catch (...) { return 0; }
}

int HLYX_PLUGIN_CALL PluginResources::NormalizedText(void* owner, HlyxResource id, char* dst,
                                                      uint32_t capacity, uint32_t* needed) {
    if (!owner || !needed || (!dst && capacity) || !Available()) return 0;
    try {
        Guard lock;
        if (!DeviceReady() || !PluginHost::IsActive(owner)) return 0;
        Resource* value = Find(owner, id);
        if (!value || value->view) return 0;
        const auto& text = value->shape.normalizedText;
        *needed = (uint32_t)text.size();
        if (!dst) return 1;
        if (capacity < text.size()) return 0;
        if (!text.empty()) memcpy(dst, text.data(), text.size());
        return 1;
    } catch (...) { return 0; }
}

int HLYX_PLUGIN_CALL PluginResources::Prepare(void* owner, const HlyxBitmap* bitmap, HlyxResource* out) {
    if (out) *out = 0;
    if (!owner || !bitmap || bitmap->struct_size != sizeof(*bitmap) || !out || !bitmap->rgba ||
        !bitmap->width || !bitmap->height || bitmap->width > 4096 || bitmap->height > 4096 ||
        bitmap->stride < bitmap->width * 4u ||
        uint64_t(bitmap->stride) * bitmap->height > bitmap->byte_count ||
        uint64_t(bitmap->width) * bitmap->height * 4u > 64u * 1024u * 1024u || !Available()) return 0;
    try {
        Guard lock;
        if (!DeviceReady() || !PluginHost::IsActive(owner)) return 0;
        const size_t stride = size_t(bitmap->width) * 4, bytes = stride * bitmap->height;
        if (bytes > kBudget - totalBytes || resources.size() >= 64) return 0;
        std::vector<uint8_t> pixels(bytes);
        for (uint32_t y = 0; y < bitmap->height; ++y)
            memcpy(pixels.data() + size_t(y) * stride, bitmap->rgba + size_t(y) * bitmap->stride, stride);
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = bitmap->width; desc.Height = bitmap->height;
        desc.MipLevels = desc.ArraySize = 1; desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        desc.SampleDesc.Count = 1; desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA data{}; data.pSysMem = pixels.data(); data.SysMemPitch = (UINT)stride;
        auto value = std::make_unique<Resource>();
        value->owner = owner; value->bytes = bytes;
        ID3D11Texture2D* texture = nullptr;
        if (FAILED(Renderer::m_Device->CreateTexture2D(&desc, &data, &texture))) return 0;
        HRESULT hr = Renderer::m_Device->CreateShaderResourceView(texture, nullptr, &value->view);
        texture->Release();
        if (FAILED(hr) || !value->view) return 0;
        return Store(std::move(value), out) ? 1 : 0;
    } catch (...) { return 0; }
}

int HLYX_PLUGIN_CALL PluginResources::Ready(void* owner, HlyxResource id) {
    if (!owner || !Available()) return 0;
    Guard lock;
    return DeviceReady() && PluginHost::IsActive(owner) && Find(owner, id) ? 1 : 0;
}
int HLYX_PLUGIN_CALL PluginResources::Draw(void* owner, HlyxResource id, const HlyxDraw* draw) {
    if (!owner || !draw || draw->struct_size != sizeof(*draw) || !PluginHost::CanDraw(owner) ||
        !Available() || !std::isfinite(draw->x) || !std::isfinite(draw->y) ||
        !std::isfinite(draw->width) || !std::isfinite(draw->height) ||
        draw->width <= 0 || draw->height <= 0 || draw->width > 16384 || draw->height > 16384 ||
        (draw->clip_enabled && (!std::isfinite(draw->clip_left) || !std::isfinite(draw->clip_top) ||
         !std::isfinite(draw->clip_right) || !std::isfinite(draw->clip_bottom) ||
         draw->clip_left >= draw->clip_right || draw->clip_top >= draw->clip_bottom))) return 0;
    try {
        Guard lock;
        Resource* value = Find(owner, id);
        if (!DeviceReady() || !PluginHost::IsActive(owner) || !value || !value->view || frameViews.size() >= 256) return 0;
        value->view->AddRef();
        try { frameViews.push_back(value->view); } catch (...) { value->view->Release(); throw; }
        ImDrawList* dl = ImGui::GetForegroundDrawList();
        ClipGuard clip{dl};
        if (draw->clip_enabled) {
            dl->PushClipRect(ImVec2(draw->clip_left, draw->clip_top),
                             ImVec2(draw->clip_right, draw->clip_bottom), true);
            clip.active = true;
        }
        uint32_t c = draw->rgba;
        dl->AddImage((ImTextureID)value->view, ImVec2(draw->x, draw->y),
                     ImVec2(draw->x + draw->width, draw->y + draw->height), ImVec2(0, 0), ImVec2(1, 1),
                     IM_COL32((c >> 24) & 255, (c >> 16) & 255, (c >> 8) & 255, c & 255));
        return 1;
    } catch (...) { return 0; }
}
int HLYX_PLUGIN_CALL PluginResources::Release(void* owner, HlyxResource id) {
    if (!owner || !Renderer::m_CSInitialized.load(std::memory_order_acquire)) return 0;
    Guard lock;
    auto it = resources.find(id);
    if (it == resources.end() || it->second->owner != owner) return 0;
    totalBytes -= it->second->bytes;
    resources.erase(it);
    return 1;
}
void PluginResources::Invalidate() {
    if (!Renderer::m_CSInitialized.load(std::memory_order_acquire)) return;
    Guard lock;
    resources.clear();
    totalBytes = 0;
}
void PluginResources::EndFrame() {
    for (auto* view : frameViews) view->Release();
    frameViews.clear();
}
void PluginResources::ReleaseOwner(void* owner) {
    if (!Renderer::m_CSInitialized.load(std::memory_order_acquire)) return;
    Guard lock;
    for (auto it = resources.begin(); it != resources.end();) {
        if (it->second->owner == owner) {
            totalBytes -= it->second->bytes;
            it = resources.erase(it);
        } else ++it;
    }
}
