/* Weapon-name snapshots. SPDX-License-Identifier: GPL-3.0-or-later */
#include "renderer.h"
#include "ui_primitives.h"
#include <algorithm>
#include <vector>

namespace {
using Weapon = WeaponSelectionTextFix::Snapshot;
std::vector<std::shared_ptr<Weapon>> weapons, weaponFrame;
struct Guard {
    Guard() { EnterCriticalSection(&Renderer::m_CS); }
    ~Guard() { LeaveCriticalSection(&Renderer::m_CS); }
};
double Now() { return double(GetTickCount64()) / 1000.0; }
bool WeaponCurrent(const Weapon& p, int w, int h) {
    return !Renderer::m_ShuttingDown.load(std::memory_order_acquire) &&
        g_Config.weapon_selection_text_fix_enabled && p.image &&
        p.viewportWidth == w && p.viewportHeight == h &&
        g_Host->ready(g_Host->host_context, p.image);
}
}

WeaponSelectionTextFix::Snapshot::~Snapshot() { UiRelease(image); }

std::shared_ptr<WeaponSelectionTextFix::Snapshot> Renderer::PrepareWeaponName(const WeaponSelectionTextFix::Name& name) {
    if (!m_CSInitialized.load(std::memory_order_acquire)) return {};
    Guard guard;
    size_t units = 0, visible = 0;
    int w = 0, h = 0;
    if (m_ShuttingDown.load(std::memory_order_acquire) || !g_Config.weapon_selection_text_fix_enabled ||
        !WeaponSelectionTextFix::ValidateName(name, units, visible) || !UiViewport(w, h)) return {};
    auto result = std::make_shared<Weapon>();
    result->name = name;
    UiTextImage image;
    if (!UiBuildText(name.text, name.fontHeight, visible, image)) return {};
    result->image = image.image;
    result->width = image.width; result->height = image.height;
    result->originX = image.originX; result->originY = image.originY;
    result->shapedWidth = image.contentWidth;
    result->viewportWidth = w; result->viewportHeight = h;
    return result;
}

bool Renderer::ObserveWeaponName(const std::shared_ptr<Weapon>& p) {
    if (!p || !m_CSInitialized.load(std::memory_order_acquire)) return false;
    Guard guard;
    int w = 0, h = 0;
    if (!UiViewport(w, h) || !WeaponCurrent(*p, w, h)) return false;
    const double now = Now();
    weapons.erase(std::remove_if(weapons.begin(), weapons.end(), [&](const auto& old) {
        return old->name.hud == p->name.hud && old->name.weapon != p->name.weapon;
    }), weapons.end());
    auto old = std::find_if(weapons.begin(), weapons.end(), [&](const auto& v) {
        return v->name.hud == p->name.hud && v->name.weapon == p->name.weapon;
    });
    if (old != weapons.end()) {
        const double interval = now - (*old)->observedAt;
        if (interval > 0 && interval <= .25) p->interval = interval;
        *old = p;
    } else {
        if (weapons.size() >= 16) return false;
        weapons.push_back(p);
    }
    p->observedAt = now;
    return true;
}
void Renderer::ClearWeaponName(uintptr_t hud, uintptr_t weapon) {
    if (!m_CSInitialized.load(std::memory_order_acquire)) return;
    Guard guard;
    weapons.erase(std::remove_if(weapons.begin(), weapons.end(), [&](const auto& p) {
        return p->name.hud == hud && p->name.weapon == weapon;
    }), weapons.end());
}

// Called only with the add-on lock already held on the render thread.
void UiCopyWeaponNames() {
    if (weapons.empty()) { weaponFrame.clear(); return; }
    const double now = Now();
    int w = 0, h = 0;
    const bool viewport = UiViewport(w, h);
    weapons.erase(std::remove_if(weapons.begin(), weapons.end(), [&](const auto& p) {
        return !viewport || !WeaponCurrent(*p, w, h) || now < p->observedAt || now - p->observedAt > .25;
    }), weapons.end());
    weaponFrame = weapons;
}
void UiDrawWeaponNames() {
    if (weaponFrame.empty()) return;
    int w = 0, h = 0;
    if (!UiViewport(w, h)) return;
    const double now = Now();
    for (const auto& p : weaponFrame) {
        if (!WeaponCurrent(*p, w, h) || !HudTextFixLogic::IsObservationLive(now, p->observedAt, p->interval)) continue;
        HlyxDraw draw{}; draw.struct_size = sizeof(draw);
        draw.x = float(int((p->name.boxWidth - float(p->shapedWidth)) * .5f + float(p->name.x)) + p->originX);
        draw.y = float(p->name.y + p->originY);
        draw.width = float(p->width); draw.height = float(p->height); draw.rgba = UiNativeColor(p->name.color);
        g_Host->draw(g_Host->host_context, p->image, &draw);
    }
}
void UiClearWeaponNames() { weapons.clear(); weaponFrame.clear(); }
void UiInitExtras() {
    weapons.reserve(16); weaponFrame.reserve(16);
}
