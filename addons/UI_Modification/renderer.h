#pragma once
#include <Windows.h>
#include <atomic>
#include <cstdint>
#include "config.h"
#include "hud_text_fix_logic.h"
#include "plugin_api.h"
#include "weapon_selection_text_fix.h"

// Plugin-owned synchronization and snapshots; no private core C++ objects.
class Renderer {
public:
    static CRITICAL_SECTION m_CS;
    static std::atomic<bool> m_CSInitialized;
    static std::atomic<bool> m_ShuttingDown;
    static bool TrySetHudText(const HudTextMessage&);
    static void ClearHudText(uintptr_t);
    static std::shared_ptr<WeaponSelectionTextFix::Snapshot> PrepareWeaponName(const WeaponSelectionTextFix::Name&);
    static bool ObserveWeaponName(const std::shared_ptr<WeaponSelectionTextFix::Snapshot>&);
    static void ClearWeaponName(uintptr_t, uintptr_t);
};
extern const HlyxHost* g_Host;
extern HlyxQueryViewport g_QueryViewport;
bool UiHookEntryAvailable(uintptr_t);
void InitializeHudTextFix();
void UL_LogToFile(const char* format, ...);
