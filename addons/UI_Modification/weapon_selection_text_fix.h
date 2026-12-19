/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Hlyx Caption Contributors
 */
#pragma once
#include <windows.h>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include "plugin_api.h"

namespace WeaponSelectionTextFix {
struct RuntimeSites {
    uintptr_t boxFunction = 0, paintFunction = 0, selectionVtable = 0;
    uintptr_t conversionReturn = 0, conversionImportSlot = 0, nameDrawReturn = 0;
    uint32_t peTimestamp = 0, imageSize = 0;
    const char* profile = "";
};
struct Name {
    uintptr_t hud = 0, weapon = 0; // opaque keys; never dereferenced by renderer
    std::string text;
    int x = 0, y = 0, fontHeight = 0;
    float boxWidth = 0, scan = 0;
    uint32_t color = 0;
};
struct Snapshot {
    ~Snapshot();
    Name name;
    HlyxResource image = 0;
    int width = 0, height = 0, originX = 0, originY = 0;
    int shapedWidth = 0;
    int viewportWidth = 0, viewportHeight = 0;
    uint64_t generation = 0;
    double observedAt = 0, interval = 1.0 / 60.0;
};
bool DiscoverClientSites(HMODULE client, RuntimeSites& sites, std::string& reason);
bool IsEnabled();
// Pure capture validation and exact call-path gate, also used by native tests.
bool ValidateName(const Name& name, size_t& units, size_t& visibleUnits);
bool IsNameCall(const RuntimeSites& sites, uintptr_t caller, void* surface,
                void* scopedSurface, bool selected, bool captured);
size_t ClusterEndUnits(const std::string& text, size_t start,
                       const std::vector<HlyxGlyphInfo>& glyphs);
void Initialize(); // after shared MinHook initialization / renderer synchronization
// Hook trampolines/locks remain process-lifetime, matching existing hook ownership.
// Renderer shutdown invalidates generations and releases only renderer-owned refs.
}
