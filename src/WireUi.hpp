// SPDX-License-Identifier: GPL-3.0-or-later
//
// Wire's screen, 320 x 240 whole: sixteen strings hung like a harp's, each
// drawn from the wave that is really on it, slowed down; a bow lies across a
// string that is bowed. In the corner under the short strings, the one thing
// the encoder turns. A drag across the strings strums them, a finger on a
// ringing one stops it.
//
// LVGL thread only; the engine is read and played through its atomics.
#pragma once

#include "lvgl.h"

#include "WireEngine.hpp"

#include <cstdint>

lv_obj_t* wire_ui_create(lv_obj_t* parent, wire::WireEngine& engine);
/// The screen is gone: drop every object pointer.
void wire_ui_forget();
/// Every app tick (30 ms). @p held: a bit per pad under a finger.
void wire_ui_tick(uint16_t held);

/// The encoder with no pad held: the parameter shown.
void wire_ui_turn(int steps);
/// Its switch: the next parameter.
void wire_ui_next();
/// The encoder turned with pads held: the bow is at @p pressure now.
void wire_ui_pressed_harder(float pressure);

/// The pad's light, 0xRRGGBB: its note's colour, as bright as its string swings.
uint32_t wire_ui_pad_color(int pad);
