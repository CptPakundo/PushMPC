// Module "cut": logic/picture/cut.h: every limit from both sides, the order of the rules, agreement not measured.
#include "logic_test.h"
#include <cmath>
#include <vector>
#include "../../logic/picture/cut.h"

LOGIC_MODULE(cut) {
    using namespace pm::cut;
    const auto below = [](float x) { return std::nextafter(x, -1.f); }, above = [](float x) { return std::nextafter(x, 256.f); };
    const struct { bool blockRule; float agreement, change; Verdict want; } rows[] = {
        { true, below(0.5f), 0, kBlockRule }, { true, 0.5f, 255, kNone }, { true, 0, 255, kBlockRule },
        { false, below(0.15f), 255, kDisagree }, { false, 0.15f, 255, kNone }, { false, 0, 8, kNone }, { false, 0, above(8), kDisagree },
        { true, NAN, 255, kBlockRule }, { false, NAN, 255, kNone } };
    for (const auto& r : rows) CHECK_EQ(Decide(kPortable, r.blockRule, r.agreement, r.change), r.want);
    const struct { int bits, size, step; bool want; } small[] = { { 8, 32, 30, false }, { 8, 32, 31, true }, { 10, 32, 122, false }, { 10, 32, 123, true }, { 8, 31, 255, false } };
    for (const auto& r : small) {
        const std::vector<uint16_t> a(1024), b(1024, uint16_t(r.step));
        CHECK_EQ(SmallPictureCut(a.data(), b.data(), r.size, r.size, r.bits), r.want);
    }
}
