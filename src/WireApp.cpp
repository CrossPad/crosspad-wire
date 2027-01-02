// SPDX-License-Identifier: GPL-3.0-or-later
//
// Wire: sixteen strings to strike and to bow. The one app of the wire
// firmware kit (no sampler, no song, no radio): the render is Wire's engine
// on the FX bus, out to the speakers and phones, the line out and USB.
//
// The pads play from their own task, straight into the engine's atomics; the
// screen, the pads' light and the encoder live on the LVGL thread.

#include <algorithm>
#include <atomic>
#include <cmath>
#include <chrono>
#include <memory>
#include <thread>

#include <crosspad/app/AppRegistrar.hpp>
#include <crosspad/audio/IFxBus.hpp>
#include <crosspad/led/RgbColor.hpp>
#include <crosspad/pad/IPadLogicHandler.hpp>
#include <crosspad/pad/PadManager.hpp>
#include <crosspad/platform/PlatformServices.hpp>
#include <crosspad/settings/IKeyValueStore.hpp>

#include "crosspad-gui/components/app_icon.h"
#include "crosspad-gui/components/boot_splash.h"
#include "crosspad-gui/components/nav_group.h"
#include "crosspad-gui/components/power_gesture.h"
#include "crosspad-gui/components/ui_modal.h"
#include "crosspad-gui/fw/IFwViewService.h"
#include "crosspad-gui/platform/IGuiPlatform.h"
#include "crosspad-gui/widgets/gui_helpers.h"

#include "lvgl.h"

#include "WireEngine.hpp"
#include "PadTouch.hpp"
#include "WireUi.hpp"

namespace {

constexpr const char* kPadLogicName = "Wire";
constexpr uint32_t kTickMs = 30;
constexpr float kPressStep = 0.07f;            // a detent of the encoder on the held pads' bow

wire::WireEngine s_engine;     // lives as long as the firmware: the render may hold it a block after detach

crosspad::IFxBus* bus() { return crosspad::getPlatformServices().fxBus; }

/* ── The pads (their own task) ───────────────────────────────────────── */

std::atomic<uint16_t> s_held{0};
/* The bow on a held pad is the finger's pressure plus what the encoder adds;
 * neither until it has said something, so the engine's own soft bow stands. */
std::atomic<float> s_finger[16], s_knob[16];
std::atomic<int> s_pressure[16], s_pan[16];

void sendBow(int pad)
{
    s_engine.bow(pad, s_finger[pad].load(std::memory_order_relaxed) + s_knob[pad].load(std::memory_order_relaxed));
}

class WirePadLogic : public crosspad::IPadLogicHandler {
public:
    void onActivate(crosspad::PadManager&) override {}
    void onDeactivate(crosspad::PadManager& pm) override
    {
        s_held = 0;
        for (uint8_t i = 0; i < 16; ++i) {
            s_engine.release(i);
            pm.setPadColor(i, crosspad::RgbColor(0, 0, 0));
        }
    }
    void onPadPress(crosspad::PadManager&, uint8_t pad, uint8_t velocity) override
    {
        if (pad > 15) return;
        s_finger[pad] = 0;
        s_knob[pad] = 0;
        s_pressure[pad] = s_pan[pad] = 0;
        s_engine.tone(pad, 0);
        s_engine.press(pad, (float)velocity / 127.0f);
        s_held.fetch_or((uint16_t)(1u << pad));
    }
    void onPadRelease(crosspad::PadManager&, uint8_t pad) override
    {
        if (pad > 15) return;
        s_held.fetch_and((uint16_t)~(1u << pad));
        s_engine.release(pad);
    }
    void onPadPressure(crosspad::PadManager&, uint8_t pad, uint8_t pressure) override
    {
        if (pad > 15 || !(s_held.load() >> pad & 1)) return;
        s_pressure[pad] = pressure;
        touch(pad);
    }
    void onPadPan(crosspad::PadManager&, uint8_t pad, int8_t pan) override
    {
        if (pad > 15 || !(s_held.load() >> pad & 1)) return;
        s_pan[pad] = pan;
        touch(pad);
    }

private:
    /* The pad's left is the bow over the fingerboard, soft; its right is the
     * bow at the bridge, bright. */
    static void touch(uint8_t pad)
    {
        const PadTouch t = PadTouch::from(s_pressure[pad].load(), s_pan[pad].load());
        s_finger[pad] = t.force;
        // A firm press fills both halves and leans little: small leans count for more.
        s_engine.tone(pad, std::copysign(std::pow(std::fabs(t.lean), 0.6f), t.lean));
        sendBow(pad);
    }
};
std::shared_ptr<WirePadLogic> s_padLogic;

/* ── LVGL thread ─────────────────────────────────────────────────────── */

lv_timer_t* s_timer = nullptr;
lv_group_t* s_group = nullptr;
lv_obj_t* s_input = nullptr;
uint32_t s_backToken = 0;
uint32_t s_padColor[16];
bool s_greeted = false;

/* What the encoder has set, kept: written once it has stood still a while. */
constexpr const char* kNs = "wire";
constexpr uint32_t kSaveAfterMs = 2000;
WireSettings s_kept, s_seen;
uint32_t s_seenAt = 0;

void restore()
{
    crosspad::IKeyValueStore* kv = crosspad::getPlatformServices().kvStore;
    if (kv && kv->readBool(kNs, "saved", false)) {
        wire_ui_restore({(int)kv->readI32(kNs, "material", 0), (int)kv->readI32(kNs, "bloom", 0),
                         (int)kv->readI32(kNs, "tuning", 0), (int)kv->readI32(kNs, "key", 0)});
    }
    s_kept = s_seen = wire_ui_settings();
}

void keep(bool now)
{
    const WireSettings w = wire_ui_settings();
    if (!(w == s_seen)) {
        s_seen = w;
        s_seenAt = lv_tick_get();
    }
    if (w == s_kept || (!now && lv_tick_elaps(s_seenAt) < kSaveAfterMs)) return;
    s_kept = w;
    crosspad::IKeyValueStore* kv = crosspad::getPlatformServices().kvStore;
    if (!kv) return;
    kv->saveI32(kNs, "material", w.material);
    kv->saveI32(kNs, "bloom", w.bloom);
    kv->saveI32(kNs, "tuning", w.tuning);
    kv->saveI32(kNs, "key", w.key);
    kv->saveBool(kNs, "saved", true);
}

void tick(lv_timer_t*)
{
    keep(false);
    // Once it can be seen, a hand over the strings from low to high: this is
    // what is here. Not over somebody already playing.
    if (!s_greeted && !boot_splash_active()) {
        s_greeted = true;
        for (int s = 0; s < wire::kStrings && !s_held.load(); ++s) s_engine.pluck(s, 0.24f, 60.0f * (float)s);
    }
    wire_ui_tick(s_held.load());
    crosspad::PadManager& pm = crosspad::getPadManager();
    for (uint8_t i = 0; i < 16; ++i) {
        const uint32_t c = wire_ui_pad_color(i);
        if (c == s_padColor[i]) continue;
        s_padColor[i] = c;
        pm.setPadColor(i, crosspad::RgbColor((uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c));
    }
}

/* A turn with pads held leans on their bows, else it turns the parameter
 * shown; the switch goes to the next one. */
void onEncoderKey(lv_event_t* e)
{
    const uint32_t k = lv_event_get_key(e);
    if (k != LV_KEY_LEFT && k != LV_KEY_RIGHT && k != LV_KEY_ENTER) return;
    lv_event_stop_processing(e);
    if (k == LV_KEY_ENTER) {
        wire_ui_next();
        return;
    }
    const int dir = k == LV_KEY_RIGHT ? 1 : -1;
    const uint16_t held = s_held.load();
    if (!held) {
        wire_ui_turn(dir);
        return;
    }
    float top = 0;
    for (int i = 0; i < 16; ++i) {
        if (!(held >> i & 1)) continue;
        const float finger = s_finger[i].load();
        float knob = s_knob[i].load();
        // The first turn goes on from the bow the engine has put there itself.
        if (knob == 0) knob = std::max(s_engine.bowOn(i) - finger, 0.0f);
        const float all = std::clamp(finger + knob + kPressStep * (float)dir, 0.0f, 1.0f);
        s_knob[i] = all - finger;
        sendBow(i);
        top = std::max(top, all);
    }
    wire_ui_pressed_harder(top);
}

/* In a kit with a home screen the click closes the app; alone in its own there
 * is only the launcher to go back to, and a hand is laid across the strings
 * while it asks. */
bool onPowerBack(void*)
{
#ifdef WIRE_ONLY_APP
    s_engine.dampAll();
    ui_modal_confirm("Leave Wire", "Leave Wire and restart the CrossPad?", "Leave", "Cancel",
                     [](bool yes, void*) {
                         if (!yes) return;
                         keep(true);
                         crosspad_gui::fwViewService().flowSwitchAndRestart(true);
                     },
                     nullptr, nullptr);
    return true;
#else
    return false;
#endif
}

lv_obj_t* lv_CreateWire(lv_obj_t* parent, App* app)
{
    (void)app;
    restore();
    lv_obj_t* root = wire_ui_create(parent, s_engine);

    /* One object always in edit mode, so a turn is a key here rather than a
     * move of focus. */
    s_input = lv_obj_create(root);
    lv_obj_remove_style_all(s_input);
    lv_obj_set_size(s_input, 1, 1);
    s_group = crosspad_gui::nav_group_open();
    lv_group_add_obj(s_group, s_input);
    lv_obj_add_event_cb(s_input, onEncoderKey, static_cast<lv_event_code_t>(LV_EVENT_KEY | LV_EVENT_PREPROCESS),
                        nullptr);
    lv_group_focus_obj(s_input);
    lv_group_set_editing(s_group, true);
    s_backToken = crosspad_gui::ui_back_push(onPowerBack, nullptr);

    if (!s_padLogic) {
        s_padLogic = std::make_shared<WirePadLogic>();
        crosspad::getPadManager().registerPadLogic(kPadLogicName, s_padLogic);
    }
    if (crosspad::IFxBus* b = bus()) {
        for (int s = 0; s < (int)crosspad::FxSource::Count; ++s) b->setSend((crosspad::FxSource)s, 0.0f);
        for (int o = 0; o < (int)crosspad::FxOutput::Count; ++o) b->setReturn((crosspad::FxOutput)o, true);
        b->attach(&s_engine);
    }
    for (auto& c : s_padColor) c = 0xFFFFFFFFu;
    s_greeted = false;
    s_timer = lv_timer_create(tick, kTickMs, nullptr);
    return root;
}

void lv_DestroyWire(lv_obj_t* root)
{
    if (s_timer) {
        lv_timer_delete(s_timer);
        s_timer = nullptr;
    }
    keep(true);
    s_engine.dampAll();
    if (crosspad::IFxBus* b = bus()) b->detach();
    /* The render may still be inside its last block; a few later it is not, and
     * the memory goes before the next app asks for its own. */
    std::this_thread::sleep_for(std::chrono::milliseconds(8));
    s_engine.unload();
    crosspad_gui::ui_back_remove(s_backToken);
    s_backToken = 0;
    crosspad_gui::nav_group_close(s_group);
    s_input = nullptr;
    wire_ui_forget();
    if (root) lv_obj_delete_async(root);
}

} // namespace

REGISTER_APP_PL(Wire, nullptr, crosspad_gui::resolveAppIcon("wire.png"), lv_CreateWire, lv_DestroyWire, nullptr,
                nullptr, nullptr, 0, kPadLogicName)
