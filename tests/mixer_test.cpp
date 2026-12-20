#include "Mixer.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <thread>
int main() {
    auto s = std::make_shared<Sample>(); s->rate = 48000;
    for (int i = 0; i < 4800; i++) { float v = std::sin(i * 0.1f) * 0.8f; s->frames.push_back(v); s->frames.push_back(v); }
    mixer::detail::setRate(48000);
    std::vector<float> out(256 * 2);
    // 1. a click plays, then ends (the circle of life)
    mixer::play(s, 1.f, 1.f);
    int chunks = 0; float peak = 0;
    for (; chunks < 40; chunks++) { mixer::detail::render(out.data(), 256); for (float f : out) peak = std::max(peak, std::fabs(f)); }
    printf("peak %.2f\n", peak); assert(peak > 0.5f);
    for (float f : out) assert(f == 0.f); // finished after 4800 frames (19 chunks)
    // 2. speed 2 => half as long (science!)
    mixer::play(s, 1.f, 2.f); int active = 0;
    for (int c = 0; c < 40; c++) { mixer::detail::render(out.data(), 256); bool any = false; for (float f : out) any |= f != 0; active += any; }
    printf("speed2 chunks %d\n", active); assert(active >= 9 && active <= 11);
    // 3. 100 stacked clicks stay in [-1,1] (hard clip) and soft clip, aka "please do not blow up my speakers"
    for (int i = 0; i < 100; i++) mixer::play(s, 1.f, 1.f);
    mixer::detail::render(out.data(), 256); for (float f : out) assert(std::fabs(f) <= 1.f);
    mixer::setSoftClip(true);
    for (int i = 0; i < 100; i++) mixer::play(s, 1.f, 1.f);
    mixer::detail::render(out.data(), 256); for (float f : out) assert(std::fabs(f) <= 1.f);
    // 4. cut stops clicks but not noise
    mixer::setNoise(s, 0.5f, 1.f); mixer::play(s, 1.f, 1.f); mixer::cutAll();
    for (int c = 0; c < 60; c++) mixer::detail::render(out.data(), 256);
    bool any = false; for (float f : out) any |= f != 0; assert(any); // noise still looping after 60 chunks (it never sleeps)
    mixer::setNoise(nullptr, 1.f, 1.f); mixer::detail::render(out.data(), 256); mixer::detail::render(out.data(), 256);
    for (float f : out) assert(f == 0.f);
    // 5. a click scheduled 30 ms ahead starts \~30 ms later, not at once (patience test)
    mixer::play(s, 1.f, 1.f, mixer::nowNs() + 30'000'000);
    int firstSound = -1;
    for (int c = 0; c < 40 && firstSound < 0; c++) { mixer::detail::render(out.data(), 256); for (float f : out) if (f != 0) { firstSound = c; break; } }
    printf("delayed click starts in chunk %d (30ms = \~5.6 chunks)\n", firstSound); assert(firstSound >= 4 && firstSound <= 7);
    puts("all mixer tests passed");
}
