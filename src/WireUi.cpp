// SPDX-License-Identifier: GPL-3.0-or-later
#include "WireUi.hpp"

#include "crosspad-gui/components/touch_gesture.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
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
constexpr int kReach = 8;                   // px a string swings to a side: within its own band
constexpr float kTop = 7;
constexpr int kATick = 10;                  // strings drawn anew in a tick: 16 at once are half a screen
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

constexpr int kMaxW = 640;                  // px, the widest stage there is a row for

/// A string as the painter wants it: whole numbers, 256ths of a pixel.
struct Trace {
    int x, half, step, knob, knobR;
    int swing[kSegments + 1];
    int16_t from, to, top, end;
    int16_t hairX[2], hairY[2], mark[3];
    bool swings, ghost, bowed;
    uint32_t colour, core;                  // what soft and line were mixed from
    uint16_t soft[17], line[17];
};

struct {
    wire::WireEngine* e;
    float k = 1;                            // display pixels a design pixel
    int w = 0, h = 0;                       // the stage in pixels
    // What the encoder set; kept while the app is closed.
    float material = 1.0f, bloom = 0.5f;
    int tuning = 0, key = 0, param = Material;

    float swing[kStrings][kSegments + 1];   // px to the side, as last drawn
    float show[kStrings];                   // brightness 0..1, eased
    float bow[kStrings];
    float hair[kStrings];                   // where the bow has got to
    float lean[kStrings];                   // the finger's: the bow up the string or down at the bridge
    bool still[kStrings];
    float wide[kStrings];                   // the widest of swing
    int waits[kStrings];                    // ticks since it was drawn
    float shown[kStrings];                  // show when it was
    Trace trace[kStrings];                  // what the painter reads
    int bridge[kMaxW][2];               // its upper and lower edge in each column, 256ths
    int bridgeTop = 0;
    uint16_t wood[17];
    /* Not statics of the painter: the compiler takes a lock at each look at one. */
    uint16_t back, hairs, marks;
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

/* ── Drawing ─────────────────────────────────────────────────────────── */

/* The strings are painted by hand, straight into the buffer LVGL is about to
 * send: a swinging string as LVGL's own lines is thirty slanted ones, and as a
 * picture in PSRAM every pixel crossed the slow memory three times. Each
 * string has a band of its own, half way to its neighbours. */

int bandFrom(int s) { return s ? px(stringX(s) - 9.85f) : 0; }
int bandTo(int s) { return s < kStrings - 1 ? px(stringX(s) + 9.85f) : S.w; }
int fix(float v) { return (int)std::lround(v * 256.0f); }
uint16_t pixel(uint32_t c) { return lv_color_to_u16(C(c)); }

/// The background to a colour in sixteen steps, as pixels.
void shade(uint16_t v[17], uint32_t c)
{
    for (int i = 0; i <= 16; ++i) v[i] = pixel(mix(kBack, c, (float)i / 16.0f));
}

/// String @p s as it is now, worked out for the painter.
void trace(int s)
{
    Trace& t = S.trace[s];
    const float end = stringEnd(s) * S.k, top = kTop * S.k;
    t.from = (int16_t)bandFrom(s), t.to = (int16_t)bandTo(s);
    t.x = fix(stringX(s) * S.k);
    t.half = fix(0.5f * S.k * (s < 5 ? 3.0f : s < 10 ? 2.5f : 2.0f));
    t.top = (int16_t)top, t.end = (int16_t)std::min((int)end, S.h);
    t.step = (int)(65536.0f * kSegments / (end - top));
    const uint32_t c = mix(mix(kBack, colour(s), 0.38f), colour(s), S.show[s] * 1.6f);
    const uint32_t core = S.still[s] ? c : mix(c, 0xFFFFFF, (S.show[s] - 0.45f) * 0.9f);
    if (c != t.colour) shade(t.soft, t.colour = c);
    if (core != t.core) shade(t.line, t.core = core);
    t.swings = false, t.ghost = false;
    for (int k = 0; k <= kSegments; ++k) {
        const float v = S.still[s] ? 0.0f : S.swing[s][k];
        t.swing[k] = fix(v * S.k);
        t.swings |= t.swing[k] != 0;
        t.ghost |= std::fabs(v) > 2.5f;     // a wide swing leaves its other side as an afterimage
    }
    t.knob = fix(end), t.knobR = fix(3.5f * S.k);
    t.bowed = S.bow[s] > 0.01f;
    if (t.bowed) {
        const float y = kTop + (stringEnd(s) - kTop) * (kBowAt + (S.lean[s] < 0 ? 0.30f : 0.08f) * S.lean[s]), h = 2.0f + 6.0f * S.bow[s], l = stringX(s) - 9.5f;
        t.hairY[0] = (int16_t)px(y - h / 2), t.hairY[1] = (int16_t)px(y + h / 2);
        t.hairX[0] = (int16_t)px(l), t.hairX[1] = (int16_t)px(l + 19);
        for (int k = 0; k < 3; ++k) {       // marks on the hair, so that it is seen to travel
            float m = std::fmod(S.hair[s] + 7.0f * (float)k, 21.0f);
            if (m < 0) m += 21.0f;
            t.mark[k] = (int16_t)(m < 17.0f ? px(l + m) : -100);
        }
    }
}

/// The pixels x1..x2 (in 256ths) of a row, the two at its ends by how much of them is covered.
inline void run(uint16_t* row, int from, int to, int x1, int x2, const uint16_t v[17], int opa = 16)
{
    const int a = std::max(x1 >> 8, from), b = std::min((x2 - 1) >> 8, to - 1);
    for (int x = a; x <= b; ++x)
        row[x] = v[((std::min(x2, (x + 1) << 8) - std::max(x1, x << 8)) * opa + 128) >> 8];
}

/// Row @p y of the stage from column @p a up to @p b; row[x] is column x, and strings s1..s2 are in it.
void paintRow(uint16_t* row, int y, int a, int b, int s1, int s2)
{
    std::fill(row + a, row + b, S.back);
    const int mid = (y << 8) + 128;
    // The bridge the strings end on, under them.
    if (mid + 512 > S.bridgeTop) {
        const int y1 = y << 8, y2 = y1 + 256;
        for (int x = a; x < b; ++x) {
            const int cover = std::min(S.bridge[x][1], y2) - std::max(S.bridge[x][0], y1);
            if (cover > 0) row[x] = S.wood[(cover * 16 + 128) >> 8];
        }
    }
    for (int s = s1; s <= s2; ++s) {
        const Trace& t = S.trace[s];
        const int from = std::max((int)t.from, a), to = std::min((int)t.to, b);
        if (y >= t.top && y < t.end) {
            int d = 0;
            if (t.swings) {
                const int at = std::clamp(((mid - (t.top << 8)) * (t.step >> 4)) >> 4, 0, (kSegments << 16) - 1);
                const int k = at >> 16;
                d = t.swing[k] + (((t.swing[k + 1] - t.swing[k]) * ((at & 0xFFFF) >> 4)) >> 12);
                if (t.ghost) run(row, from, to, t.x - d - t.half, t.x - d + t.half, t.soft, 5);
            }
            run(row, from, to, t.x + d - t.half, t.x + d + t.half, t.line);
        }
        const int up = mid - t.knob;
        if (std::abs(up) < t.knobR) {
            const int w = (int)std::sqrt((float)(t.knobR * t.knobR - up * up));
            run(row, from, to, t.x - w, t.x + w, t.soft);
        }
        if (t.bowed && y >= t.hairY[0] && y < t.hairY[1]) {
            const int l = std::max((int)t.hairX[0], from), r = std::min((int)t.hairX[1], to);
            for (int x = l; x < r; ++x) row[x] = S.hairs;
            for (int m : t.mark)
                for (int x = std::max(m, l); x < std::min(m + px(2), r); ++x) row[x] = S.marks;
        }
    }
}

void bridgeShape()
{
    shade(S.wood, 0x3A2C22);
    S.back = pixel(kBack), S.hairs = pixel(kHair), S.marks = pixel(0xB08A50);
    S.bridgeTop = S.h << 8;
    for (int x = 0; x < S.w; ++x) {
        const float at = ((float)x + 0.5f) / S.k;
        S.bridge[x][0] = S.bridge[x][1] = 0;
        if (at < stringX(0) - 2.5f || at > stringX(kStrings - 1) + 2.5f) continue;
        const int a = std::clamp((int)((at - 12.0f) / 19.7f), 0, kStrings - 2);
        const float rise = (stringEnd(a + 1) - stringEnd(a)) / 19.7f;
        const float mid = (stringEnd(a) + rise * std::clamp(at - stringX(a), 0.0f, 19.7f)) * S.k;
        const float half = 2.5f * S.k * std::sqrt(1 + rise * rise);
        S.bridge[x][0] = fix(mid - half), S.bridge[x][1] = fix(mid + half);
        S.bridgeTop = std::min(S.bridgeTop, S.bridge[x][0]);
    }
}

/// String @p s anew, @p reach design pixels to its sides.
void repaint(int s, float reach)
{
    trace(s);
    lv_area_t o;
    lv_obj_get_coords(U.stage, &o);
    lv_area_t a = {(int32_t)(o.x1 + std::max(bandFrom(s), px(stringX(s) - reach))), o.y1 + px(kTop) - 1,
                   (int32_t)(o.x1 + std::min(bandTo(s) - 1, px(stringX(s) + reach))), o.y1 + px(stringEnd(s) + 5)};
    lv_obj_invalidate_area(U.stage, &a);
}

/* Comes before LVGL's own drawing of the stage and instead of it: the stage
 * has a solid background only to be known as covering what is under it. */
void onStageDraw(lv_event_t* e)
{
    lv_layer_t* l = lv_event_get_layer(e);
    lv_event_stop_processing(e);
    lv_area_t o, c;
    lv_obj_get_coords(U.stage, &o);
    c = {std::max(o.x1, l->_clip_area.x1), std::max(o.y1, l->_clip_area.y1), std::min(o.x2, l->_clip_area.x2),
         std::min(o.y2, l->_clip_area.y2)};
    if (c.x1 > c.x2 || c.y1 > c.y2) return;
    // What is under the stage and waits to be drawn, first.
    while (l->draw_task_head) {
        lv_draw_dispatch_wait_for_request();
        if (!lv_draw_dispatch_layer(lv_obj_get_display(U.stage), l)) {
            lv_draw_wait_for_finish();
            lv_draw_dispatch_request();
        }
    }
    const int a = c.x1 - o.x1, b = c.x2 - o.x1 + 1, size = lv_color_format_get_size(l->color_format);
    static uint16_t row[kMaxW];
    int s1 = 0, s2 = kStrings - 1;
    while (s1 < s2 && S.trace[s1].to <= a) ++s1;
    while (s2 > s1 && S.trace[s2].from >= b) --s2;
    for (int y = c.y1; y <= c.y2; ++y) {
        paintRow(row, y - o.y1, a, b, s1, s2);
        auto* to = static_cast<uint8_t*>(lv_draw_layer_go_to_xy(l, c.x1 - l->buf_area.x1, y - l->buf_area.y1));
        if (size == 2) {
            std::memcpy(to, row + a, (size_t)(b - a) * 2);
            continue;
        }
        for (int x = a; x < b; ++x, to += size) {       // 24 or 32 bits: the simulator, a screenshot
            const uint16_t p = row[x];
            to[0] = (uint8_t)((p & 31) * 255 / 31), to[1] = (uint8_t)((p >> 5 & 63) * 255 / 63);
            to[2] = (uint8_t)((p >> 11) * 255 / 31);
            if (size == 4) to[3] = 255;
        }
    }
}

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
    text(l, value, &lv_font_montserrat_24, kText, 0, 14, kW, o);
    rect(l, 4, 46, kW, 49, 0x26262E, LV_OPA_COVER, 0, o);
    for (int k = 0; k < stops; ++k) {
        const float x = 4 + (kW - 6) * (float)k / (float)(stops - 1);
        rect(l, x, 44, x + 2, 51, 0x4A4A55, LV_OPA_COVER, 0, o);
    }
    rect(l, 4, 46, 4 + (kW - 4) * at, 49, accent, LV_OPA_COVER, 0, o);
    const float x = 4 + (kW - 6) * at;
    rect(l, x - 3, 43, x + 5, 52, accent, LV_OPA_COVER, px(3), o);
    text(l, kHints[S.hint], &lv_font_montserrat_10, kHint, 0, 54, kW, o);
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

WireSettings wire_ui_settings()
{
    return {(int)std::lround(S.material * 10.0f), (int)std::lround(S.bloom * 100.0f), S.tuning, S.key};
}

void wire_ui_restore(const WireSettings& w)
{
    S.material = std::clamp((float)w.material / 10.0f, 0.0f, (float)(wire::kMaterials - 1));
    S.bloom = std::clamp((float)w.bloom / 100.0f, 0.0f, 1.0f);
    S.tuning = std::clamp(w.tuning, 0, wire::kTunings - 1);
    S.key = std::clamp(w.key, wire::kKeyMin, wire::kKeyMax);
}

lv_obj_t* wire_ui_create(lv_obj_t* parent, wire::WireEngine& engine)
{
    S.e = &engine;
    engine.setMaterial(S.material);
    engine.setBloom(S.bloom);
    engine.setTuning(S.tuning);
    engine.setKey(S.key);
    for (int s = 0; s < kStrings; ++s) {
        S.show[s] = S.bow[s] = S.hair[s] = S.wide[s] = 0;
        S.waits[s] = 0, S.shown[s] = 0;
        S.still[s] = true;
    }
    S.press = -1;
    S.lastX = S.touched = -1;
    S.hintSince = lv_tick_get();

    lv_obj_update_layout(parent);
    S.k = std::min((float)lv_obj_get_content_width(parent) / 320.0f, (float)lv_obj_get_content_height(parent) / 240.0f);
    S.k = std::clamp(S.k, 0.1f, (float)kMaxW / 320.0f);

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
    lv_obj_set_style_bg_color(U.stage, C(kBack), 0);
    lv_obj_set_style_bg_opa(U.stage, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(U.stage, onStageDraw, static_cast<lv_event_code_t>(LV_EVENT_DRAW_MAIN | LV_EVENT_PREPROCESS),
                        nullptr);
    for (lv_event_code_t c : {LV_EVENT_PRESSED, LV_EVENT_PRESSING, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST})
        lv_obj_add_event_cb(U.stage, onTouch, c, nullptr);

    S.w = px(320), S.h = px(240);
    bridgeShape();
    for (int s = 0; s < kStrings; ++s) {
        S.trace[s].colour = S.trace[s].core = 0xFFFFFFFFu;
        trace(s);
    }

    U.panel = plain(U.stage);
    lv_obj_set_pos(U.panel, px(150), px(166));
    lv_obj_set_size(U.panel, px(168), px(72));
    lv_obj_remove_flag(U.panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(U.panel, onPanelDraw, LV_EVENT_DRAW_MAIN, nullptr);
    return U.root;
}

void wire_ui_forget()
{
    std::memset(&U, 0, sizeof U);
}

void wire_ui_tick(uint16_t held)
{
    if (!U.stage || !S.e) return;
    // Which strings are due: the longer it waits and the more there is to see, the sooner.
    float due[kStrings];
    for (int s = 0; s < kStrings; ++s) {
        const float amp = S.e->amp(s), bow = S.e->bowOn(s);
        const float bright = std::min(std::sqrt(amp * 1.7f), 1.0f);
        S.show[s] += (bright - S.show[s]) * (bright > S.show[s] ? 0.8f : 0.25f);
        const float turn = std::fabs(S.show[s] - S.shown[s]);
        ++S.waits[s];
        const bool bowed = bow > 0.01f || S.bow[s] > 0.01f;
        const bool rests = S.still[s] && amp < 0.0005f && turn < 0.02f && !bowed;
        due[s] = rests ? 0 : (float)S.waits[s] * (0.5f + S.wide[s] + (bowed ? 5.0f : 0.0f) + 20.0f * turn);
    }
    for (int n = 0; n < kATick;) {
        const int s = (int)(std::max_element(due, due + kStrings) - due);
        if (due[s] <= 0) break;
        due[s] = 0;

        // The velocity wave summed up is where the string is: two waves, one each way.
        float w[wire::kShape], at[wire::kShape + 1];
        S.e->shape(s, w);
        float mean = 0;
        for (float v : w) mean += v;
        mean /= wire::kShape;
        at[0] = 0;
        for (int k = 0; k < wire::kShape; ++k) at[k + 1] = at[k] + (w[k] - mean);
        float wide = 0;
        for (int k = 0; k <= kSegments; ++k) {
            const float half = 0.5f * wire::kShape * (float)k / kSegments;
            const int i = (int)half;
            const float t = half - (float)i;
            const float fwd = at[i] + (at[std::min(i + 1, wire::kShape)] - at[i]) * t;
            const int j = wire::kShape - i;
            const float bwd = at[j] + (at[j - 1] - at[j]) * t;
            const float d = (fwd - bwd) * 5.0f;
            S.swing[s][k] = kReach * d / (2.2f + std::fabs(d));    // small swings large, large ones bounded
            wide = std::max(wide, std::fabs(S.swing[s][k]));
        }
        S.swing[s][0] = S.swing[s][kSegments] = 0;

        const float bow = S.e->bowOn(s);
        const bool bowed = bow > 0.01f || S.bow[s] > 0.01f;
        const bool was = S.still[s];
        S.still[s] = wide < 0.35f;
        if (was && S.still[s] && !bowed && std::fabs(S.show[s] - S.shown[s]) < 0.02f) continue;
        ++n;
        S.bow[s] = bow;
        S.lean[s] += (S.e->toneOf(s) - S.lean[s]) * 0.4f;
        // Up bow, down bow, each about a second.
        S.hair[s] += (((lv_tick_get() + 170u * (uint32_t)s) / 1100u) & 1 ? 1.0f : -1.0f) * (0.7f + 2.6f * bow) *
                     (float)S.waits[s];
        repaint(s, std::max(std::max(wide, S.wide[s]) + 3, bowed ? 10.0f : 4.5f));
        S.wide[s] = wide;
        S.shown[s] = S.show[s];
        S.waits[s] = 0;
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
        for (int s = 0; s < kStrings; ++s) repaint(s, 10);       // the colours are the tuning's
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
