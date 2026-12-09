// Module "cut": logic/picture/cut.h against the rule as it stood in gpu_backend.h before it moved (Before, verbatim), on a grid that
// puts every input on, one float below and one float above every limit; then the same grid must notice each live limit moved by one float.
#include "logic_test.h"
#include <cmath>
#include <limits>
#include <vector>
#include "../../logic/picture/cut.h"

namespace {
using namespace pm::cut;

int Before(const Facts& st) {
    const float maxAgreement = 0.15f, minChange = 8.0f, minUnexplained = 0.0f, vetoAgreement = 0.50f, vetoMoving = 0.0f;
    const bool coherent = st.agreement >= vetoAgreement && st.moving >= vetoMoving;
    if (st.blockRule && !coherent) return 1;
    if (st.agreement < maxAgreement && st.change > minChange && std::max(st.unexplainedF, st.unexplainedB) >= minUnexplained) return 2;
    return 0;
}

std::vector<float> Around(std::initializer_list<float> limits) {
    const float inf = std::numeric_limits<float>::infinity();
    std::vector<float> v{ 0.f, 1.f, 255.f, std::numeric_limits<float>::quiet_NaN() };
    for (float x : limits) for (float y : { std::nextafter(x, -inf), x, std::nextafter(x, inf) }) v.push_back(y);
    return v;
}

struct Diff { int pairs = 0, differ = 0, verdicts[3] = {}; };
Diff Compare(const Limits& l) {
    Diff d;
    const auto agree = Around({ 0.15f, 0.50f }), change = Around({ 8.0f }), share = Around({ 0.0f });
    for (bool rule : { false, true }) for (float a : agree) for (float m : share) for (float c : change) for (float uf : share) for (float ub : share) {
        const Facts f{ rule, a, m, c, uf, ub };
        const int got = Decide(l, f);
        ++d.pairs; ++d.verdicts[got]; d.differ += got != Before(f);
    }
    return d;
}
}  // namespace

LOGIC_MODULE(cut) {
    const Diff same = Compare(kPortable);
    CHECK_EQ(same.differ, 0);
    CHECK(same.verdicts[0] && same.verdicts[1] && same.verdicts[2]);
    for (float Limits::* limit : { &Limits::vetoAgreement, &Limits::vetoMoving, &Limits::maxAgreement, &Limits::minChange, &Limits::minUnexplained }) {
        Limits moved = kPortable;
        moved.*limit = std::nextafter(moved.*limit, 1000.f);
        CHECK(Compare(moved).differ > 0);
    }
    std::printf("cut: %d pairs, %d differ; verdicts %d / %d / %d\n", same.pairs, same.differ, same.verdicts[0], same.verdicts[1], same.verdicts[2]);
}
