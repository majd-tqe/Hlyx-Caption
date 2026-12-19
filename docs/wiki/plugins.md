# Plugins API

Hlyx Caption can load explicitly enabled, trusted Windows x64 native plugins.
No plugin binary is included or enabled by default. The separate experimental
[UI Modification add-on](ui-modification.md) can be built from source.

## Enable a plugin

With the game closed, place the DLL beside its own optional settings file:

```text
win64/
  wininet.dll
  resources/plugins.ini
  addons/Example/Example.dll
  addons/Example/settings.ini   (optional; interpreted by that plugin)
```

In `resources/plugins.ini`, list only plugins you trust:

```ini
[Plugins]
Example=1
```

The exact value `1` enables the entry. Remove it or use `0` to disable it.
Restart the game after installing, enabling or disabling a plugin; remove its
directory only while the game is closed. `plugins.ini` is separate from the
caption settings and is not created by the host. A missing file, entry or DLL
leaves the core captions available. Each ID must be 1–48 ASCII letters, digits,
`_` or `-`; the folder and DLL must have that ID. A maximum of 16 successfully
loaded DLLs are processed per startup. The host does not scan directories. Plugin-specific
settings are the plugin's responsibility; the suggested path is supplied in
the context and is not created or parsed by the host.

**Trust boundary:** a plugin is native code with the game's full permissions.
There is no sandbox or security guarantee. Loading a DLL executes its Windows
initialization before the host can check its exported ABI, so an incompatible
or malicious DLL can still execute code or crash the game. Install only trusted
DLLs and dependencies. For an explicitly enabled plugin, dependencies may be
loaded from its directory or Windows System32. The host rejects reparse-point
`resources`, `addons`, plugin directory, configuration and plugin DLL paths;
this is not protection against a local attacker who can replace files while
the game starts. Host diagnostics go to the Windows debugger output.

## Plugin interface

Include `HlyxCaption/plugin_api.h`, compile for Windows x64, and export the C
entry point `HlyxPlugin_Initialize`. The public structures use fixed-width
fields, 8-byte packing and `__cdecl` callbacks. ABI version and structure
sizes must be checked before accessing fields. The ABI tag is
`HLYX_PLUGIN_ABI` (`1`). The entry point executes on the mod's startup worker
after `LoadLibraryExW` returns, not from the mod's `DllMain`. A plugin's own
Windows `DllMain` still runs under the loader lock and must follow Windows
loader-lock rules.

The host provides immutable, host-owned UTF-16 paths and a function table,
valid until process exit. Do not free, modify or retain pointers beyond that
lifetime. The plugin owns `user_data` and must keep it and callback code valid
for the process lifetime. The host copies the returned descriptor. It retains
loaded modules and pins itself if it loads a plugin; dynamic unload and
hot-reload are unsupported. No plugin code is called from the host's DllMain.

`on_frame` runs on the render thread while the renderer lock is held, after
caption drawing and before the HTML panel. It must return promptly, must not
wait on a thread that needs the renderer, recursively enter rendering or call
shutdown. The frame pointer is borrowed for that callback only. On explicit,
coordinated renderer shutdown, the host calls the optional `on_shutdown` once
for active plugins outside the loader lock. The current game integration does
not guarantee explicit shutdown or callbacks at process termination; do not
depend on them for persistence. Restart to reactivate after shutdown.

`draw_text` is usable only synchronously inside `on_frame` on that same thread.
It draws one single-line, length-delimited UTF-8 string using the configured
caption fonts and the host's shaping/rendering resources. Coordinates and size
are pixels, color is `0xRRGGBBAA`. It returns `1` when queued, `0` for invalid
input, incomplete glyph coverage, unavailable resources or limits. There are
at most 16 successful text draws per frame across all plugins; text is limited
to 512 bytes, font size to 8–128 pixels and bitmap to 2048×512. Each draw
allocates a transient texture, so plugins should keep their work modest.
Drawing occurs on the foreground overlay, not in the game's native UI tree;
there is no input, game-state, font-selection, wrapping or native HUD API.

## Minimal C example

This example shows the contract; no example binary is shipped:

```c
#include "plugin_api.h"
#include <stddef.h>
#include <string.h>

static const HlyxHost *api;

static void HLYX_PLUGIN_CALL frame(void *user, const HlyxFrame *f) {
    const char text[] = "Example";
    (void)user;
    if (f && f->struct_size >= sizeof(*f) &&
        f->abi_version == HLYX_PLUGIN_ABI)
        api->draw_text(text, (uint32_t)strlen(text), 24.0f, 24.0f,
                       24.0f, 0xFFFFFFFFu);
}

__declspec(dllexport) int HLYX_PLUGIN_CALL HlyxPlugin_Initialize(
    const HlyxHost *host, const HlyxPluginContext *context,
    HlyxPlugin *out) {
    if (!host || !context || !out ||
        host->abi_version != HLYX_PLUGIN_ABI ||
        context->abi_version != HLYX_PLUGIN_ABI ||
        host->struct_size < offsetof(HlyxHost, draw_text) + sizeof(host->draw_text) ||
        !host->draw_text ||
        context->struct_size < sizeof(*context) ||
        out->struct_size < sizeof(*out))
        return 0;
    api = host;
    out->struct_size = sizeof(*out);
    out->abi_version = HLYX_PLUGIN_ABI;
    out->user_data = 0;
    out->on_frame = frame;
    out->on_shutdown = 0;
    return 1;
}
```

In C++ declare the exported entry point `extern "C"`. The host requires the
returned `HlyxPlugin` descriptor to have its exact size and ABI tag. Check
`struct_size` before accessing each service and verify required callbacks are
non-null. The example uses only the `draw_text` prefix.

## Prepared resources

The same `HlyxHost` table provides prepared-resource services. Its opaque
`host_context` must be passed unchanged to each resource operation. The table,
context and callback code have the process-lifetime rules described above.

The host prepares host-owned resources synchronously and returns nonzero opaque
handles. Preparation and inspection can run on a worker thread; all renderer
access is serialized with the host's renderer lock. They require a ready
renderer and multithread-capable D3D11 device; shaping also requires an
initialized font. The host never exposes its C++ objects or a D3D pointer:

- `shape_utf8` validates and shapes one UTF-8 line using the current caption
  fonts, and fails if any glyph is missing or fails rasterization. The caller
  supplies `HlyxShapeInfo.struct_size`; on success it receives ink bounds,
  shaped advance, primary-face line metrics and a shape handle.
- `glyph` copies a glyph's placement, advance, normalized UTF-8 cluster offset
  and tightly packed 8-bit alpha bitmap. Set `alpha=NULL` and capacity zero to
  query `bitmap_bytes` before providing a buffer. Input presentation forms may
  be normalized before shaping: cluster offsets refer to that normalized text,
  not necessarily the original byte offsets. `normalized_text` copies that
  UTF-8 text without a terminator. If a native effect uses positions in the
  original text, a plugin must account for normalization or leave it native.
- `prepare_rgba` copies caller-owned straight-alpha RGBA8 pixels and creates
  the texture before returning its handle. Callers may compose shaped glyphs
  or other pixels themselves. `ready` checks whether a handle still belongs to
  this plugin and remains usable; a shape handle is not a GPU texture.
- `draw` queues a prepared bitmap during this plugin's own `on_frame` callback,
  with a pixel rectangle, `0xRRGGBBAA` tint and optional pixel clip rectangle.
  The host keeps the underlying texture alive through the frame even if the
  plugin releases its handle. `release` frees either type of handle; an
  invalidated or foreign handle returns `0`.

Resource input and output structures are caller-allocated and require their
exact `struct_size`.
Inputs and output buffers are borrowed only for the call. Text is limited to
4096 bytes and a pixel em size of 1–256 (fractional sizes are truncated);
bitmaps to 4096×4096 and 64 MiB, and shaped alpha data to 16 MiB per shape.
Across plugins there are at most 64 resources, a 64 MiB data budget and 256
prepared draws per frame. Results are `1` for success and `0` otherwise.
Handles are invalidated on resize, device/swapchain initialization, font
reload and renderer shutdown; check `ready` and recreate resources as needed.
Resources owned by a plugin are also invalidated if its frame callback faults.
Even a successful `ready` or `draw` is not a guarantee of future presentation:
device loss or a later reset can occur. Do not retain frame pointers or use
the rendering functions from `DllMain`.

The host may also export the optional `HlyxHost_QueryViewport` function,
declared by `HlyxQueryViewport` in `plugin_api.h`. Resolve it by name from the
already loaded host module; its absence must be handled. It returns dimensions
only when the current backbuffer, window client area and ImGui framebuffer
match, the window is not minimized and framebuffer scale is one. It acquires
the renderer lock and can be called outside `on_frame`; callers must avoid lock
inversions. It does not expose a window, device or process handle and does not
prove that any game UI uses the full-client coordinate plane.

This is a low-level rendering boundary, not a game UI replacement. It provides
no game access or interception, automatic snapshots, native screen mapping,
multiline layout, native line-box calibration or automatic text effects.
Shaping retains the caption engine's Arabic/Latin-oriented script behavior;
primary-face metrics do not guarantee matching a game's font or fallback-face
metrics. A plugin that replaces native content must implement and validate its
own synchronization, lifetime, layout and fail-open policy; an available
resource alone does not make suppression safe.
