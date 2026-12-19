/* Shared add-on text preparation. SPDX-License-Identifier: GPL-3.0-or-later */
#include "ui_primitives.h"
#include "renderer.h"
#include "hud_text_fix_logic.h"
#include <algorithm>
#include <cstring>
#include <vector>

namespace {
struct Handle {
    HlyxResource value = 0;
    ~Handle() { UiRelease(value); }
};
}

uint32_t UiNativeColor(uint32_t c) {
    // Source surface color is R,G,B,A in increasing byte order.
    return ((c & 0xFFu) << 24) | ((c & 0xFF00u) << 8) |
           ((c >> 8) & 0xFF00u) | ((c >> 24) & 0xFFu);
}

bool UiBuildText(const std::string& text, int lineHeight, size_t visibleUnits, UiTextImage& out) {
    out = {};
    if (!g_Host || !g_Host->normalized_text || text.empty() || text.size() > 4096 ||
        text.find_first_of("\r\n") != std::string::npos || !UiSupportedScript(text) ||
        lineHeight < 1 || lineHeight > 256) return false;
    size_t units = 0;
    if (!HudTextFixLogic::CountUtf16CodeUnits(text, units) || !units) return false;
    int lo = 1, hi = 256, best = 0;
    while (lo <= hi) {
        int size = (lo + hi) / 2;
        HlyxShapeInfo info{}; info.struct_size = sizeof(info);
        Handle candidate;
        if (!g_Host->shape_utf8(g_Host->host_context, text.data(), (uint32_t)text.size(),
                                float(size), &info, &candidate.value)) return false;
        if (info.primary_line_height > 0 && info.primary_line_height <= lineHeight) {
            best = size; lo = size + 1;
        } else hi = size - 1;
    }
    if (!best) return false;
    Handle shape;
    HlyxShapeInfo info{}; info.struct_size = sizeof(info);
    if (!g_Host->shape_utf8(g_Host->host_context, text.data(), (uint32_t)text.size(),
                            float(best), &info, &shape.value) ||
        info.ink_width <= 0 || info.ink_height <= 0 || info.ink_height > lineHeight ||
        info.advance_width < 0 || !info.glyph_count || info.glyph_count > 4096) return false;
    // TextScan is measured in original UTF-16 units. The host reports clusters
    // in normalized UTF-8; if normalization changes a partially revealed name,
    // keep the native rendering rather than guess a correspondence.
    if (visibleUnits < units) {
        uint32_t needed = 0;
        if (!g_Host->normalized_text(g_Host->host_context, shape.value, nullptr, 0, &needed) ||
            needed != text.size()) return false;
        std::string normalized(needed, '\0');
        if (!g_Host->normalized_text(g_Host->host_context, shape.value, normalized.data(),
                                     needed, &needed) || normalized != text) return false;
    }
    const int contentWidth = (std::max)(info.ink_width, info.advance_width);
    const int width = contentWidth + 8, height = lineHeight + 8;
    if (width <= 8 || width > 4096 || height > 4096) return false;
    std::vector<HlyxGlyphInfo> glyphs(info.glyph_count);
    for (uint32_t i = 0; i < info.glyph_count; ++i) {
        glyphs[i].struct_size = sizeof(HlyxGlyphInfo);
        if (!g_Host->glyph(g_Host->host_context, shape.value, i, &glyphs[i], nullptr, 0)) return false;
        if (glyphs[i].normalized_utf8_cluster >= text.size() ||
            glyphs[i].width < 0 || glyphs[i].height < 0 ||
            uint64_t(glyphs[i].width) * glyphs[i].height != glyphs[i].bitmap_bytes) return false;
    }
    std::vector<uint8_t> pixels(size_t(width) * height * 4, 0);
    bool ink = false;
    for (uint32_t i = 0; i < info.glyph_count; ++i) {
        auto glyph = glyphs[i];
        if (!glyph.bitmap_bytes) continue;
        std::vector<uint8_t> alpha(glyph.bitmap_bytes);
        if (!g_Host->glyph(g_Host->host_context, shape.value, i, &glyph,
                           alpha.data(), (uint32_t)alpha.size())) return false;
        size_t endUnits = 0;
        if (visibleUnits < units) {
            endUnits = WeaponSelectionTextFix::ClusterEndUnits(text, glyph.normalized_utf8_cluster, glyphs);
            if (endUnits == SIZE_MAX) return false;
        }
        for (int gy = 0; gy < glyph.height; ++gy) for (int gx = 0; gx < glyph.width; ++gx) {
            int x = 4 + glyph.x + gx;
            int y = 4 + (lineHeight - info.ink_height) / 2 + glyph.y + gy;
            if (x < 0 || y < 0 || x >= width || y >= height) return false;
            uint8_t a = alpha[size_t(gy) * glyph.width + gx];
            if (!a) continue;
            ink = true;
            if (visibleUnits < units && endUnits > visibleUnits) continue;
            size_t dst = (size_t(y) * width + x) * 4;
            pixels[dst] = pixels[dst + 1] = pixels[dst + 2] = 255;
            pixels[dst + 3] = (std::max)(pixels[dst + 3], a);
        }
    }
    if (!ink) return false;
    HlyxBitmap bitmap{sizeof(bitmap), (uint32_t)width, (uint32_t)height,
                        (uint32_t)width * 4, pixels.data(), (uint32_t)pixels.size()};
    Handle image;
    if (!g_Host->prepare_rgba(g_Host->host_context, &bitmap, &image.value) ||
        !g_Host->ready(g_Host->host_context, image.value)) return false;
    out = {image.value, width, height, contentWidth, -4, -4};
    image.value = 0;
    return true;
}
