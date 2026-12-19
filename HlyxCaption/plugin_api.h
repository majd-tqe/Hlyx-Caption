/*
 * Hlyx Caption plugin ABI. Windows x64, C ABI.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef HLYX_PLUGIN_API_H
#define HLYX_PLUGIN_API_H
#include <stdint.h>
#include <wchar.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HLYX_PLUGIN_ABI 1u
#define HLYX_VIEWPORT_QUERY "HlyxHost_QueryViewport"
#define HLYX_PLUGIN_ENTRY "HlyxPlugin_Initialize"
#if defined(_WIN32)
#define HLYX_PLUGIN_CALL __cdecl
#else
#define HLYX_PLUGIN_CALL
#endif
#if defined(_MSC_VER)
#pragma pack(push, 8)
#endif

typedef uint64_t HlyxResource; /* 0 is invalid; owned by the host. */
typedef struct HlyxShapeInfo {
    uint32_t struct_size, glyph_count, normalized_bytes;
    int32_t ink_width, ink_height, advance_width;
    int32_t primary_line_height, primary_ascender, primary_descender;
} HlyxShapeInfo;
typedef struct HlyxGlyphInfo {
    uint32_t struct_size;
    int32_t x, y, width, height, advance;
    uint32_t normalized_utf8_cluster, bitmap_bytes;
} HlyxGlyphInfo;
typedef struct HlyxBitmap {
    uint32_t struct_size, width, height, stride;
    const uint8_t* rgba;
    uint32_t byte_count;
} HlyxBitmap;
typedef struct HlyxDraw {
    uint32_t struct_size;
    float x, y, width, height;
    uint32_t rgba;
    uint32_t clip_enabled;
    float clip_left, clip_top, clip_right, clip_bottom;
} HlyxDraw;
/* Optional standalone host export. Returns 1 only when the actual backbuffer,
   client area and ImGui framebuffer agree in full-client pixel coordinates. */
typedef struct HlyxViewport {
    uint32_t struct_size, abi_version, width, height;
} HlyxViewport;
typedef int (HLYX_PLUGIN_CALL *HlyxQueryViewport)(HlyxViewport*);


/* A host-owned, immutable table. Check struct_size before accessing fields
   beyond the required prefix. All callbacks use HLYX_PLUGIN_CALL. */
typedef struct HlyxHost {
    uint32_t struct_size;
    uint32_t abi_version;
    /* Only valid synchronously from on_frame, on its calling thread.
       UTF-8 is length-delimited, single-line, at most 512 bytes.
       x/y and font_size are pixels; rgba is 0xRRGGBBAA.
       Returns 1 on success, 0 if rejected or unavailable. */
    int (HLYX_PLUGIN_CALL *draw_text)(const char* utf8, uint32_t byte_count,
                                      float x, float y, float font_size, uint32_t rgba);
    void* host_context; /* pass back unchanged; valid until process exit */
    /* Single-line UTF-8, strict glyph coverage, size in pixel em units.
       On success returns an owned shape handle and ink/advance metrics. */
    int (HLYX_PLUGIN_CALL *shape_utf8)(void*, const char*, uint32_t, float,
                                       HlyxShapeInfo*, HlyxResource*);
    /* Copies one glyph's tightly packed alpha bitmap. Query its required size
       with alpha=NULL, capacity=0. The output structure is caller-owned. */
    int (HLYX_PLUGIN_CALL *glyph)(void*, HlyxResource, uint32_t,
                                  HlyxGlyphInfo*, uint8_t*, uint32_t);
    /* Copies normalized UTF-8 bytes (not NUL terminated). Query length with
       dst=NULL and capacity=0. needed must be non-NULL. */
    int (HLYX_PLUGIN_CALL *normalized_text)(void*, HlyxResource, char*, uint32_t, uint32_t*);
    /* Copies straight-alpha RGBA8 pixels and creates a shader resource now. */
    int (HLYX_PLUGIN_CALL *prepare_rgba)(void*, const HlyxBitmap*, HlyxResource*);
    int (HLYX_PLUGIN_CALL *ready)(void*, HlyxResource);
    /* Only valid synchronously within this plugin's on_frame callback. */
    int (HLYX_PLUGIN_CALL *draw)(void*, HlyxResource, const HlyxDraw*);
    /* Safe after invalidation; returns 0 for an unknown/foreign handle. */
    int (HLYX_PLUGIN_CALL *release)(void*, HlyxResource);
} HlyxHost;

/* All strings are host-owned, immutable, NUL-terminated UTF-16 paths.
   They and the host table remain valid until process exit. settings_path is
   a private suggested INI path, not an already-opened or created file. */
typedef struct HlyxPluginContext {
    uint32_t struct_size;
    uint32_t abi_version;
    const wchar_t* plugin_id;
    const wchar_t* mod_directory;
    const wchar_t* plugin_directory;
    const wchar_t* settings_path;
} HlyxPluginContext;

typedef struct HlyxFrame {
    uint32_t struct_size;
    uint32_t abi_version;
    float width;
    float height;
    float delta_seconds;
} HlyxFrame;

typedef struct HlyxPlugin {
    uint32_t struct_size;
    uint32_t abi_version;
    void* user_data;
    void (HLYX_PLUGIN_CALL *on_frame)(void* user_data, const HlyxFrame* frame);
    /* Optional. Called only on an explicit, coordinated renderer shutdown,
       not guaranteed on process exit. Do not unload the plugin from it. */
    void (HLYX_PLUGIN_CALL *on_shutdown)(void* user_data);
} HlyxPlugin;

/* Export exactly HlyxPlugin_Initialize with C linkage. Return 1 and fill out
   the complete descriptor to accept; return 0 to decline. The entry point
   runs on the startup worker outside DllMain. No frame is active there. */
typedef int (HLYX_PLUGIN_CALL *HlyxPluginInitialize)(
    const HlyxHost* host, const HlyxPluginContext* context, HlyxPlugin* out_plugin);

#if defined(_MSC_VER)
#pragma pack(pop)
#endif
#ifdef __cplusplus
}
#endif
#endif
