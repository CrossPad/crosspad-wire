// SPDX-License-Identifier: GPL-3.0-or-later
#include "WireUi.hpp"

#include "crosspad-gui/components/touch_gesture.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

using wire::kStrings;

namespace {

constexpr uint32_t kBack = 0x07080C;
constexpr uint32_t kHair = 0xFFF1D0;        // the bow
constexpr uint32_t kText = 0xF4F4F8;
constexpr uint32_t kDim = 0x8A8A9A;
constexpr uint32_t kHint = 0xFFD27A;
/* A note's colour; the same note an octave away has the same one, and those
 * are the strings that wake each other. 0 is home. */
constexpr uint32_t kKin[6] = {0xFFA51E, 0xFF4B5C, 0xD65CFF, 0x3D8BFF, 0x1FE0A8, 0xB8E62E};

constexpr int kSegments = 12;               // of a drawn string
constexpr int kReach = 11;                  // px a string swings to a side
constexpr float kTop = 7;
constexpr float kBowAt = 0.86f;             // down the string

enum Param { Material, Bloom, Tune, Key, kParams };
constexpr const char* kNames[kParams] = {"MATERIAL", "BLOOM", "TUNING", "KEY"};
constexpr const char* kKeys[] = {"A", "Bb", "B", "C", "C#", "D", "Eb", "E", "F", "F#", "G", "G#"};

/* One hint at a time, each until it is done once. */
enum Hint { HitPad, HoldPad, TurnHeld, Strum, NoHint };
constexpr const char* kHints[] = {"HIT A PAD", "HOLD IT: IT BOWS", "HOLD + TURN: LEAN ON IT", "SWIPE THE STRINGS", ""};

struct {
    lv_obj_t *root, *stage, *panel;
} U;

struct {
    wire::WireEngine* e;
    float k = 1;                            // display pixels a design pixel
    // What the encoder set; kept while the app is closed.
    float material = 1.0f, bloom = 0.5f;
    int tuning = 0, key = 0, param = Material;

    float swing[kStrings][kSegments + 1];   // px to the side, as last drawn
    float show[kStrings];                   // brightness 0..1, eased
    float bow[kStrings];
    float hair[kStrings];                   // where the bow has got to
    bool still[kStrings];
    float press = -1;                       // the encoder's bow, shown while >= 0
    uint16_t held = 0;
    int hint = HitPad;
    uint32_t done = 0;                      // a bit per hint already followed
    uint32_t hintSince = 0;
    int lastX = -1;                         // the finger on the screen
    int touched = -1;                       // the string it came down on, still
    bool strummed = false;
} S;

lv_color_t C(uint32_t h) { return lv_color_hex(h); }
uint32_t mix(uint32_t a, uint32_t b, float t)
{
    t = std::clamp(t, 0.0f, 1.0f);
    uint32_t out = 0;
    for (int s = 0; s <= 16; s += 8) {
        const float x = (float)((a >> s) & 255), y = (float)((b >> s) & 255);
        out |= (uint32_t)(x + (y - x) * t + 0.5f) << s;
    }
    return out;
}
uint32_t colour(int s) { return kKin[wire::kTuningDefs[S.tuning].kin[s]]; }

float stringX(int s) { return 12.0f + 19.7f * (float)s; }
float stringEnd(int s) { return 122.0f + 106.0f * std::exp(-(float)s / 5.0f); }
int px(float v) { return (int)std::lround(v * S.k); }

void stringArea(int s, lv_area_t* a)
{
    lv_area_t o;
    lv_obj_get_coords(U.stage, &o);
    a->x1 = o.x1 + px(stringX(s) - kReach - 3);
    a->x2 = o.x1 + px(stringX(s) + kReach + 3);
    a->y1 = o.y1;
    a->y2 = o.y1 + px(stringEnd(s) + 5);
}

/* ── Drawing ─────────────────────────────────────────────────────────── */

void rect(lv_layer_t* l, float x1, float y1, float x2, float y2, uint32_t c, lv_opa_t opa, int radius, const lv_area_t& o)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = C(c);
    d.bg_opa = opa;
    d.radius = radius;
    lv_area_t a = {(int32_t)(o.x1 + px(x1)), (int32_t)(o.y1 + px(y1)), (int32_t)(o.x1 + px(x2) - 1),
                   (int32_t)(o.y1 + px(y2) - 1)};
    lv_draw_rect(l, &d, &a);
}

void drawString(lv_layer_t* layer, int s, const lv_area_t& o)
{
    const float x = stringX(s), end = stringEnd(s), thick = s < 5 ? 3.0f : s < 10 ? 2.5f : 2.0f;
    const uint32_t c = mix(mix(kBack, colour(s), 0.38f), colour(s), S.show[s] * 1.6f);
    const uint32_t core = mix(c, 0xFFFFFF, (S.show[s] - 0.45f) * 0.9f);
    if (S.still[s]) {
        rect(layer, x - thick / 2, kTop, x + thick / 2, end, c, LV_OPA_COVER, 0, o);
    } else {
        lv_draw_line_dsc_t d;
        lv_draw_line_dsc_init(&d);
        d.round_start = d.round_end = 1;
        float wide = 0;
        for (float v : S.swing[s]) wide = std::max(wide, std::fabs(v));
        // A wide swing leaves its other side as an afterimage.
        for (int pass = wide > 2.5f ? 0 : 1; pass < 2; ++pass) {
            d.color = C(pass ? core : c);
            d.opa = pass ? LV_OPA_COVER : LV_OPA_30;
            d.round_start = d.round_end = pass;           // see-through ends would show twice
            d.width = px(thick);
            const float side = pass ? 1.0f : -1.0f;
            for (int k = 0; k < kSegments; ++k) {
                d.p1.x = (float)o.x1 + (x + side * S.swing[s][k]) * S.k;
                d.p1.y = (float)o.y1 + (kTop + (end - kTop) * (float)k / kSegments) * S.k;
                d.p2.x = (float)o.x1 + (x + side * S.swing[s][k + 1]) * S.k;
                d.p2.y = (float)o.y1 + (kTop + (end - kTop) * (float)(k + 1) / kSegments) * S.k;
                lv_draw_line(layer, &d);
            }
        }
    }
    rect(layer, x - 3.5f, end - 3.5f, x + 3.5f, end + 3.5f, c, LV_OPA_COVER, px(4), o);

    if (S.bow[s] > 0.01f) {
        const float y = kTop + (end - kTop) * kBowAt, h = 2.0f + 6.0f * S.bow[s];
        const float l = x - 10.5f, r = x + 10.5f;
        rect(layer, l, y - h / 2, r, y + h / 2, kHair, LV_OPA_COVER, px(2), o);
        for (int k = 0; k < 3; ++k) {       // marks on the hair, so that it is seen to travel
            float m = std::fmod(S.hair[s] + 7.0f * (float)k, 21.0f);
            if (m < 0) m += 21.0f;
            if (m > 19.0f) continue;
            rect(layer, l + m, y - h / 2, l + m + 2, y + h / 2, 0xB08A50, LV_OPA_COVER, 0, o);
        }
    }
}

void onStageDraw(lv_event_t* e)
{
    lv_layer_t* layer = lv_event_get_layer(e);
    lv_area_t o;
    lv_obj_get_coords(U.stage, &o);
    const lv_area_t& clip = layer->_clip_area;

    // The bridge the strings end on, under all of them.
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = C(0x3A2C22);
    d.width = px(5);
    d.round_start = d.round_end = 1;
    for (int s = 0; s + 1 < kStrings; ++s) {
        if ((float)clip.x1 > (float)o.x1 + (stringX(s + 1) + 5) * S.k || (float)clip.x2 < (float)o.x1 + (stringX(s) - 5) * S.k)
            continue;
        d.p1.x = (float)o.x1 + stringX(s) * S.k;
        d.p1.y = (float)o.y1 + stringEnd(s) * S.k;
        d.p2.x = (float)o.x1 + stringX(s + 1) * S.k;
        d.p2.y = (float)o.y1 + stringEnd(s + 1) * S.k;
        lv_draw_line(layer, &d);
    }
    for (int s = 0; s < kStrings; ++s) {
        lv_area_t a;
        stringArea(s, &a);
        if (a.x1 > clip.x2 || a.x2 < clip.x1 || a.y1 > clip.y2) continue;
        drawString(layer, s, o);
    }
}

void text(lv_layer_t* l, const char* t, const lv_font_t* f, uint32_t c, float x1, float y1, float x2, const lv_area_t& o)
{
    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    d.text = t;
    d.font = f;
    d.color = C(c);
    d.align = LV_TEXT_ALIGN_RIGHT;
    lv_area_t a = {(int32_t)(o.x1 + px(x1)), (int32_t)(o.y1 + px(y1)), (int32_t)(o.x1 + px(x2)),
                   (int32_t)(o.y1 + px(y1) + lv_font_get_line_height(f))};
    lv_draw_label(l, &d, &a);
}

/* What the encoder turns: its name, its value, where that is in the range. */
void onPanelDraw(lv_event_t* e)
{
    lv_layer_t* l = lv_event_get_layer(e);
    lv_area_t o;
    lv_obj_get_coords(U.panel, &o);
    static char value[16];                  // lv_draw_label() reads it when the layer is drawn
    float at = 0;
    int stops = 0;
    const bool bowing = S.press >= 0;
    if (bowing) {
        std::snprintf(value, sizeof value, "%d", (int)std::lround(S.press * 100));
        at = S.press;
    } else {
        switch (S.param) {
        case Material:
            std::snprintf(value, sizeof value, "%s", wire::kMaterialDefs[(int)std::lround(S.material)].name);
            at = S.material / (wire::kMaterials - 1);
            stops = wire::kMaterials;
            break;
        case Bloom:
            std::snprintf(value, sizeof value, "%d", (int)std::lround(S.bloom * 100));
            at = S.bloom;
            break;
        case Tune:
            std::snprintf(value, sizeof value, "%s", wire::kTuningDefs[S.tuning].name);
            at = (float)S.tuning / (wire::kTunings - 1);
            stops = wire::kTunings;
            break;
        default:
            std::snprintf(value, sizeof value, "%s", kKeys[S.key - wire::kKeyMin]);
            at = (float)(S.key - wire::kKeyMin) / (wire::kKeyMax - wire::kKeyMin);
            stops = wire::kKeyMax - wire::kKeyMin + 1;
        }
    }
    constexpr float kW = 164;
    const uint32_t accent = bowing ? kHair : kKin[0];
    text(l, bowing ? "BOW" : kNames[S.param], &lv_font_montserrat_14, bowing ? kHair : kDim, 30, 0, kW, o);
    if (!bowing) {
        for (int k = 0; k < kParams; ++k)
            rect(l, 4 + 11.0f * (float)k, 6, 10 + 11.0f * (float)k, 12, k == S.param ? accent : 0x34343E, LV_OPA_COVER, px(3), o);
    }
    text(l, value, &lv_font_montserrat_26, kText, 0, 14, kW, o);
    rect(l, 4, 46, kW, 49, 0x26262E, LV_OPA_COVER, 0, o);
    for (int k = 0; k < stops; ++k) {
        const float x = 4 + (kW - 6) * (float)k / (float)(stops - 1);
        rect(l, x, 44, x + 2, 51, 0x4A4A55, LV_OPA_COVER, 0, o);
    }
    rect(l, 4, 46, 4 + (kW - 4) * at, 49, accent, LV_OPA_COVER, 0, o);
    const float x = 4 + (kW - 6) * at;
    rect(l, x - 3, 43, x + 5, 52, accent, LV_OPA_COVER, px(3), o);
    text(l, kHints[S.hint], &lv_font_montserrat_12, kHint, 0, 54, kW, o);
}

void panelChanged() { if (U.panel) lv_obj_invalidate(U.panel); }

void hintDone(int h)
{
    S.done |= 1u << h;
    if (S.hint != h) return;
    while (S.hint < NoHint && (S.done >> S.hint & 1)) ++S.hint;
    S.hintSince = lv_tick_get();
    panelChanged();
}

/* ── A finger on the strings ─────────────────────────────────────────── */

void onTouch(lv_event_t* ev)
{
    const lv_event_code_t code = lv_event_get_code(ev);
    lv_indev_t* in = lv_indev_active();
    if (!in || !S.e) return;
    lv_point_t p;
    lv_indev_get_point(in, &p);
    lv_area_t o;
    lv_obj_get_coords(U.stage, &o);
    const int x = (int)std::lround((float)(p.x - o.x1) / S.k);

    if (code == LV_EVENT_PRESSED) {
        S.lastX = x;
        S.strummed = false;
        S.touched = -1;
        const int s = std::clamp((int)std::lround(((float)x - 12.0f) / 19.7f), 0, kStrings - 1);
        const float y = (float)(p.y - o.y1) / S.k;
        if (y > stringEnd(s) + 10) return;
        if (S.e->amp(s) > 0.012f) S.e->damp(s);     // laid on a ringing string: it stops
        else S.touched = s;
    } else if (code == LV_EVENT_PRESSING && S.lastX >= 0 && x != S.lastX) {
        int crossed = 0;
        const int dir = x > S.lastX ? 1 : -1, travel = std::abs(x - S.lastX);
        for (int k = 0; k < kStrings; ++k) {
            const int s = dir > 0 ? k : kStrings - 1 - k;
            const float sx = stringX(s);
            if ((sx - (float)S.lastX) * dir <= 0 || (sx - (float)x) * dir > 0) continue;
            // The faster the finger, the harder; in the order it passed them.
            const float when = std::fabs(sx - (float)S.lastX) / (float)travel;
            S.e->pluck(s, std::min(0.34f + 0.007f * (float)travel, 0.95f), when * 30.0f);
            ++crossed;
        }
        if (crossed) {
            S.strummed = true;
            S.touched = -1;
            hintDone(Strum);
        }
        S.lastX = x;
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (S.touched >= 0 && !S.strummed) S.e->pluck(S.touched, 0.6f);
        S.lastX = S.touched = -1;
    }
}

lv_obj_t* plain(lv_obj_t* parent)
{
    lv_obj_t* o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

void rootGone(lv_event_t*) { wire_ui_forget(); }

} // namespace

lv_obj_t* wire_ui_create(lv_obj_t* parent, wire::WireEngine& engine)
{
    S.e = &engine;
    engine.setMaterial(S.material);
    engine.setBloom(S.bloom);
    engine.setTuning(S.tuning);
    engine.setKey(S.key);
    for (int s = 0; s < kStrings; ++s) {
        S.show[s] = S.bow[s] = S.hair[s] = 0;
        S.still[s] = true;
    }
    S.press = -1;
    S.lastX = S.touched = -1;
    S.hintSince = lv_tick_get();

    lv_obj_update_layout(parent);
    S.k = std::min((float)lv_obj_get_content_width(parent) / 320.0f, (float)lv_obj_get_content_height(parent) / 240.0f);
    if (S.k <= 0) S.k = 1;

    U.root = plain(parent);
    lv_obj_set_size(U.root, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(U.root, C(kBack), 0);
    lv_obj_set_style_bg_opa(U.root, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(U.root, rootGone, LV_EVENT_DELETE, nullptr);

    U.stage = plain(U.root);
    lv_obj_set_size(U.stage, px(320), px(240));
    lv_obj_center(U.stage);
    lv_obj_add_flag(U.stage, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(U.stage, (lv_obj_flag_t)(LV_OBJ_FLAG_CLICK_FOCUSABLE | LV_OBJ_FLAG_GESTURE_BUBBLE));
    /* A strum is a strum, not the screen-wide back swipe. */
    lv_obj_add_flag(U.stage, crosspad_gui::kDragsHorizontal);
    lv_obj_add_event_cb(U.stage, onStageDraw, LV_EVENT_DRAW_MAIN, nullptr);
    for (lv_event_code_t c : {LV_EVENT_PRESSED, LV_EVENT_PRESSING, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST})
        lv_obj_add_event_cb(U.stage, onTouch, c, nullptr);

    U.panel = plain(U.stage);
    lv_obj_set_pos(U.panel, px(150), px(166));
    lv_obj_set_size(U.panel, px(168), px(72));
    lv_obj_remove_flag(U.panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(U.panel, onPanelDraw, LV_EVENT_DRAW_MAIN, nullptr);
    return U.root;
}

void wire_ui_forget() { std::memset(&U, 0, sizeof U); }

void wire_ui_tick(uint16_t held)
{
    if (!U.stage || !S.e) return;
    for (int s = 0; s < kStrings; ++s) {
        const float amp = S.e->amp(s), bow = S.e->bowOn(s);
        const float bright = std::min(std::sqrt(amp * 1.7f), 1.0f);
        S.show[s] += (bright - S.show[s]) * (bright > S.show[s] ? 0.8f : 0.25f);

        // The velocity wave summed up is where the string is: two waves, one each way.
        float w[wire::kShape], at[wire::kShape + 1];
        S.e->shape(s, w);
        float mean = 0;
        for (float v : w) mean += v;
        mean /= wire::kShape;
        at[0] = 0;
        for (int k = 0; k < wire::kShape; ++k) at[k + 1] = at[k] + (w[k] - mean);
        float now[kSegments + 1], wide = 0;
        for (int k = 0; k <= kSegments; ++k) {
            const float half = 0.5f * wire::kShape * (float)k / kSegments;
            const int i = (int)half;
            const float t = half - (float)i;
            const float fwd = at[i] + (at[std::min(i + 1, wire::kShape)] - at[i]) * t;
            const int j = wire::kShape - i;
            const float bwd = at[j] + (at[j - 1] - at[j]) * t;
            const float d = (fwd - bwd) * 5.0f;
            now[k] = kReach * d / (2.2f + std::fabs(d));       // small swings large, large ones bounded
            wide = std::max(wide, std::fabs(now[k]));
        }
        now[0] = now[kSegments] = 0;

        const bool still = wide < 0.35f;
        const bool lit = std::fabs(bright - S.show[s]) > 0.02f;
        const bool bowed = bow > 0.01f || S.bow[s] > 0.01f;
        if (!still || !S.still[s] || lit || bowed) {
            std::copy(now, now + kSegments + 1, S.swing[s]);
            S.still[s] = still;
            S.bow[s] = bow;
            // Up bow, down bow, each about a second.
            S.hair[s] += (((lv_tick_get() + 170u * (uint32_t)s) / 1100u) & 1 ? 1.0f : -1.0f) * (0.7f + 2.6f * bow);
            lv_area_t a;
            stringArea(s, &a);
            lv_obj_invalidate_area(U.stage, &a);
        }
    }

    if (held && !S.held) hintDone(HitPad);
    if (S.hint == HoldPad && held) {
        for (int s = 0; s < kStrings; ++s)
            if ((held >> s & 1) && S.e->bowOn(s) > 0.15f) { hintDone(HoldPad); break; }
    }
    // A hint nobody follows leaves by itself, but not before anything was played.
    if (S.hint != HitPad && S.hint != NoHint && lv_tick_elaps(S.hintSince) > 14000) hintDone(S.hint);
    if (!held && S.press >= 0) {
        S.press = -1;
        panelChanged();
    }
    S.held = held;
}

void wire_ui_turn(int steps)
{
    if (!S.e) return;
    switch (S.param) {
    case Material:
        S.material = std::clamp(S.material + 0.1f * (float)steps, 0.0f, (float)(wire::kMaterials - 1));
        S.e->setMaterial(S.material);
        break;
    case Bloom:
        S.bloom = std::clamp(S.bloom + 0.04f * (float)steps, 0.0f, 1.0f);
        S.e->setBloom(S.bloom);
        break;
    case Tune:
        S.tuning = std::clamp(S.tuning + (steps > 0 ? 1 : -1), 0, wire::kTunings - 1);
        S.e->setTuning(S.tuning);
        if (U.stage) lv_obj_invalidate(U.stage);        // the colours are the tuning's
        break;
    default:
        S.key = std::clamp(S.key + (steps > 0 ? 1 : -1), wire::kKeyMin, wire::kKeyMax);
        S.e->setKey(S.key);
    }
    panelChanged();
}

void wire_ui_next()
{
    S.param = (S.param + 1) % kParams;
    panelChanged();
}

void wire_ui_pressed_harder(float pressure)
{
    S.press = pressure;
    hintDone(TurnHeld);
    panelChanged();
}

uint32_t wire_ui_pad_color(int pad)
{
    const int s = pad & 15;
    const float b = 0.10f + 0.90f * S.show[s] * S.show[s];
    // In steps: a light that breathes by one unit is a message to the LEDs for nothing.
    const float q = std::round(b * 40.0f) / 40.0f;
    return mix(0, mix(colour(s), kHair, S.bow[s] * 0.8f), q);
}
