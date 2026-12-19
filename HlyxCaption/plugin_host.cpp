/*
 * Hlyx Caption optional plugin host.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "plugin_host.h"
#include "plugin_api.h"
#include "plugin_resources.h"
#include <algorithm>
#include <cstddef>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

static_assert(offsetof(HlyxHost, draw_text) == 8 && offsetof(HlyxHost, host_context) == 16 && sizeof(HlyxPluginContext) == 40 &&
              sizeof(HlyxFrame) == 20 && sizeof(HlyxPlugin) == 32,
              "The plugin ABI requires the documented Windows x64 layout");
static_assert(sizeof(HlyxHost) == 80 && sizeof(HlyxShapeInfo) == 36 &&
              sizeof(HlyxGlyphInfo) == 32 && sizeof(HlyxBitmap) == 32 &&
              sizeof(HlyxDraw) == 44, "Unexpected resource ABI layout");

namespace {
struct Plugin {
    HMODULE module = nullptr; // Intentionally retained until process exit.
    std::wstring id, modDir, directory, settings;
    HlyxPluginContext context{};
    HlyxPlugin callbacks{};
    HlyxHost host{};
    std::atomic<bool> active{false};
};
std::vector<std::unique_ptr<Plugin>> plugins;
std::mutex registryMutex;
bool started = false;
thread_local bool inFrame = false;
thread_local void* frameOwner = nullptr;
void Keep(std::unique_ptr<Plugin> plugin) {
    std::lock_guard<std::mutex> lock(registryMutex);
    plugins.push_back(std::move(plugin));
}

int HLYX_PLUGIN_CALL DrawText(const char* text, uint32_t length, float x, float y,
                              float size, uint32_t rgba) {
    if (!inFrame) return 0;
    try { return PluginDrawText(text, length, x, y, size, rgba); }
    catch (...) { return 0; }
}

bool SafeId(const std::wstring& id) {
    if (id.empty() || id.size() > 48) return false;
    for (wchar_t c : id)
        if (!((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
              (c >= L'0' && c <= L'9') || c == L'_' || c == L'-')) return false;
    return true;
}
bool PlainPath(const std::wstring& path, bool directory) {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_REPARSE_POINT) &&
           !!(a & FILE_ATTRIBUTE_DIRECTORY) == directory;
}
void Log(const char* message) { OutputDebugStringA(message); }

// SEH boundaries contain faults in trusted native plugins; they are not a sandbox.
int InvokeInitialize(HlyxPluginInitialize init, const HlyxHost* api,
                     const HlyxPluginContext* context, HlyxPlugin* out) {
    __try { return init(api, context, out); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
bool InvokeFrame(HlyxPlugin* plugin, const HlyxFrame* frame) {
    __try { plugin->on_frame(plugin->user_data, frame); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void InvokeShutdown(HlyxPlugin* plugin) {
    __try { plugin->on_shutdown(plugin->user_data); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}
}

void PluginHost::Start(HMODULE module) {
    if (started) return;
    started = true;
    if (!module) return;
    // Reserve before invoking any plugin: a later vector allocation failure
    // must not invalidate context pointers retained by an initialized plugin.
    plugins.reserve(16);
    wchar_t file[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(module, file, MAX_PATH);
    if (!n || n >= MAX_PATH) return;
    std::wstring root(file, n);
    size_t slash = root.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return;
    root.resize(slash);
    const std::wstring resources = root + L"\\resources";
    const std::wstring addons = root + L"\\addons";
    const std::wstring ini = resources + L"\\plugins.ini";
    if (!PlainPath(resources, true) || !PlainPath(ini, false) || !PlainPath(addons, true)) return;

    wchar_t entries[8192]{};
    DWORD count = GetPrivateProfileSectionW(L"Plugins", entries, 8192, ini.c_str());
    if (count >= 8190) { Log("[Plugins] configuration too large; disabled\n"); return; }
    for (const wchar_t* p = entries; *p && plugins.size() < 16; p += wcslen(p) + 1) {
        std::wstring item(p);
        size_t eq = item.find(L'=');
        if (eq == std::wstring::npos || item.substr(eq + 1) != L"1") continue;
        std::wstring id = item.substr(0, eq);
        if (!SafeId(id)) continue;
        bool duplicate = false;
        for (const auto& existing : plugins)
            if (_wcsicmp(existing->id.c_str(), id.c_str()) == 0) duplicate = true;
        if (duplicate) continue;

        auto plugin = std::make_unique<Plugin>();
        plugin->id = id;
        plugin->modDir = root;
        plugin->directory = addons + L"\\" + id;
        plugin->settings = plugin->directory + L"\\settings.ini";
        const std::wstring dll = plugin->directory + L"\\" + id + L".dll";
        if (!PlainPath(plugin->directory, true) || !PlainPath(dll, false)) continue;
        plugin->module = LoadLibraryExW(dll.c_str(), nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!plugin->module) { Log("[Plugins] load failed\n"); continue; }
        HMODULE pinned = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN, file, &pinned)) {
            Log("[Plugins] cannot pin host; plugin not initialized\n");
            Keep(std::move(plugin));
            continue;
        }
        auto init = reinterpret_cast<HlyxPluginInitialize>(
            GetProcAddress(plugin->module, HLYX_PLUGIN_ENTRY));
        plugin->context = {sizeof(HlyxPluginContext), HLYX_PLUGIN_ABI,
            plugin->id.c_str(), plugin->modDir.c_str(), plugin->directory.c_str(),
            plugin->settings.c_str()};
        plugin->callbacks.struct_size = sizeof(HlyxPlugin);
        plugin->callbacks.abi_version = HLYX_PLUGIN_ABI;
        plugin->host = {sizeof(HlyxHost), HLYX_PLUGIN_ABI, &DrawText, plugin.get(),
            &PluginResources::Shape, &PluginResources::Glyph, &PluginResources::NormalizedText, &PluginResources::Prepare,
            &PluginResources::Ready, &PluginResources::Draw, &PluginResources::Release};
        const int initialized = init ? InvokeInitialize(init, &plugin->host, &plugin->context, &plugin->callbacks) : 0;
        if (initialized == 1 &&
            plugin->callbacks.struct_size == sizeof(HlyxPlugin) &&
            plugin->callbacks.abi_version == HLYX_PLUGIN_ABI && plugin->callbacks.on_frame) {
            plugin->active = true;
            Log("[Plugins] initialized\n");
        } else {
            Log("[Plugins] incompatible or initialization failed\n");
        }
        Keep(std::move(plugin));
    }
}

void PluginHost::Frame(float width, float height, float deltaSeconds) {
    if (inFrame) return;
    HlyxFrame frame{sizeof(HlyxFrame), HLYX_PLUGIN_ABI, width, height, deltaSeconds};
    inFrame = true;
    for (const auto& plugin : plugins) {
        frameOwner = plugin.get();
        if (plugin->active && !InvokeFrame(&plugin->callbacks, &frame)) {
            plugin->active = false;
            PluginResources::ReleaseOwner(plugin.get());
            Log("[Plugins] frame callback faulted; disabled\n");
        }
    }
    frameOwner = nullptr;
    inFrame = false;
}
bool PluginHost::CanDraw(void* owner) { return inFrame && frameOwner == owner; }
bool PluginHost::IsActive(void* owner) {
    if (!owner) return false;
    std::lock_guard<std::mutex> lock(registryMutex);
    for (const auto& plugin : plugins)
        if (plugin.get() == owner) return plugin->active.load(std::memory_order_acquire);
    return false;
}
void PluginHost::Shutdown() {
    for (const auto& plugin : plugins) {
        if (plugin->active && plugin->callbacks.on_shutdown)
            InvokeShutdown(&plugin->callbacks);
        plugin->active = false;
    }
}
