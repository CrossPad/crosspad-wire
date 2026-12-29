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

#include "crosspad-gui/components/app_icon.h"
#include "crosspad-gui/components/boot_splash.h"
#include "crosspad-gui/components/nav_group.h"
#include "crosspad-gui/components/power_gesture.h"
#include "crosspad-gui/platform/IGuiPlatform.h"
#include "crosspad-gui/widgets/gui_helpers.h"

#include "lvgl.h"

#include "WireEngine.hpp"
#include "WireUi.hpp"

namespace {

constexpr const char* kPadLogicName = "Wire";
constexpr uint32_t kTickMs = 30;
constexpr float kFullPressure = 127.0f;        // what the pads send at the most; more counts as that
constexpr float kPressStep = 0.07f;            // a detent of the encoder on the held pads' bow

wire::WireEngine s_engine;     // lives as long as the firmware: the render may hold it a block after detach

crosspad::IFxBus* bus() { return crosspad::getPlatformServices().fxBus; }

/* ── The pads (their own task) ───────────────────────────────────────── */

std::atomic<uint16_t> s_held{0};
/* The bow on a held pad is the finger's pressure plus what the encoder adds;
 * neither until it has said something, so the engine's own soft bow stands. */
std::atomic<float> s_finger[16], s_knob[16];
std::atomic<int> s_panRef[16];
constexpr int kNoPan = 999;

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
        s_panRef[pad] = kNoPan;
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
        s_finger[pad] = std::min((float)pressure / kFullPressure, 1.0f);
        sendBow(pad);
    }
    /* The finger rolled to a side pulls the string: from where it landed, up
     * to a semitone each way. */
    void onPadPan(crosspad::PadManager&, uint8_t pad, int8_t pan) override
    {
        if (pad > 15 || !(s_held.load() >> pad & 1)) return;
        if (s_panRef[pad] == kNoPan) s_panRef[pad] = pan;
        const float off = (float)(pan - s_panRef[pad]) / 64.0f, dead = 0.12f;
        s_engine.bend(pad, std::fabs(off) < dead ? 0.0f : std::clamp(off > 0 ? off - dead : off + dead, -1.0f, 1.0f));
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

void tick(lv_timer_t*)
{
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

/* The power button's click: a hand laid across all the strings; with none
 * ringing it closes the app, unless it is the one app of its kit. */
bool onPowerBack(void*)
{
#ifndef WIRE_ONLY_APP
    bool ringing = false;
    for (int i = 0; i < wire::kStrings; ++i) ringing |= s_engine.amp(i) > 0.004f;
    if (!ringing) return false;
#endif
    s_engine.dampAll();
    return true;
}

lv_obj_t* lv_CreateWire(lv_obj_t* parent, App* app)
{
    (void)app;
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
