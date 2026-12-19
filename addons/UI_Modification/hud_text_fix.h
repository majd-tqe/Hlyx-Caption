/*
 * Hlyx Caption — original project source
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Hlyx Caption Contributors
 */

#pragma once

#include "hud_text_fix_logic.h"

#include <windows.h>
#include <cstdint>
#include <string>

namespace HudTextFix {

struct RuntimeSites {
    uintptr_t renderFunction = 0;
    uintptr_t localizationGlobalSlot = 0;
    uintptr_t defaultFontHandleSlot = 0;
    uint32_t peTimestamp = 0;
    uint32_t imageSize = 0;
    const char* signatureChoice = "";
};

// Runtime-discover and byte-structure-check the localization/draw function
// and its active-message call site. No image-relative address is baked in.
bool DiscoverClientSites(HMODULE client, RuntimeSites& out, std::string& reason);
bool DiscoverTutorialSites(HMODULE client, const RuntimeSites& shared,
                          uintptr_t& titleSlot, uintptr_t& surfaceSlot, std::string& reason);
// Snapshot the persisted setting under the renderer/config lock. Reset writes
// the aggregate config under the same lock while the game hook may run.
bool IsEnabled();

// Safely copy only fields verified in the game_text -> message construction
// path and the complete UTF-8 key/display strings at the render boundary.
bool CaptureMessage(void* messageObject,
                    const std::string& token,
                    const std::string& localizedText,
                    float elapsed,
                    int fontHeight,
                    HudTextMessage& out, bool allowBackground = false);
bool IsSupportedMessage(const HudTextMessage& message);

// Returns true only when a game_text message has been fully shaped with coverage and
// its replacement texture is ready. Every other condition fails open.
bool TryReplace(const HudTextMessage& message);
void Clear(uintptr_t messageIdentity);

} // namespace HudTextFix
