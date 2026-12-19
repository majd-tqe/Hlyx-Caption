#pragma once
#include "plugin_api.h"
#include <cstddef>
#include <string>

struct UiTextImage {
    HlyxResource image = 0;
    int width = 0, height = 0, contentWidth = 0, originX = 0, originY = 0;
};
bool UiSupportedScript(const std::string&);
bool UiBuildText(const std::string&, int lineHeight, size_t visibleUnits, UiTextImage&);
bool UiViewport(int& width, int& height);
void UiRelease(HlyxResource);
uint32_t UiNativeColor(uint32_t);
void UiDrawWeaponNames();
void UiClearWeaponNames();
void UiCopyWeaponNames();
void UiInitExtras();
