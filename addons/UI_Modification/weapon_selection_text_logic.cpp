/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "weapon_selection_text_fix.h"
#include "hud_text_fix_logic.h"
#include <cmath>

namespace WeaponSelectionTextFix {
bool ValidateName(const Name& n, size_t& units, size_t& visibleUnits) {
    units = visibleUnits = 0;
    if (!n.hud || !n.weapon || n.text.empty() || n.text.size() > 508 ||
        n.text.find_first_of("\r\n") != std::string::npos ||
        n.text.find('\0') != std::string::npos || !HudTextFixLogic::IsValidUtf8(n.text) ||
        !HudTextFixLogic::CountUtf16CodeUnits(n.text, units) || units == 0 || units > 127 ||
        n.fontHeight < 1 || n.fontHeight > 256 || !std::isfinite(n.scan) || n.scan < 0 || n.scan > 1 ||
        !std::isfinite(n.boxWidth) || n.boxWidth < 1 || n.boxWidth > 16384 ||
        n.x < -16384 || n.x > 16384 || n.y < -16384 || n.y > 16384) return false;
    // Mirrors the native float multiplication / cvttss2si. Cluster visibility
    // is tested against this UTF-16 boundary, never by truncating input text.
    visibleUnits = static_cast<size_t>(static_cast<float>(units) * n.scan);
    return true;
}
bool IsNameCall(const RuntimeSites& s, uintptr_t caller, void* surface,
                void* scopedSurface, bool selected, bool captured) {
    return selected && captured && surface && surface == scopedSurface &&
           s.nameDrawReturn && caller == s.nameDrawReturn;
}
size_t ClusterEndUnits(const std::string& text, size_t start, const std::vector<HlyxGlyphInfo>& glyphs) {
    size_t end = text.size();
    for (const auto& glyph : glyphs)
        if (glyph.normalized_utf8_cluster > start && glyph.normalized_utf8_cluster < end)
            end = glyph.normalized_utf8_cluster;
    size_t units = 0;
    if (start >= text.size() || !HudTextFixLogic::CountUtf16CodeUnits(text.substr(0, end), units)) return SIZE_MAX;
    return units;
}
}
