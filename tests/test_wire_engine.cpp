// SPDX-License-Identifier: GPL-3.0-or-later
#include <catch2/catch_test_macros.hpp>

#include "PadTouch.hpp"
#include "WireEngine.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <memory>
#include <vector>

using namespace wire;

namespace {

constexpr uint32_t kBlock = 64;
constexpr double kPi = 3.14159265358979;

struct Run {
    std::unique_ptr<WireEngine> e = std::make_unique<WireEngine>();
    uint32_t rate;
    std::vector<float> mono;       // the last render, both sides summed
    float peak = 0, step = 0;
    double sum = 0, sq = 0;
    bool finite = true;
    float last[2] = {};

    explicit Run(float material = 1, float bloom = 0, int tuning = 0, int key = 0, uint32_t r = 44100) : rate(r)
    {
        e->setMaterial(material);
        e->setBloom(bloom);
        e->setTuning(tuning);
        e->setKey(key);
        e->onPrepare(kBlock, rate);
    }
    void render(double sec)
    {
        mono.clear();
        peak = step = 0;
        sum = sq = 0;
        float out[2 * kBlock];
        for (uint32_t b = 0; b < (uint32_t)(sec * rate / kBlock); ++b) {
            e->process(nullptr, out, kBlock);
            for (uint32_t i = 0; i < 2 * kBlock; ++i) {
                if (!std::isfinite(out[i])) finite = false;
                peak = std::max(peak, std::fabs(out[i]));
                step = std::max(step, std::fabs(out[i] - last[i & 1]));
                last[i & 1] = out[i];
                sum += out[i];
                sq += (double)out[i] * out[i];
                if (i & 1) mono.push_back(0.5f * (out[i] + out[i - 1]));
            }
        }
    }
    double rms() const { return std::sqrt(sq / (2.0 * mono.size())); }
    double db() const { return 20 * std::log10(std::max(rms(), 1e-9)); }
    double dc() const { return sum / (2.0 * mono.size()); }
};

double hzOf(int tuning, int key, int s) { return kRootHz * std::exp2(key / 12.0) * kTuningDefs[tuning].ratio[s]; }

/// How far the partial near @p hz is from it, in cents: the turn of its
/// phase between the first and the second half of @p x.
double centsOff(const std::vector<float>& x, double hz, uint32_t rate)
{
    const size_t half = x.size() / 2;
    std::complex<double> z[2];
    for (int h = 0; h < 2; ++h) {
        for (size_t i = 0; i < half; ++i) {
            const double w = 0.5 - 0.5 * std::cos(2 * kPi * i / half);
            z[h] += w * x[h * half + i] * std::polar(1.0, -2 * kPi * hz * (double)(h * half + i) / rate);
        }
    }
    const double turn = std::arg(z[1] * std::conj(z[0])) / (2 * kPi);
    return 1200 * std::log2(1 + turn / ((double)half / rate) / hz);
}

} // namespace

TEST_CASE("silent until it is played")
{
    Run r(1, 1);
    r.render(1);
    REQUIRE(r.finite);
    REQUIRE(r.peak < 1e-5f);
}

TEST_CASE("every string of every tuning, material and key is in tune when struck")
{
    double worst = 0;
    for (uint32_t rate : {44100u, 48000u}) {
        for (int t = 0; t < kTunings; ++t) {
            for (int s = 0; s < kStrings; ++s) {
                const int m = (s + t) % kMaterials, key = (s * 5 + t) % (kKeyMax - kKeyMin + 1) + kKeyMin;
                Run r((float)m, 0, t, key, rate);
                r.e->pluck(s, 0.7f);
                r.render(0.4);
                r.render(0.5);
                const double c = centsOff(r.mono, hzOf(t, key, s), rate);
                INFO("rate " << rate << " tuning " << t << " string " << s << " material " << m << " key " << key);
                CHECK(std::fabs(c) < 1.0);
                worst = std::max(worst, std::fabs(c));
            }
        }
    }
    std::printf("struck: worst %.2f cents\n", worst);
}

TEST_CASE("every string is in tune under the bow")
{
    double worst = 0;
    for (int m = 0; m < kMaterials; ++m) {
        for (float p : {0.2f, 0.6f, 1.0f}) {
            for (int s = 0; s < kStrings; s += 3) {
                Run r((float)m, 0, 0, 0);
                r.e->press(s, 1);
                r.e->bow(s, p);
                r.render(1.2);
                r.render(1.6);             // several turns of the vibrato
                const double c = centsOff(r.mono, hzOf(0, 0, s), r.rate);
                INFO("material " << m << " string " << s << " pressure " << p);
                CHECK(std::fabs(c) < 8);
                CHECK(r.db() > -45);
                worst = std::max(worst, std::fabs(c));
            }
        }
    }
    std::printf("bowed: worst %.2f cents\n", worst);
}

TEST_CASE("sixteen strings under full pressure for a minute: bounded, no DC, and silent after")
{
    for (int m = 0; m < kMaterials; ++m) {
        Run r((float)m, 1);
        for (int s = 0; s < kStrings; ++s) {
            r.e->press(s, 1);
            r.e->bow(s, 1);
        }
        r.render(20);
        const double early = r.db();
        r.render(20);
        r.render(20);
        INFO("material " << m);
        REQUIRE(r.finite);
        CHECK(r.peak < 1);
        CHECK(std::fabs(r.db() - early) < 1.5);
        CHECK(std::fabs(r.dc()) < 0.001);
        float swing = 0;
        for (int s = 0; s < kStrings; ++s) swing = std::max(swing, r.e->amp(s));
        CHECK(swing < 3);
        std::printf("material %d: 60 s full bow rms %.1f dBFS peak %.2f, widest string %.2f, dc %.5f\n", m, r.db(),
                    r.peak, swing, r.dc());
        for (int s = 0; s < kStrings; ++s) r.e->release(s);
        r.render(0.3);
        r.e->dampAll();
        r.render(12);
        r.render(0.5);
        CHECK(r.db() < -80);
    }
}

TEST_CASE("the coupled strings only ever lose energy")
{
    Run r(3, 1);
    for (int s = 0; s < kStrings; ++s) r.e->pluck(s, 1);
    double before = 1e9;
    for (int k = 0; k < 8; ++k) {
        r.render(3);
        const double now = r.db();
        CHECK(now < before);
        before = now;
    }
}

TEST_CASE("a struck string wakes its octave, more so with bloom")
{
    float woke[2];
    for (int b = 0; b < 2; ++b) {
        Run r(1, b ? 0.6f : 0.0f);
        r.e->pluck(0, 1);
        r.render(1.0);
        woke[b] = r.e->amp(5);
        if (b) CHECK(r.e->amp(5) > 2 * r.e->amp(6));   // the octave, not its neighbour
    }
    std::printf("octave string after 1 s: %.4f without bloom, %.4f with\n", woke[0], woke[1]);
    CHECK(woke[1] > 0.02f);
    CHECK(woke[1] > 4 * woke[0]);
}

TEST_CASE("a finger stops a string, a soft tap is a finger, a loud one is not")
{
    Run r(3, 0);
    r.e->pluck(5, 1);
    r.render(0.5);
    const float rings = r.e->amp(5);
    r.e->press(5, 0.15f);
    r.render(0.05);
    r.e->release(5);
    r.render(0.5);
    CHECK(r.e->amp(5) < 0.05f * rings);
    r.e->press(5, 0.9f);
    r.render(0.2);
    CHECK(r.e->amp(5) > 0.3f * rings);
}

TEST_CASE("the bow comes, stays and goes without a click")
{
    // A click is a step between two samples larger than the ones the note itself makes.
    for (int m = 0; m < kMaterials; ++m) {
        for (int s : {0, 7, 15}) {
            Run r((float)m, 0.5f);
            r.e->press(s, 0.3f);
            r.e->bow(s, 0);
            r.render(1);
            r.e->bow(s, 0.8f);
            r.render(0.25);
            const float start = r.step;
            r.render(1);
            const float steady = r.step;
            const double loud = r.db();
            r.e->release(s);
            r.render(0.1);
            const float end = r.step;
            r.render(0.5);
            const double after = r.db();       // it rings on, it is not cut
            r.render(4);
            r.render(1);
            INFO("material " << m << " string " << s);
            CHECK(start < 1.3f * steady);
            CHECK(end < 1.3f * steady);
            CHECK(r.db() < loud - 1);
            CHECK(after > loud - 25);
        }
    }
}

TEST_CASE("a held pad bows by itself, until pressure says otherwise")
{
    Run r(1, 0.5f);
    r.e->press(3, 1);
    r.render(3);
    CHECK(r.e->bowOn(3) > 0.3f);
    r.render(1);
    CHECK(r.db() > -36);
    r.e->bow(3, 0);
    r.render(0.5);
    CHECK(r.e->bowOn(3) < 0.01f);
}

TEST_CASE("the bow holds a string's own note, not its octave, while the others ring along")
{
    const auto partial = [](const std::vector<float>& x, double hz, uint32_t rate) {
        std::complex<double> z = 0;
        for (size_t i = 0; i < x.size(); ++i)
            z += (0.5 - 0.5 * std::cos(2 * kPi * i / x.size())) * x[i] * std::polar(1.0, -2 * kPi * hz * (double)i / rate);
        return 20 * std::log10(std::abs(z) + 1e-9);
    };
    for (int m = 0; m < kMaterials; ++m) {
        for (int s = 0; s < kStrings; ++s) {
            Run r((float)m, 0.5f);
            r.e->press(s, 1);             // no pressure said: the engine's own bow
            r.render(2.6);
            r.render(1);
            const double hz = hzOf(0, 0, s);
            INFO("material " << m << " string " << s);
            CHECK(partial(r.mono, hz, r.rate) > partial(r.mono, 2 * hz, r.rate) - 10);
        }
    }
}

TEST_CASE("random play for a minute with every knob turning")
{
    Run r(0, 0.5f);
    uint32_t rng = 7;
    auto rnd = [&] { return (float)((rng = rng * 1664525u + 1013904223u) >> 16) / 65536.0f; };
    float peak = 0;
    double sum = 0;
    for (int k = 0; k < 600; ++k) {
        const int s = (int)(rnd() * 16) & 15;
        const float x = rnd();
        if (x < 0.4f) r.e->press(s, rnd());
        else if (x < 0.6f) r.e->release(s);
        else if (x < 0.8f) r.e->bow(s, rnd());
        else if (x < 0.85f) r.e->bend(s, 4 * rnd() - 2);
        else if (x < 0.88f) r.e->setMaterial(3 * rnd());
        else if (x < 0.91f) r.e->setBloom(rnd());
        else if (x < 0.94f) r.e->setTuning((int)(rnd() * kTunings));
        else if (x < 0.97f) r.e->setKey(kKeyMin + (int)(rnd() * (kKeyMax - kKeyMin + 1)));
        else r.e->damp(s);
        r.render(0.1);
        REQUIRE(r.finite);
        peak = std::max(peak, r.peak);
        sum += r.dc();
    }
    std::printf("random minute: peak %.2f dc %.6f\n", peak, sum / 600);
    CHECK(peak < 1);
    CHECK(std::fabs(sum / 600) < 0.001);
}

TEST_CASE("what it costs here, and its memory")
{
    Run r(1, 0.5f);
    for (int s = 0; s < kStrings; ++s) {
        r.e->press(s, 1);
        r.e->bow(s, 1);
    }
    const auto t0 = std::chrono::steady_clock::now();
    r.render(5);
    const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("5 s of sixteen bowed strings in %.0f ms; %zu bytes\n", sec * 1000, r.e->memoryBytes());
    CHECK(r.e->memoryBytes() < 300 * 1024);
}

TEST_CASE("a finger: as strong on an edge as in the middle, a side only when it has one")
{
    // A pad's own numbers, one press getting harder on the right edge.
    const PadTouch edge = PadTouch::from(54, 63), mid = PadTouch::from(94, 53), firm = PadTouch::from(114, 14);
    CHECK(edge.lean > 0.8f);
    CHECK(mid.lean < edge.lean);
    CHECK(firm.lean == 0);
    CHECK(edge.force > 0.7f);
    CHECK(mid.force >= edge.force);
    CHECK(firm.force == 1);
    CHECK(PadTouch::from(54, -64).lean < -0.8f);
    CHECK(PadTouch::from(20, 0).lean == 0);
    CHECK(PadTouch::from(0, 0).force == 0);
    CHECK(PadTouch::from(127, 63).lean <= 1);
}

TEST_CASE("the pad's left is softer, its right brighter, and the string stays in tune")
{
    for (int s : {0, 5, 12}) {
        double bright[3];
        for (int k = 0; k < 3; ++k) {
            Run r;
            r.e->press(s, 0.5f);
            r.e->bow(s, 0.6f);
            r.e->tone(s, (float)(k - 1));
            r.render(1.5);
            r.render(1.5);
            CHECK(r.peak < 0.75f);
            CHECK(std::fabs(centsOff(r.mono, hzOf(0, 0, s), r.rate)) < 8);
            double d = 0, e = 1e-12;                    // the high half of it, roughly
            for (size_t i = 1; i < r.mono.size(); ++i) {
                d += std::pow(r.mono[i] - r.mono[i - 1], 2);
                e += std::pow(r.mono[i], 2);
            }
            bright[k] = 10 * std::log10(d / e);
            std::printf("string %d tone %d: %.1f dBFS, brightness %.1f dB\n", s, k - 1, r.db(), bright[k]);
        }
        CHECK(bright[0] < bright[1] - 10);
        CHECK(bright[2] > bright[1] + 3);
    }
}
