#pragma once
#include <Windows.h>
#include <cstdint>

namespace PluginHost {
void Start(HMODULE module);
void Frame(float width, float height, float deltaSeconds);
void Shutdown();
bool CanDraw(void* owner);
bool IsActive(void* owner);
}

// Renderer-owned implementation, callable only while PluginHost::Frame runs.
int PluginDrawText(const char* text, uint32_t length, float x, float y,
                   float size, uint32_t rgba);
