// SPDX-License-Identifier: GPL-3.0-or-later
//
// Wire's sound: sixteen strings, each a digital waveguide (one delay line
// for both travelling waves), on one bridge.
//
// - A string: fractional delay (Lagrange, third order), a one-pole loss
//   filter with a gain, two allpasses that stretch the partials. The delays
//   of the filters are taken off the line, so the fundamental is in tune.
// - The hammer and the bow act at one point of the string: a force goes into
//   the line twice, as the two waves pass that point. The bow is a friction
//   curve over the difference of the bow's and the string's speed.
// - The bridge: all strings end on it, and it moves two ways, up and down
//   (the sum of what they bring) and rocking (the sum by their place). It
//   turns the vector of the sixteen waves by a small angle in the plane of
//   those two: an exact rotation, so energy goes from string to string and
//   none is ever made -- sixteen coupled strings are as stable as one, at
//   any BLOOM. The shortest line is longer than a sub-block, so this is
//   computed sample-exact a sub-block at a time, string by string.
// - A small wooden body, a reverb, a limiter.
//
// Every setter may be called from any thread: atomics, no lock.
#pragma once

#include "crosspad/audio/IAudioNode.hpp"

#include "FastRam.hpp"
#include "WireTables.hpp"

#include <atomic>
#include <cstdint>
#include <memory>

namespace wire {

/// Points of one period of a string's wave handed to the screen.
constexpr int kShape = 32;

class WireEngine final : public crosspad::IAudioNode {
public:
    WireEngine();
    ~WireEngine() override;

    // ── Playing (any thread) ───────────────────────────────────────────────
    /// A finger on pad @p s: strikes the string at @p vel 0..1 and stays on
    /// it until release(). A tap much softer than the string rings damps it.
    void press(int s, float vel);
    void release(int s);
    /// Strikes the string and leaves it, @p delayMs from now (a strum).
    void pluck(int s, float vel, float delayMs = 0.0f);
    /// The bow on a held string, 0..1. Until the first call of a hold, a pad
    /// held for half a second bows by itself, softly.
    void bow(int s, float pressure);
    /// The string pulled aside, in semitones (the press rolling over the pad).
    /// -1..1: the bow over the fingerboard, soft .. at the bridge, bright.
    void tone(int s, float t) { tone_[s & 15].store(t, std::memory_order_relaxed); }
    float toneOf(int s) const { return tone_[s & 15].load(std::memory_order_relaxed); }
    void bend(int s, float semitones) { bend_[s & 15].store(semitones, std::memory_order_relaxed); }
    /// A finger laid on the string: it stops within a tenth of a second.
    void damp(int s) { damp_.fetch_or(1u << (s & 15), std::memory_order_relaxed); }
    void dampAll() { damp_.fetch_or(0xFFFFu, std::memory_order_relaxed); }

    // ── The instrument (any thread) ────────────────────────────────────────
    /// 0..kMaterials-1, anything between two is between two.
    void setMaterial(float m) { material_.store(m, std::memory_order_relaxed); }
    /// 0..1: how much the strings hear each other, and the room.
    void setBloom(float b) { bloom_.store(b, std::memory_order_relaxed); }
    /// A new tuning or key: ringing strings slide to it.
    void setTuning(int t) { tuning_.store(t, std::memory_order_relaxed); }
    void setKey(int semitones) { key_.store(semitones, std::memory_order_relaxed); }

    // ── For the screen and the pads' light (any thread) ────────────────────
    /// How far the string swings, 0..~1.
    float amp(int s) const { return amp_[s & 15].load(std::memory_order_relaxed); }
    /// The bow on it now, 0..1 (the one the engine puts there itself too).
    float bowOn(int s) const { return bowOn_[s & 15].load(std::memory_order_relaxed); }
    /// One period of the string's velocity wave, in slow motion.
    void shape(int s, float out[kShape]) const;
    /// The output's peak over the last block.
    float level() const { return level_.load(std::memory_order_relaxed); }

    /// Gives the memory back. Only once no render can still be inside (some
    /// blocks after detach()); onPrepare() takes it again.
    void unload();

    // ── IAudioNode ─────────────────────────────────────────────────────────
    void process(const float* in, float* out, uint32_t frames) override;
    void onPrepare(uint32_t maxFrames, uint32_t sampleRate) override;
    const char* name() const override { return "Wire"; }

    /// Bytes the engine allocates at a rate (tests, the board's budget).
    size_t memoryBytes() const;

private:
    struct Dsp;

    // A strike waiting for the render: velocity 1..1023, its delay in ms, and
    // whether it came from a pad (then a soft one may damp).
    std::atomic<uint32_t> strike_[kStrings];
    std::atomic<uint32_t> held_{0}, bowSeen_{0}, damp_{0};
    std::atomic<float> bow_[kStrings], bend_[kStrings], tone_[kStrings] = {};
    std::atomic<float> material_{1.0f}, bloom_{0.5f};
    std::atomic<int> tuning_{0}, key_{0};

    std::atomic<float> amp_[kStrings], bowOn_[kStrings];
    std::atomic<int16_t> shape_[kStrings][kShape];
    std::atomic<float> level_{0.0f};

    FastPtr<Dsp> d_;
};

} // namespace wire
