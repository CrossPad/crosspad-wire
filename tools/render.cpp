// SPDX-License-Identifier: GPL-3.0-or-later
//
// wire_render OUT.wav SECONDS [RATE] < score: the engine to a 16-bit WAV.
// A score line is "TIME VERB [STRING] [VALUE] [VALUE]", in time order:
//   press s vel | release s | bow s p | bend s semis | pluck s vel ms | damp s
//   material m | bloom b | tuning t | key k | hush
// "-f" as RATE's suffix (44100f) writes float32 instead.
#include "WireEngine.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

struct Ev { double t; std::string verb; float a = 0, b = 0, c = 0; };

int main(int argc, char** argv)
{
    if (argc < 3) return 2;
    const double sec = std::atof(argv[2]);
    const uint32_t rate = argc > 3 ? (uint32_t)std::atoi(argv[3]) : 44100;
    const bool flt = argc > 3 && std::strchr(argv[3], 'f');
    std::vector<Ev> score;
    for (std::string line; std::getline(std::cin, line);) {
        std::istringstream is(line);
        Ev e;
        if (is >> e.t >> e.verb) { is >> e.a >> e.b >> e.c; score.push_back(e); }
    }
    static wire::WireEngine w;
    // What is set at 0 is there from the start, not slid to.
    size_t at = 0;
    auto play = [&](const Ev& e) {
        const int s = (int)e.a;
        if (e.verb == "press") w.press(s, e.b);
        else if (e.verb == "release") w.release(s);
        else if (e.verb == "bow") w.bow(s, e.b);
        else if (e.verb == "bend") w.bend(s, e.b);
        else if (e.verb == "pluck") w.pluck(s, e.b, e.c);
        else if (e.verb == "damp") w.damp(s);
        else if (e.verb == "hush") w.dampAll();
        else if (e.verb == "material") w.setMaterial(e.a);
        else if (e.verb == "bloom") w.setBloom(e.a);
        else if (e.verb == "tuning") w.setTuning(s);
        else if (e.verb == "key") w.setKey(s);
        else std::fprintf(stderr, "? %s\n", e.verb.c_str());
    };
    while (at < score.size() && score[at].t <= 0) play(score[at++]);
    constexpr uint32_t kBlock = 64;
    w.onPrepare(kBlock, rate);
    std::vector<float> out;
    float in[2 * kBlock] = {}, b[2 * kBlock];
    for (uint64_t n = 0; n < (uint64_t)(sec * rate); n += kBlock) {
        while (at < score.size() && score[at].t * rate <= (double)n) play(score[at++]);
        w.process(in, b, kBlock);
        out.insert(out.end(), b, b + 2 * kBlock);
    }
    FILE* f = std::fopen(argv[1], "wb");
    if (!f) return 1;
    const uint32_t bytes = flt ? 4 : 2, data = (uint32_t)out.size() * bytes, riff = data + 36, sixteen = 16;
    const uint16_t fmt = flt ? 3 : 1, ch = 2, align = (uint16_t)(2 * bytes), bits = (uint16_t)(8 * bytes);
    const uint32_t bps = rate * align;
    std::fwrite("RIFF", 1, 4, f), std::fwrite(&riff, 4, 1, f), std::fwrite("WAVEfmt ", 1, 8, f);
    std::fwrite(&sixteen, 4, 1, f), std::fwrite(&fmt, 2, 1, f), std::fwrite(&ch, 2, 1, f), std::fwrite(&rate, 4, 1, f);
    std::fwrite(&bps, 4, 1, f), std::fwrite(&align, 2, 1, f), std::fwrite(&bits, 2, 1, f);
    std::fwrite("data", 1, 4, f), std::fwrite(&data, 4, 1, f);
    for (float v : out) {
        if (flt) { std::fwrite(&v, 4, 1, f); continue; }
        const int16_t i = (int16_t)std::lrint(std::fmax(-1.f, std::fmin(1.f, v)) * 32767.f);
        std::fwrite(&i, 2, 1, f);
    }
    std::fclose(f);
}
