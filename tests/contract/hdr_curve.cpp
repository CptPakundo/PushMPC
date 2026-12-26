// Module "hdr_curve": Veyra's HDR output curve as PushMPC wires it. Every preset the core lists (Presets) x display peaks
// {0 = Veyra's 1000 reference, 600, 1000, 1400, 4000} goes through the core's own resolve (ResolveCurve) and Veyra's CPU mirror
// hdrCurveLuminance(curve, pqCodeToNits(code / 1023)) at 9 PQ codes; one line per preset x peak, output nits, 3 decimals.
// The whole text must equal hdr_curve.ref.txt (PM_HDR_CURVE_REF overrides the path). It pins Veyra's values and our wiring
// (preset list, peak, strength, the "on" flag the pass uses); it is not an independent check of the curve.
// Needs the engine headers: the contract build requires the engine tree (CMakeLists.txt), so this module never skips.
#include "logic_test.h"
#include "../../engine/src/PushCoreHdrResolve.h"
#include <array>
#include <cmath>
#include <cstdio>

LOGIC_MODULE(hdr_curve) {
    namespace ve = veyra::engine;
    char ids[512];
    CHECK(pushmpc::hdrcurve::Presets(ids, sizeof ids) <= sizeof ids);
    std::string text, list = ids;
    for (size_t at = 0; at <= list.size();) {
        const size_t end = std::min(list.find(',', at), list.size());
        const std::string id = list.substr(at, end - at);
        at = end + 1;
        for (unsigned peak : {0u, 600u, 1000u, 1400u, 4000u}) {
            const auto r = pushmpc::hdrcurve::ResolveCurve(id.c_str(), peak);
            char row[256];
            int n = std::snprintf(row, sizeof row, "%s peak %u on %d:", id.c_str(), peak, int(r.k.on));
            for (int code : {0, 64, 256, 384, 512, 640, 768, 896, 1023})
                n += std::snprintf(row + n, sizeof row - n, " %.3f", ve::hdrCurveLuminance(r.curve, ve::pqCodeToNits(code / 1023.0)));
            text += std::string(row) + "\n";
        }
    }
    CHECK(!pushmpc::hdrcurve::ResolveCurve("noSuchPreset", 0).known);
    logic_test::Golden(lt_counts_, text, __FILE__, "hdr_curve", "PM_HDR_CURVE_REF", __LINE__);
}

// PushMPC's SDR to HDR curve: the numbers per boost and screen (typed from the filter's formulas before they moved here), and the bright-scene limiter
LOGIC_MODULE(sdr_curve) {
    using namespace pm::hdr;
    const struct { float times, peak, full, white, gain, average; } rows[] = {
        { 5, 0, 0, 203, 1.9557f, 300 }, { 5, 200, 0, 135, 1.2222f, 150 }, { 3.2f, 300, 250, 135, 1.2222f, 150 }, { 2, 300, 0, 135, 1, 150 }, { 1, 1000, 250, 203, 0, 150 },
        { 5, 1000, 250, 203, 3.9261f, 150 }, { 3.2f, 1000, 0, 203, 2.2f, 500 }, { 5, 1500, 0, 203, 4, 750 }, { 5, 4000, 0, 203, 4, 750 } };
    for (const auto& r : rows) {
        const SdrCurve c = SdrCurveFor(r.times, r.peak, r.full, false);
        CHECK_MSG(std::fabs(c.white - r.white) < 0.01f && std::fabs(c.gain - r.gain) < 0.0002f && std::fabs(c.average - r.average) < 0.01f && c.gamma == 2.2f,
                  "boost %.1f peak %.0f full %.0f: white %.2f gain %.4f average %.2f", r.times, r.peak, r.full, c.white, c.gain, c.average);
    }
    CHECK(SdrCurveFor(1, 0, 0, true).gamma == 2.4f);
    const SdrCurve c = SdrCurveFor(5, 0, 0, false);   // gain 1.9557, average 300
    const auto sums = [](double extra, double light, double signal) { return std::array<uint32_t, 4>{ uint32_t(extra * 102400), uint32_t(light * 102400), uint32_t(signal * 102400), 100 }; };
    CurveLimiter l;
    CHECK(l.Gain(c) == c.gain);                                                                              // nothing measured: the curve's own gain
    l.Take(sums(0.5, 1.0, 0.6).data(), 1.0, 0, c); CHECK(std::fabs(l.Gain(c) - 0.9557f) < 0.001f);               // the first frame: at once
    l.Take(sums(0.5, 0.0, 0.6).data(), 1.1, 0, c); CHECK(std::fabs(l.Gain(c) - 1.0202f) < 0.001f);               // up: slowly (1.5 s)
    l.Take(sums(0.5, 1.4, 0.6).data(), 1.2, 0, c); CHECK(l.Gain(c) < 0.6f && l.Gain(c) > 0.4f);                  // down: fast (0.15 s)
    l.Take(sums(0.5, 0.0, 0.6).data(), 1.3, 1, c); CHECK(std::fabs(l.Gain(c) - c.gain) < 0.001f);                // a cut the guard counted
    l.Take(sums(0.5, 1.0, 0.9).data(), 1.4, 1, c); CHECK(std::fabs(l.Gain(c) - 0.9557f) < 0.001f);               // a jump of the signal
    const std::array<uint32_t, 4> none{}; l.Take(none.data(), 1.5, 9, c); CHECK(std::fabs(l.Gain(c) - 0.9557f) < 0.001f);
    l.Restart(); CHECK(l.Gain(c) == c.gain);
}
