// SPDX-License-Identifier: GPL-3.0-or-later
#include "WireEngine.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace wire {

namespace {

constexpr uint32_t kSub = 16;           // samples a sub-block; every line is longer (see the header)
constexpr uint32_t kBlock = 32;         // samples a control step: 64 frames out, the board's block
constexpr float kPi = 3.14159265f;
constexpr float kBeta = 0.127f;         // where the hammer and the bow meet the string
constexpr float kUp = 0.25f;            // the bridge going up and down: 1 / sqrt(16) for every string
constexpr float kWarm = 1.8f;           // the bridge's force is thin at the bottom: +9 dB under 260 Hz
constexpr float kTiny = 1e-15f;         // keeps the recursions out of the denormals
constexpr float kOut = 0.7f;           // after the limiter: leaves the headphones room
constexpr float kShapeScale = 6000.0f;

inline float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
inline float lerp(float a, float b, float t) { return a + (b - a) * t; }
/// A sine good to 0.1 %, @p x in turns, any sign.
inline float sinTurn(float x)
{
    x -= std::floor(x);
    const float t = 2.0f * x - 1.0f;                       // -1..1, sin(2 pi x) = -sin(pi t)
    const float y = 4.0f * t * (1.0f - std::fabs(t));
    return -(0.225f * (y * std::fabs(y) - y) + y);
}
/// Third-order Lagrange taps for a delay of @p mu (1..2) samples from the first.
inline void lagrange(float mu, float* c)
{
    const float a = mu, b = mu - 1.0f, d = mu - 2.0f, e = mu - 3.0f;
    c[0] = -b * d * e * (1.0f / 6.0f);
    c[1] = a * d * e * 0.5f;
    c[2] = -a * b * e * 0.5f;
    c[3] = a * b * d * (1.0f / 6.0f);
}
/// Straight up to 0.6, then bends towards 0.97 and never gets there.
inline float softClip(float x)
{
    const float a = std::fabs(x);
    if (a <= 0.6f) return x;
    const float u = a - 0.6f, y = 0.6f + 0.37f * u / (0.37f + u);
    return x < 0 ? -y : y;
}

/// How the bow holds a string that slips by @p t of what it can: all of it,
/// then less and less, 1 / (t + 0.75)^4. From a table: it is asked for every
/// sample of every bowed string.
constexpr int kGrip = 64;
constexpr float kGripTo = 4.0f;             // past it, a three hundredth and falling
struct GripTable {
    float v[kGrip + 2] = {};
    constexpr GripTable()
    {
        for (int i = 0; i < kGrip + 2; ++i) {
            const float t = 0.25f + (float)i * (kGripTo - 0.25f) / kGrip + 0.75f;
            v[i] = 1.0f / (t * t * t * t);
        }
    }
};
constexpr GripTable kGripTable;
inline float grip(float t)
{
    if (t <= 0.25f) return 1.0f;
    if (t >= kGripTo) return kGripTable.v[kGrip];
    const float at = (t - 0.25f) * (kGrip / (kGripTo - 0.25f));
    const int i = (int)at;
    return kGripTable.v[i] + (at - (float)i) * (kGripTable.v[i + 1] - kGripTable.v[i]);
}

struct Line {
    float* buf = nullptr;
    uint32_t mask = 0;

    // Set by retune(), reached by a slew.
    float a = 0, g = 0, c = 0, comp = 0;
    float aT = 0, gT = 0, cT = 0, compT = 0;
    float period = 0, periodT = 0;      // samples
    float bent = 0;                     // the bend and the vibrato as a part of the period
    float stretch = 1, invPeriod = 0;   // what they make of it
    uint32_t whole = 0;                 // the delay's first tap, and the four taps' weights
    float taps[4] = {};
    float delay = 0;                    // of the line itself, at the end of the last sub-block
    float lp = 0, ap1 = 0, ap2 = 0;     // filter states
    float side = 0;                     // the string's place on the rocking bridge
    float open = 1;                     // how much of it the bridge gets
    float tone = 0, toneLp = 0, toneLp2 = 0, toneCut = 0;    // the bow's place as heard, on the way out only
    float trim = 1, panL = 1, panR = 1;
    int bowAt = 8;                      // samples between the two passes at the bow

    // The hammer.
    int left = 0, wait = -1;
    float waitVel = 0;
    float hCos = 1, hSin = 0, hC = 1, hS = 0, hAmp = 0;   // a raised cosine by rotation
    float nEnv = 0, nDecay = 0, nLp = 0, nCut = 0.3f;
    float tension = 0;                  // a hard hit pulls the pitch up for a moment

    // The bow.
    float bite = 1;                     // the first moment grips harder: one slip a period, not two
    float bow = 0, vb = 0, slope = 5, force = 0;
    float both = 0, each = 1, hold = 0; // is it on the octave, and what is done about it
    float held = 0;                     // s
    float vibPhase = 0, vib = 0;

    float amp = 0, turn = 0, muteFor = 0;
    float breathPhase = 0;
};

/// Two samples out for one in, a block at a time: a half-band filter, 16 taps
/// on the odd phase.
template <int N>
struct Up2 {
    static constexpr int kPairs = 8, kPast = 2 * kPairs - 1;
    float h[kPast + N] = {};           // the last 15, then the block
    float c[kPairs] = {};
    void init()
    {
        std::memset(h, 0, sizeof h);
        float sum = 0;
        for (int j = 0; j < kPairs; ++j) {
            const float x = (float)j + 0.5f;
            const float w = 0.42f + 0.5f * std::cos(kPi * x / (kPairs + 0.25f)) + 0.08f * std::cos(2 * kPi * x / (kPairs + 0.25f));
            c[j] = std::sin(kPi * x) / (kPi * x) * w;
            sum += 2 * c[j];
        }
        for (float& v : c) v /= sum;
    }
    /// The block is in h + kPast; every other float of @p out, from the first.
    void run(float* out)
    {
        const float c0 = c[0], c1 = c[1], c2 = c[2], c3 = c[3], c4 = c[4], c5 = c[5], c6 = c[6], c7 = c[7];
        const float* m = h + kPast - kPairs;
        for (int i = 0; i < N; ++i, ++m, out += 4) {
            out[0] = m[0];
            float s = c0 * (m[1] + m[0]);
            s += c1 * (m[2] + m[-1]);
            s += c2 * (m[3] + m[-2]);
            s += c3 * (m[4] + m[-3]);
            s += c4 * (m[5] + m[-4]);
            s += c5 * (m[6] + m[-5]);
            s += c6 * (m[7] + m[-6]);
            s += c7 * (m[8] + m[-7]);
            out[2] = s;
        }
        std::memmove(h, h + N, kPast * sizeof(float));
    }
};

struct Reson {      // a band-pass, unit gain at its centre
    float b0 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    void set(float hz, float q, float rate)
    {
        const float w = 2 * kPi * hz / rate, al = std::sin(w) / (2 * q), n = 1 / (1 + al);
        b0 = al * n;
        a1 = -2 * std::cos(w) * n;
        a2 = (1 - al) * n;
    }
    void run(const float* x, float* out, float gain, bool add, uint32_t m)
    {
        float s1 = z1, s2 = z2;
        for (uint32_t n = 0; n < m; ++n) {
            const float y = b0 * x[n] + s1;
            s1 = s2 - a1 * y;
            s2 = -b0 * x[n] - a2 * y;
            out[n] = add ? out[n] + gain * y : gain * y;
        }
        z1 = s1, z2 = s2;
    }
};

constexpr int kRoomLines = 8;
constexpr float kRoomMs[kRoomLines] = {31.3f, 36.7f, 41.1f, 45.3f, 52.7f, 58.9f, 67.3f, 76.1f};
constexpr float kSpreadMs[2] = {5.1f, 8.3f};

} // namespace

struct WireEngine::Dsp {
    float rate = 22050;                 // half the output's: the strings have little above 10 kHz
    Up2<kBlock> upL, upR;
    float ready[4 * kBlock] = {};       // frames made and not yet given away
    uint32_t readyAt = 2 * kBlock;
    int still = 0;                      // control steps with nothing to hear
    uint32_t pos = 0;
    Line s[kStrings];
    std::unique_ptr<float[]> room;
    float* strings = nullptr;
    size_t stringFloats = 0, roomFloats = 0;

    float x[kStrings][kSub];
    float up[kSub], rock[kSub], hiss[kSub], mixL[kSub], mixR[kSub], thump[kSub];

    // The knobs, smoothed.
    float material = 1, bloom = 0.5f;
    int tuning = -1, key = -99;
    Material now{};
    float turnSin = 0, turnCos = 0;     // of the bridge's rotation, the cosine less one

    int nextTune = 0;
    uint32_t shapeIn = 0, shapeTurn = 0;
    float slow = 0;

    Reson body[2][3];
    float* roomLine[kRoomLines];
    uint32_t roomLen[kRoomLines], roomAt[kRoomLines];
    float roomLp[kRoomLines] = {};
    float* spread[2];
    uint32_t spreadLen[2], spreadAt[2];
    float env = 0;
    float warmL = 0, warmR = 0, warmCut = 0.05f;
    float dcL = 0, dcR = 0, dcXL = 0, dcXR = 0;
    uint32_t rng = 0x1234567u;

    float noise()
    {
        rng = rng * 1664525u + 1013904223u;
        return (float)(int32_t)rng * (1.0f / 2147483648.0f);
    }

    void blendMaterial()
    {
        const float m = clampf(material, 0.0f, (float)(kMaterials - 1));
        const int i = std::min((int)m, kMaterials - 2);
        const Material &p = kMaterialDefs[i], &q = kMaterialDefs[i + 1];
        const float t = m - (float)i;
        now.t60 = p.t60 * std::pow(q.t60 / p.t60, t);
        now.t60High = p.t60High * std::pow(q.t60High / p.t60High, t);
        now.stretch = lerp(p.stretch, q.stretch, t);
        now.width = p.width * std::pow(q.width / p.width, t);
        now.noise = lerp(p.noise, q.noise, t);
        now.body = lerp(p.body, q.body, t);
        now.gain = lerp(p.gain, q.gain, t);
        now.breath = lerp(p.breath, q.breath, t);
    }

    float periodOf(int i) const
    {
        return rate / (kRootHz * std::exp2((float)key / 12.0f) * kTuningDefs[tuning].ratio[i]);
    }

    /// The filters of string @p i for its pitch, material and damping, and
    /// how much of the period they take.
    void retune(int i)
    {
        Line& l = s[i];
        const float p = l.period, w0 = 2 * kPi / p, hz = rate / p;
        const float keep = std::pow(110.0f / hz, 0.35f);        // a short string rings shorter
        float t0 = now.t60 * keep, t3 = std::min(now.t60High * keep, t0 * 0.9f);
        if (now.breath > 0.001f) t3 *= std::exp2(now.breath * 1.8f * sinTurn(l.breathPhase));
        if (l.muteFor > 0) {
            t0 = 0.09f;
            t3 = 0.05f;
        }
        const float w3 = 2 * kPi * std::max(3000.0f, 2.5f * hz) / rate;
        // One pole a: |H|^2 = 1 / (1 + 2X(1 - cos w)), X = a / (1 - a)^2.
        const float r = std::exp(6.9078f / hz * (1.0f / t3 - 1.0f / t0));
        const float X = std::max((r * r - 1.0f) / (2 * (1 - std::cos(w3))), 1e-4f);
        l.aT = std::min((2 * X + 1 - std::sqrt(4 * X + 1)) / (2 * X), 0.93f);
        const float X1 = l.aT / ((1 - l.aT) * (1 - l.aT));
        const float at0 = 1.0f / std::sqrt(1 + 2 * X1 * (1 - std::cos(w0)));
        l.gT = std::min(std::exp(-6.9078f / (hz * t0)) / at0, 0.99997f);
        const float lossDelay = std::atan2(l.aT * std::sin(w0), 1 - l.aT * std::cos(w0)) / w0;
        const float dc = std::min(1 + now.stretch * p * 0.5f, 40.0f);
        l.cT = (1 - dc) / (1 + dc);
        const float apDelay = 1 - 2 * std::atan2(l.cT * std::sin(w0), 1 + l.cT * std::cos(w0)) / w0;
        l.compT = lossDelay + 2 * apDelay;
        l.trim = std::pow(hz / 110.0f, 0.32f);
    }

    void strike(int i, float vel)
    {
        Line& l = s[i];
        if (l.muteFor > 0) {
            l.muteFor = 0;
            retune(i);
        }
        // No two hits land on quite the same spot; under the bow the spot is the bow's.
        const float spot = l.bow > 0 ? 1.0f : 1.0f + 0.12f * noise();
        l.bowAt = std::max(3, (int)(kBeta * spot * l.period + 0.5f));
        const float ms = now.width * std::pow(l.period / 200.0f, 0.45f) * (1.7f - 1.15f * vel) * (0.94f + 0.06f * noise());
        const float n = clampf(ms * 0.001f * rate, 4.0f, 0.62f * l.period);
        l.left = (int)n;
        const float w = 2 * kPi / (float)l.left;
        l.hC = std::cos(w);
        l.hS = std::sin(w);
        l.hCos = 1;
        l.hSin = 0;
        // The same energy whatever the string's length and the hammer's width.
        const float loud = 0.06f + 0.94f * vel * std::sqrt(vel);
        l.hAmp = 0.5f * 0.21f * loud * std::sqrt(l.period / n);
        l.nEnv = 0.7f * loud * now.noise * (0.35f + 0.65f * vel);
        l.nDecay = std::exp(-1.0f / (0.004f * rate));
        l.nCut = clampf(0.15f + 0.85f * vel * vel, 0, 0.91f);
        l.tension = 0.0035f * vel * vel * vel;
    }

    ~Dsp() { std::free(strings); }
    bool prepare(uint32_t sampleRate);
    void control(WireEngine& e, uint32_t frames);
    void strings16(uint32_t m);
    void space(float* outL, float* outR, uint32_t m);
    void step(WireEngine& e);
    void picture(WireEngine& e);
};

bool WireEngine::Dsp::prepare(uint32_t sampleRate)
{
    rate = 0.5f * (float)sampleRate;
    upL.init();
    upR.init();
    readyAt = 2 * kBlock;
    still = 0;
    // The lowest pitch a string can be asked for sets its line: 0-4 the
    // root's octave, 5-9 the next, 10-15 the third, a whole tone to spare.
    const float lowest = kRootHz * std::exp2((float)kKeyMin / 12.0f) * 0.86f;
    uint32_t len[kStrings];
    stringFloats = 0;
    for (int i = 0; i < kStrings; ++i) {
        const float hz = lowest * (i < 4 ? 1.0f : i < 10 ? 2.0f : 4.0f) * (i == 4 ? 0.75f : 1.0f);
        uint32_t n = 64;
        while ((float)n < rate / hz + 24.0f) n <<= 1;
        len[i] = n;
        stringFloats += n;
    }
    std::free(strings);
    strings = static_cast<float*>(fastAlloc(stringFloats * sizeof(float)));   // read and written every block
    if (!strings) return false;
    std::fill_n(strings, stringFloats, 0.0f);
    float* p = strings;
    for (int i = 0; i < kStrings; ++i) {
        s[i] = Line();
        s[i].buf = p;
        s[i].mask = len[i] - 1;
        p += len[i];
        s[i].side = ((float)i - 7.5f) / 18.4391f;                               // of length 1 over the sixteen
        const float pan = 0.5f + 0.62f * ((float)i / (kStrings - 1) - 0.5f);   // low left, high right
        s[i].panL = std::cos(pan * kPi / 2) * 1.2f;
        s[i].panR = std::sin(pan * kPi / 2) * 1.2f;
        s[i].vibPhase = 0.37f * (float)i;
        s[i].breathPhase = 0.618f * (float)i;
    }

    roomFloats = 0;
    for (int k = 0; k < kRoomLines; ++k) roomFloats += roomLen[k] = (uint32_t)(kRoomMs[k] * 0.001f * rate) | 1u;
    for (int k = 0; k < 2; ++k) roomFloats += spreadLen[k] = (uint32_t)(kSpreadMs[k] * 0.001f * rate) | 1u;
    room = std::make_unique<float[]>(roomFloats);
    p = room.get();
    for (int k = 0; k < kRoomLines; ++k) {
        roomLine[k] = p;
        roomAt[k] = 0;
        p += roomLen[k];
        roomLp[k] = 0;
    }
    for (int k = 0; k < 2; ++k) {
        spread[k] = p;
        spreadAt[k] = 0;
        p += spreadLen[k];
    }
    static constexpr float kBodyHz[3] = {112.0f, 218.0f, 415.0f};
    static constexpr float kBodyQ[3] = {6.0f, 8.0f, 7.0f};
    for (int ch = 0; ch < 2; ++ch) {
        for (int k = 0; k < 3; ++k) {
            body[ch][k] = Reson();
            body[ch][k].set(kBodyHz[k] * (ch ? 1.045f : 1.0f), kBodyQ[k], rate);
        }
    }
    warmCut = 1 - std::exp(-2 * kPi * 260.0f / rate);
    pos = 0;
    env = dcL = dcR = dcXL = dcXR = 0;
    tuning = -1;
    return true;
}

/// The setters' wishes, once a block.
void WireEngine::Dsp::control(WireEngine& e, uint32_t frames)
{
    const float dt = (float)frames / rate;
    const float k = 1 - std::exp(-dt / 0.06f);
    material += (clampf(e.material_.load(std::memory_order_relaxed), 0, kMaterials - 1) - material) * k;
    bloom += (clampf(e.bloom_.load(std::memory_order_relaxed), 0, 1) - bloom) * k;
    blendMaterial();

    // A rotation: what the bridge gives one string it takes from another, and
    // the sum of their energy stays what it was, whatever the angle.
    const float turn = 0.004f + 0.12f * bloom * std::sqrt(bloom);
    turnSin = std::sin(turn);
    turnCos = std::cos(turn) - 1;

    const int t = std::clamp(e.tuning_.load(std::memory_order_relaxed), 0, kTunings - 1);
    const int y = std::clamp(e.key_.load(std::memory_order_relaxed), kKeyMin, kKeyMax);
    if (t != tuning || y != key) {
        const bool first = tuning < 0;
        tuning = t;
        key = y;
        for (int i = 0; i < kStrings; ++i) {
            s[i].periodT = periodOf(i);
            if (!first) continue;
            Line& l = s[i];
            l.period = l.periodT;
            retune(i);
            l.a = l.aT, l.g = l.gT, l.c = l.cT, l.comp = l.compT;
            l.delay = l.period - l.comp;
            l.whole = (uint32_t)(l.delay - 1.0f);
            lagrange(l.delay - (float)l.whole, l.taps);
            l.bowAt = std::max(3, (int)(kBeta * l.period + 0.5f));
        }
    }

    // How far a smoothing of so many seconds gets in this block.
    const auto got = [dt](float sec) { return 1 - std::exp(-dt / sec); };
    const float bowOn = got(0.05f), bowOff = got(0.03f), biteKeep = 1 - got(0.25f), vibIn = got(0.2f),
                tensionKeep = 1 - got(0.09f), bendIn = got(0.012f), toneIn = got(0.04f);

    const uint32_t held = e.held_.load(std::memory_order_acquire);
    const uint32_t seen = e.bowSeen_.load(std::memory_order_relaxed);
    const uint32_t damp = e.damp_.load(std::memory_order_relaxed) ? e.damp_.exchange(0, std::memory_order_relaxed) : 0;
    for (int i = 0; i < kStrings; ++i) {
        Line& l = s[i];
        bool mute = damp & (1u << i);
        if (e.strike_[i].load(std::memory_order_relaxed)) {
            const uint32_t q = e.strike_[i].exchange(0, std::memory_order_acquire);
            const float vel = (float)(q & 1023u) / 1023.0f;
            // A tap much softer than what rings is a finger laid on the string.
            if ((q & (1u << 31)) && vel < 0.24f && l.amp > 0.05f + 0.6f * vel * std::sqrt(vel)) {
                mute = true;
            } else {
                l.wait = (int)((float)((q >> 10) & 1023u) * 0.001f * rate);
                l.waitVel = vel;
            }
            l.held = 0;
        }
        if (mute) {
            l.muteFor = 0.35f;
            l.wait = -1;
            retune(i);
        } else if (l.muteFor > 0) {
            l.muteFor -= dt;
            if (l.muteFor <= 0) retune(i);
        }

        float want = 0;
        if (held & (1u << i)) {
            l.held += dt;
            if (seen & (1u << i)) {
                // A resting finger is no bow, and a hit's own push is over in 90 ms.
                if (l.held > 0.09f) want = clampf((e.bow_[i].load(std::memory_order_relaxed) - 0.05f) / 0.95f, 0, 1);
            } else if (l.held > 0.45f) {
                want = std::min((l.held - 0.45f) * 0.35f, 0.38f);
            }
            if (l.muteFor > 0 && want > 0.02f) {
                l.muteFor = 0;
                retune(i);
            }
        } else {
            l.held = 0;
        }
        l.bow += (want - l.bow) * (want > l.bow ? bowOn : bowOff);
        if (l.bow < 1e-4f && want <= 0) l.bow = 0;
        // Its octaves would drain a bowed string's fundamental and leave the bow
        // on the next partial. Less of it on the bridge, both ways alike: that
        // can only take energy off the rotation, never add any.
        l.open = 1 - 0.7f * std::min(l.bow * 12.0f, 1.0f);
        l.bite = l.bow <= 0 ? 1 : l.bite * biteKeep;

        // Alive: a slow vibrato that comes with the bow, deeper the harder it leans.
        l.vibPhase += dt * (4.7f + 0.055f * (float)i);
        if (l.vibPhase > 64) l.vibPhase -= 64;
        const float depth = l.held > 0.6f ? 0.0045f * l.bow * std::min(l.held - 0.6f, 1.0f) : 0;
        l.vib += (depth - l.vib) * vibIn;
        l.breathPhase += dt * (0.09f + 0.007f * (float)i);
        if (l.breathPhase > 64) l.breathPhase -= 64;
        l.tension *= tensionKeep;
        const float semis = clampf(e.bend_[i].load(std::memory_order_relaxed), -2, 2);
        const float bent = 0.05776f * semis + l.vib * sinTurn(l.vibPhase) + l.tension -
                           0.13f * now.stretch * std::min(l.bow * 25.0f, 1.0f);   // a bow pulls a stiff string sharp
        l.bent += (bent - l.bent) * bendIn;
        l.stretch = 1 - l.bent + 0.5f * l.bent * l.bent;
        const float tone = clampf(e.tone_[i].load(std::memory_order_relaxed), -1, 1);
        l.tone += (tone - l.tone) * toneIn;
        if (std::fabs(l.tone) < 0.004f && tone == 0) l.tone = 0;
        else l.toneCut = 1 - std::exp((l.tone < 0 ? -9.4f : -63.0f) / l.period);  // 1.5 or 10 times its note
        l.invPeriod = 1 / (l.period * l.stretch);
        e.bowOn_[i].store(l.bow, std::memory_order_relaxed);
        e.amp_[i].store(l.amp, std::memory_order_relaxed);
    }
    // Two strings a block get new filters: all sixteen within 12 ms.
    for (int k2 = 0; k2 < 2; ++k2) {
        retune(nextTune);
        nextTune = (nextTune + 1) % kStrings;
    }
}

/// A sub-block of @p m <= kSub frames of all strings into mixL / mixR. It
/// never crosses a multiple of kSub, so what is written never wraps.
void WireEngine::Dsp::strings16(uint32_t m)
{
    const float inv = 1.0f / (float)m;
    const float part = (float)m / kSub, slew = 0.26f * part, glide = std::min((float)m / (0.075f * rate), 1.0f);
    float sumU[kSub] = {}, sumR[kSub] = {};

    // What comes back to the bridge on every string.
    for (int i = 0; i < kStrings; ++i) {
        Line& l = s[i];
        l.period += (l.periodT - l.period) * glide;
        l.a += (l.aT - l.a) * slew;
        l.g += (l.gT - l.g) * slew;
        l.c += (l.cT - l.c) * slew;
        l.comp += (l.compT - l.comp) * slew;
        const float per = l.period * l.stretch;
        const float to = clampf(per - l.comp, (float)kSub + 4.0f, (float)l.mask - (float)kSub - 6.0f);
        l.turn += (float)m * l.invPeriod;
        if (l.turn >= 1) l.turn -= (float)(int)l.turn;

        const uint32_t whole = (uint32_t)(to - 1.0f);
        if (whole != l.whole) {             // the same delay said from the next sample
            l.whole = whole;
            lagrange(l.delay - (float)whole, l.taps);
        }
        l.delay = to;
        float ce[4];
        lagrange(to - (float)whole, ce);
        float c0 = l.taps[0], c1 = l.taps[1], c2 = l.taps[2], c3 = l.taps[3];
        const float s0 = (ce[0] - c0) * inv, s1 = (ce[1] - c1) * inv, s2 = (ce[2] - c2) * inv, s3 = (ce[3] - c3) * inv;
        std::memcpy(l.taps, ce, sizeof ce);

        const uint32_t first = (pos - whole - 3) & l.mask;
        const float* rd = l.buf + first;
        float round[kSub + 3];
        if (first + m + 3 > l.mask + 1) {
            for (uint32_t n = 0; n < kSub + 3; ++n) round[n] = l.buf[(first + n) & l.mask];
            rd = round;
        }
        const float b = (1 - l.a), g = l.g, ap = l.c, open = l.open, side = l.side * open;
        float lp = l.lp, z1 = l.ap1, z2 = l.ap2;
        float r3 = rd[0], r2 = rd[1], r1 = rd[2];
        rd += 3;
        float* xs = x[i];
        for (uint32_t n = 0; n < m; ++n) {
            const float r0 = rd[n];
            const float in = c0 * r0 + c1 * r1 + c2 * r2 + c3 * r3;
            r3 = r2, r2 = r1, r1 = r0;
            c0 += s0, c1 += s1, c2 += s2, c3 += s3;
            lp += b * (in - lp);
            const float y = g * lp;
            const float y1 = ap * y + z1;
            z1 = y - ap * y1;
            const float y2 = ap * y1 + z2;
            z2 = y1 - ap * y2;
            xs[n] = y2;
            sumU[n] += open * y2;
            sumR[n] += side * y2;
        }
        l.lp = lp + kTiny, l.ap1 = z1, l.ap2 = z2;
        float peak = 0;
        for (uint32_t n = 0; n < m; n += 3) peak = std::max(peak, std::fabs(xs[n]));
        l.amp = std::max(peak, l.amp * (1 - 14.0f * (float)m / rate));
    }

    // The bridge turns what all of them bring in the plane of its two moves.
    for (uint32_t n = 0; n < m; ++n) {
        const float u = kUp * sumU[n], r = sumR[n];
        up[n] = kUp * (turnCos * u - turnSin * r);
        rock[n] = turnSin * u + turnCos * r;
        mixL[n] = mixR[n] = thump[n] = 0;
        hiss[n] = noise();
    }

    for (int i = 0; i < kStrings; ++i) {
        Line& l = s[i];
        float* wr = l.buf + (pos & l.mask);
        const float open = l.open, side = l.side * open, gl = l.panL * l.trim, gr = l.panR * l.trim;
        const float* xs = x[i];
        for (uint32_t n = 0; n < m; ++n) {
            const float y = xs[n];
            wr[n] = y + open * up[n] + side * rock[n];
            mixL[n] += gl * y;
            mixR[n] += gr * y;
        }
        if (l.tone != 0) {                  // on what is heard of it only: the string stays in tune
            /* Left: what is above 1.5 times the note goes. Right: much more of
             * what is above 10 times it. Two poles each. */
            const bool soft = l.tone < 0;
            const float a = std::fabs(l.tone), cut = l.toneCut;
            const float dry = soft ? -a : 8.5f * a, low = soft ? 0 : -18.0f * a, low2 = soft ? 1.9f * a : 9.0f * a;
            float lp = l.toneLp, lp2 = l.toneLp2;
            for (uint32_t n = 0; n < m; ++n) {
                lp += cut * (xs[n] - lp);
                lp2 += cut * (lp - lp2);
                const float d = dry * xs[n] + low * lp + low2 * lp2;
                mixL[n] += gl * d;
                mixR[n] += gr * d;
            }
            l.toneLp2 = lp2 + kTiny;
            l.toneLp = lp + kTiny;
        }

        if (l.wait >= 0) {
            l.wait -= (int)m;
            if (l.wait < 0) {
                l.wait = -1;
                strike(i, l.waitVel);
            }
        }
        // Whatever touches the string goes in twice, `back` samples apart.
        const uint32_t back = (uint32_t)l.bowAt;
        if (l.left > 0 || l.nEnv > 0) {
            for (uint32_t n = 0; n < m; ++n) {
                float f = 0;
                if (l.left > 0) {
                    --l.left;
                    const float hc = l.hCos * l.hC - l.hSin * l.hS;
                    l.hSin = l.hSin * l.hC + l.hCos * l.hS;
                    l.hCos = hc;
                    f = l.hAmp * (1 - hc);
                }
                l.nLp += l.nCut * (hiss[n] * l.nEnv - l.nLp);
                l.nEnv *= l.nDecay;
                f += l.nLp;
                thump[n] += f;
                wr[n] += f;
                l.buf[(pos + n - back) & l.mask] -= f;
            }
            if (l.nEnv < 1e-6f) l.nEnv = l.nLp = 0;
        }

        // The bow: its speed, how hard it grips, and whether it touches at all.
        const float p = l.bow, force = std::min(p * 25.0f, 1.0f);
        if (force <= 0 && l.force <= 0) continue;
        const float vb = 0.008f + 0.090f * p, slope = (0.30f - 0.12f * p) * (1 - 0.8f * l.bite) / vb;
        const float dForce = (force - l.force) * inv, dVb = (vb - l.vb) * inv, dSlope = (slope - l.slope) * inv;
        const float rosin = (0.08f + 0.62f * p * p) * (i & 1 ? 1.0f : -1.0f);
        const uint32_t mask = l.mask;
        float* buf = l.buf;
        // A bow can settle on the octave and leave the string's own note out,
        // most of all where an octave string has just taken it. Then the wave
        // repeats after half a period; as long as it does, what the two halves
        // have in common is held back, and the note comes up under it.
        const uint32_t half = (uint32_t)(0.5f * l.period * l.stretch + 0.5f);
        float both = 0, each = 1e-9f;
        for (uint32_t n = 0; n < m; n += 2) {
            const float h = buf[(pos + n - half) & mask];
            both += xs[n] * h;
            each += xs[n] * xs[n] + h * h;
        }
        l.both += (both - l.both) * 0.04f;
        l.each += (each - l.each) * 0.04f;
        const float hold = std::clamp(2 * l.both / l.each - 0.4f, 0.0f, 0.3f) * force;
        if (hold > 0 || l.hold > 0) {
            float k = l.hold;
            for (uint32_t n = 0; n < m; ++n) {
                k += (hold - l.hold) * inv;
                wr[n] -= k * (xs[n] + buf[(pos + n - half) & mask]);
            }
            l.hold = hold;
        }
        float fo = l.force, sp = l.vb, sl = l.slope;
        for (uint32_t n = 0; n < m; ++n) {
            fo += dForce;
            sp += dVb;
            sl += dSlope;
            float& late = buf[(pos + n - back) & mask];
            const float slip = sp + sp * rosin * hiss[n] - wr[n] + late;
            const float f = fo * slip * grip(std::fabs(slip) * sl);
            wr[n] += f;
            late -= f;
        }
        l.force = force;
        l.vb = vb;
        l.slope = slope;
    }
    pos += m;
}

/// The box, the room and the limiter over mixL / mixR.
void WireEngine::Dsp::space(float* outL, float* outR, uint32_t m)
{
    const float wood = now.body * 0.9f, dry = 0.34f * now.gain;
    const float send = 0.10f + 0.50f * bloom, size = 0.60f + 0.36f * std::sqrt(bloom);
    const float fall = 1 - 1 / (0.35f * rate), rise = 1 - std::exp(-1 / (0.0015f * rate));
    float in[kSub];
    float* mix[2] = {mixL, mixR};
    float* warm[2] = {&warmL, &warmR};
    for (int ch = 0; ch < 2; ++ch) {
        float* x1 = mix[ch];
        float w = *warm[ch], box[kSub], hit[kSub];
        for (uint32_t n = 0; n < m; ++n) {
            hit[n] = x1[n] + 0.35f * thump[n];
            w += warmCut * (x1[n] - w);
            x1[n] += kWarm * w;
        }
        *warm[ch] = w;
        body[ch][0].run(hit, box, 1.0f, false, m);
        body[ch][1].run(hit, box, 1.0f, true, m);
        body[ch][2].run(hit, box, 0.7f, true, m);
        for (uint32_t n = 0; n < m; ++n) x1[n] = dry * (x1[n] + wood * box[n]);
    }
    for (uint32_t n = 0; n < m; ++n) in[n] = send * 0.5f * (mixL[n] + mixR[n]) + kTiny;
    for (int k = 0; k < 2; ++k) {
        for (uint32_t n = 0; n < m; ++n) {
            float& cell = spread[k][spreadAt[k]];
            const float d = cell, u = in[n] - 0.62f * d;
            cell = u;
            in[n] = d + 0.62f * u;
            if (++spreadAt[k] == spreadLen[k]) spreadAt[k] = 0;
        }
    }

    // Eight lines, each longer than a sub-block, so they are read and
    // written a line at a time.
    float tap[kRoomLines][kSub], all[kSub] = {};
    for (int k = 0; k < kRoomLines; ++k) {
        float lp = roomLp[k];
        const float sign = k & 2 ? -0.6f : 0.6f;
        float* side = mix[k & 1];
        uint32_t at = roomAt[k];
        for (uint32_t n = 0; n < m; ++n) {
            lp += 0.66f * (roomLine[k][at] - lp);
            if (++at == roomLen[k]) at = 0;
            tap[k][n] = lp;
            all[n] += lp;
            side[n] += sign * lp;
        }
        roomLp[k] = lp;
    }
    for (int k = 0; k < kRoomLines; ++k) {
        uint32_t at = roomAt[k];
        for (uint32_t n = 0; n < m; ++n) {
            roomLine[k][at] = in[n] + size * (tap[k][n] - (2.0f / kRoomLines) * all[n]);
            if (++at == roomLen[k]) at = 0;
        }
        roomAt[k] = at;
    }

    for (uint32_t n = 0; n < m; ++n) {
        dcL = mixL[n] - dcXL + 0.997f * dcL;
        dcXL = mixL[n];
        dcR = mixR[n] - dcXR + 0.997f * dcR;
        dcXR = mixR[n];
        const float peak = std::max(std::fabs(dcL), std::fabs(dcR));
        env = peak > env ? env + rise * (peak - env) : env * fall;
        const float gain = env > 0.35f ? 0.35f / env * (1 + 0.45f * (env - 0.35f) / (0.4f + env)) : 1.0f;
        outL[n] = kOut * softClip(gain * dcL);
        outR[n] = kOut * softClip(gain * dcR);
    }
}

/// One period of each string, always from the same point of its swing moved
/// on a little: the picture is the real wave, some hundred times slower.
void WireEngine::Dsp::picture(WireEngine& e)
{
    slow += 0.055f;
    if (slow >= 1) slow -= 1;
    for (int i = 0; i < kStrings; ++i) {
        const Line& l = s[i];
        const float per = l.period;
        float ph = l.turn - slow * (1.0f + 0.03f * (float)i);
        ph -= std::floor(ph);
        for (int k = 0; k < kShape; ++k) {
            // A whole period may reach past the line's end by the filters' few samples.
            uint32_t back = (uint32_t)((float)k * per / kShape) + (uint32_t)(ph * per);
            if (back >= (uint32_t)per) back -= (uint32_t)per;
            const float w = l.buf[(pos - 1 - back) & l.mask];
            e.shape_[i][k].store((int16_t)clampf(w * kShapeScale, -32000, 32000), std::memory_order_relaxed);
        }
    }
}

WireEngine::WireEngine()
{
    for (int i = 0; i < kStrings; ++i) {
        strike_[i].store(0);
        bow_[i].store(0);
        bend_[i].store(0);
        tone_[i].store(0);
        amp_[i].store(0);
        bowOn_[i].store(0);
        for (auto& v : shape_[i]) v.store(0);
    }
}
WireEngine::~WireEngine() = default;

void WireEngine::unload() { d_.reset(); }

void WireEngine::onPrepare(uint32_t, uint32_t sampleRate)
{
    d_.reset();
    auto d = makeFast<Dsp>();
    if (!d) return;
    d->material = material_.load();
    d->bloom = bloom_.load();
    if (d->prepare(sampleRate)) d_ = std::move(d);
}

size_t WireEngine::memoryBytes() const
{
    return d_ ? sizeof(Dsp) + sizeof(*this) + (d_->stringFloats + d_->roomFloats) * sizeof(float) : 0;
}

void WireEngine::press(int s, float vel)
{
    s &= 15;
    const uint32_t bit = 1u << s;
    bow_[s].store(0, std::memory_order_relaxed);
    bend_[s].store(0, std::memory_order_relaxed);
    bowSeen_.fetch_and(~bit, std::memory_order_relaxed);
    strike_[s].store((1u << 31) | (uint32_t)(1 + 1022 * clampf(vel, 0, 1)), std::memory_order_release);
    held_.fetch_or(bit, std::memory_order_release);
}

void WireEngine::release(int s)
{
    s &= 15;
    held_.fetch_and(~(1u << s), std::memory_order_release);
    bend_[s].store(0, std::memory_order_relaxed);
}

void WireEngine::pluck(int s, float vel, float delayMs)
{
    const uint32_t ms = (uint32_t)clampf(delayMs, 0, 1000);
    strike_[s & 15].store((ms << 10) | (uint32_t)(1 + 1022 * clampf(vel, 0, 1)), std::memory_order_release);
}

void WireEngine::bow(int s, float pressure)
{
    s &= 15;
    bow_[s].store(clampf(pressure, 0, 1), std::memory_order_relaxed);
    bowSeen_.fetch_or(1u << s, std::memory_order_relaxed);
}

void WireEngine::shape(int s, float out[kShape]) const
{
    for (int k = 0; k < kShape; ++k)
        out[k] = (float)shape_[s & 15][k].load(std::memory_order_relaxed) * (1.0f / kShapeScale);
}

/// The next 2 * kBlock frames into ready.
void WireEngine::Dsp::step(WireEngine& e)
{
    /* Nobody at it and the last string long gone: nothing runs until the next
     * hit, but the knobs' wishes wait in the setters. */
    if (still > 200) {
        bool asked = e.held_.load(std::memory_order_relaxed) != 0;
        for (int i = 0; i < kStrings; ++i) asked |= e.strike_[i].load(std::memory_order_relaxed) != 0;
        if (!asked) return;
        still = 0;
    }
    control(e, kBlock);
    for (uint32_t n = 0; n < kBlock; n += kSub) {
        strings16(kSub);
        space(upL.h + upL.kPast + n, upR.h + upR.kPast + n, kSub);
    }
    upL.run(ready);
    upR.run(ready + 1);
    float loud = env;
    bool busy = false;
    for (const Line& l : s) {
        loud = std::max(loud, l.amp);
        busy |= l.wait >= 0 || l.left > 0 || l.held > 0;
    }
    still = busy || loud > 2e-5f ? 0 : still + 1;
    if (still > 200) std::memset(ready, 0, sizeof ready);
    shapeIn += kBlock;
    if (shapeIn >= (uint32_t)(rate * 0.03f)) {
        shapeIn = 0;
        picture(e);
    }
}

void WireEngine::process(const float*, float* out, uint32_t frames)
{
    if (!d_) {
        std::memset(out, 0, frames * 2 * sizeof(float));
        return;
    }
    Dsp& d = *d_;
    for (uint32_t done = 0; done < frames;) {
        if (d.readyAt >= 2 * kBlock) {
            d.step(*this);
            d.readyAt = 0;
        }
        const uint32_t n = std::min(frames - done, 2 * kBlock - d.readyAt);
        std::memcpy(out + 2 * done, d.ready + 2 * d.readyAt, n * 2 * sizeof(float));
        d.readyAt += n;
        done += n;
    }
    float peak = 0;
    for (uint32_t n = 0; n < frames * 2; ++n) peak = std::max(peak, std::fabs(out[n]));
    level_.store(peak, std::memory_order_relaxed);
}

} // namespace wire
