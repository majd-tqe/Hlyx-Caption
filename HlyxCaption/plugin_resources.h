#pragma once
#include "plugin_api.h"

class PluginResources {
public:
    static int HLYX_PLUGIN_CALL Shape(void*, const char*, uint32_t, float, HlyxShapeInfo*, HlyxResource*);
    static int HLYX_PLUGIN_CALL Glyph(void*, HlyxResource, uint32_t, HlyxGlyphInfo*, uint8_t*, uint32_t);
    static int HLYX_PLUGIN_CALL NormalizedText(void*, HlyxResource, char*, uint32_t, uint32_t*);
    static int HLYX_PLUGIN_CALL Prepare(void*, const HlyxBitmap*, HlyxResource*);
    static int HLYX_PLUGIN_CALL Ready(void*, HlyxResource);
    static int HLYX_PLUGIN_CALL Draw(void*, HlyxResource, const HlyxDraw*);
    static int HLYX_PLUGIN_CALL Release(void*, HlyxResource);
    static void Invalidate();
    static void EndFrame();
    static void ReleaseOwner(void*);
};
