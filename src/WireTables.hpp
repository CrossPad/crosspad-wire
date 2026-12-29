// SPDX-License-Identifier: GPL-3.0-or-later
//
// What Wire's sixteen strings are tuned to and made of. Plain data, no
// platform and no LVGL: the engine, the screen and the tests read it.
#pragma once

#include <cstdint>

namespace wire {

constexpr int kStrings = 16;

/// String 0 in the key of D: D2.
constexpr float kRootHz = 73.4162f;
constexpr int kKeyMin = -5;   ///< A1
constexpr int kKeyMax = 6;    ///< G#2

/// Sixteen strings as ratios of string 0, rising with the pad number. Pure
/// ratios, not the piano's: the partials of two strings then meet exactly,
/// and only strings whose partials meet wake each other.
/// @p kin: strings with the same number are the same note an octave (or a
/// twin) apart -- they get the same colour.
struct Tuning {
    const char* name;
    float ratio[kStrings];
    uint8_t kin[kStrings];
};

#define WIRE_FIVE(a, b, c, d, e) \
    { a, b, c, d, e, 2 * a, 2 * b, 2 * c, 2 * d, 2 * e, 4 * a, 4 * b, 4 * c, 4 * d, 4 * e, 8 * a }
#define WIRE_FIVE_KIN { 0, 1, 2, 3, 4, 0, 1, 2, 3, 4, 0, 1, 2, 3, 4, 0 }

constexpr int kTunings = 6;
constexpr Tuning kTuningDefs[kTunings] = {
    {"OPEN", WIRE_FIVE(1.0f, 9.0f / 8, 5.0f / 4, 3.0f / 2, 5.0f / 3), WIRE_FIVE_KIN},
    {"DUSK", WIRE_FIVE(1.0f, 6.0f / 5, 4.0f / 3, 3.0f / 2, 9.0f / 5), WIRE_FIVE_KIN},
    {"HAZE", WIRE_FIVE(1.0f, 9.0f / 8, 4.0f / 3, 3.0f / 2, 7.0f / 4), WIRE_FIVE_KIN},
    {"RAIN", WIRE_FIVE(1.0f, 9.0f / 8, 6.0f / 5, 3.0f / 2, 8.0f / 5), WIRE_FIVE_KIN},
    // The partials 2..16 and 18 of one string an octave under the first.
    {"OVERTONE",
     {1.0f, 1.5f, 2.0f, 2.5f, 3.0f, 3.5f, 4.0f, 4.5f, 5.0f, 5.5f, 6.0f, 6.5f, 7.0f, 7.5f, 8.0f, 9.0f},
     {0, 3, 0, 2, 3, 4, 0, 1, 2, 5, 3, 5, 4, 2, 0, 1}},
    // Eight pairs, the second of each 2.4 cents sharp.
    {"TWINS",
     {1.0f, 1.0014f, 1.5f, 1.5021f, 2.0f, 2.0028f, 3.0f, 3.0042f, 4.0f, 4.0056f, 5.0f, 5.007f, 6.0f, 6.0084f, 8.0f,
      8.0112f},
     {0, 0, 3, 3, 0, 0, 3, 3, 0, 0, 2, 2, 3, 3, 0, 0}},
};
#undef WIRE_FIVE
#undef WIRE_FIVE_KIN

/// What a string is made of. MATERIAL turns through these without steps.
struct Material {
    const char* name;
    float t60;       ///< s, the fundamental of a 110 Hz string
    float t60High;   ///< s, its partials at 3 kHz
    float stretch;   ///< dispersion: the part of the period the high partials arrive early by
    float width;     ///< ms, how long the hammer stays on the string
    float noise;     ///< the scrape in the attack
    float body;      ///< the wooden box
    float gain;      ///< the output's level, evened out by measurement
    float breath;    ///< the damping of the high partials opens and closes by itself
};

constexpr int kMaterials = 4;
constexpr Material kMaterialDefs[kMaterials] = {
    {"NYLON", 5.0f, 0.45f, 0.000f, 2.4f, 0.10f, 1.00f, 1.0f, 0.0f},
    {"STEEL", 10.0f, 2.2f, 0.004f, 0.8f, 0.16f, 0.45f, 1.0f, 0.0f},
    {"GLASS", 9.0f, 3.5f, 0.070f, 0.5f, 0.05f, 0.10f, 1.3f, 0.0f},
    {"LIGHT", 26.0f, 2.0f, 0.020f, 4.0f, 0.02f, 0.05f, 1.0f, 1.0f},
};

} // namespace wire
