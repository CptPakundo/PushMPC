// Module "scene_judge": engine/src/scene_judge.h, what the engine's self-test says of a method's answer. Every wrong answer a broken method was
// seen or feared to give is drawn here and must be refused, for the reason that is true; the right ones pass, also brighter, flatter or twice as large.
#include "logic_test.h"
#include "../../engine/src/scene_judge.h"

namespace {
using namespace pushmpc::selftest;
std::vector<float> drawn(uint32_t w, uint32_t h, double moment, double gain = 1, double lift = 0, double noise = 0, bool mixed = false)
{
    std::vector<float> v; v.reserve(size_t(w) * h); uint32_t seed = 1;
    for (uint32_t y = 0; y < h; ++y) for (uint32_t x = 0; x < w; ++x) {
        seed = seed * 1664525u + 1013904223u;
        const double fx = double(x) * kWidth / w, fy = double(y) * kHeight / h, is = mixed ? blend(fx, fy, moment) : scene(fx, fy, moment);
        v.push_back(float(lift + gain * is + noise * (double(seed >> 16) / 65536 - 0.5)));
    }
    return v;
}
struct Row { const char* name; double shows, due, gain, lift, noise; const char* wrong; bool mixed = false; };   // the moment it shows, the one that is due
const Row rows[] = {
    { "the newest picture", 15, 15, 1, 0, 0, "" }, { "the one halfway", 14.5, 14.5, 1, 0, 0, "" }, { "halfway, with a little noise", 14.5, 14.5, 1, 0, 0.1, "" },
    { "flatter and brighter, as HDR is written", 15, 15, 0.4, 0.4, 0, "" },
    { "black", 15, 15, 0, 0, 0, "its picture is black" }, { "one grey", 15, 15, 0, 0.5, 0, "its picture is one colour" },
    { "noise alone", 15, 15, 0, 0.5, 0.5, "its picture is not the one that went in" }, { "upside in the light", 15, 15, -1, 1, 0, "its picture is not the one that went in" },
    { "halfway: a copy of the picture before", 14, 14.5, 1, 0, 0, "its picture is of another moment: -4.0" }, { "halfway: a copy of the picture after", 15, 14.5, 1, 0, 0, "its picture is of another moment: +4.0" },
    { "halfway: both neighbours laid over each other", 14.5, 14.5, 1, 0, 0, "its picture is a plain blend", true }, { "the same with a little noise", 14.5, 14.5, 1, 0, 0.1, "its picture is a plain blend", true },
    { "an upscaler that keeps its last picture", 14, 15, 1, 0, 0, "its picture is of another moment: -8.0" },
};
}  // namespace

LOGIC_MODULE(scene_judge)
{
    for (const Row& r : rows) for (const uint32_t larger : { 1u, 2u }) {
        const Look l = judge(drawn(kWidth * larger, kHeight * larger, r.shows, r.gain, r.lift, r.noise, r.mixed), kWidth * larger, kHeight * larger, r.due);
        CHECK_MSG(*r.wrong ? l.wrong.starts_with(r.wrong) : l.wrong.empty(), "%s (%ux): \"%s\", want \"%s\" (likeness %.3f, %.1f beside)", r.name, larger, l.wrong.c_str(), r.wrong, l.likeness, l.off);
    }
    // nothing far away looks more like a place of the film than what lies three pictures beside it: whoever looks for the movement must not find another one
    const auto alike = [](double pictures) { return judge(drawn(kWidth, kHeight, 15 + pictures), kWidth, kHeight, 15).likeness; };
    double far = -1; for (double pictures = 5; pictures * kStepPixels < kWidth / 2; pictures += 2) far = std::max(far, alike(pictures));
    CHECK_MSG(far < alike(3), "the film repeats: %.3f far away, %.3f three pictures on", far, alike(3));
    CHECK(!judge({}, 0, 0, 0).wrong.empty());
}
