// Module "hdr_curve": Veyra's HDR output curve as PushMPC wires it. Every preset the core lists (Presets) x display peaks
// {0 = Veyra's 1000 reference, 600, 1000, 1400, 4000} goes through the core's own resolve (ResolveCurve) and Veyra's CPU mirror
// hdrCurveLuminance(curve, pqCodeToNits(code / 1023)) at 9 PQ codes; one line per preset x peak, output nits, 3 decimals.
// The whole text must equal hdr_curve.ref.txt (PM_HDR_CURVE_REF overrides the path). It pins Veyra's values and our wiring
// (preset list, peak, strength, the "on" flag the pass uses); it is not an independent check of the curve.
// Needs the engine headers (the build's engine tree); without them the module says so and runs nothing.
#include "logic_test.h"
#if __has_include("veyra/engine/HdrOutputTuning.h")
#include "../../pushmpc/src/PushCoreHdrResolve.h"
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
#else
LOGIC_MODULE(hdr_curve) { std::printf("  hdr_curve: skipped: no engine tree (veyra/engine headers) in this build\n"); }
#endif
