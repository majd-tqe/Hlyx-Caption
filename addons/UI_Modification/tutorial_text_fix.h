/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "hud_text_fix.h"

// Independent named-title module. No parameterized
// game_text or arbitrary boxed messages are routed here.
namespace TutorialTextFix {
bool IsEnabled();
bool IsNamedMessage(void* object, uintptr_t titleGlobalSlot);
bool CaptureMessage(void* object, uintptr_t titleGlobalSlot, uintptr_t surfaceGlobalSlot,
                    const std::string& token, const std::string& localized,
                    float elapsed, int fontHeight, HudTextMessage& out);
bool TryReplace(const HudTextMessage& message);
struct Box { int x, y, width, height; uint32_t color; };
int Anchor(float normalized, int extent, int content, int block);
Box ComputeBox(int x, int y, int width, int height, int fontHeight,
               float boxSize, uint32_t color, int fade);
}
