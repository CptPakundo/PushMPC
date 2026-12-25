// Module "measure": contract check of logic/measure/robust.h + logic/auto/costs.h (synthetic data only), plus two tools:
//   logic_test --tool measure_replay <manifest>    recorded harness CSVs through the cost law
//     manifest lines: <name> <arm dir> <NR work Mpx> <role>   (role: fit | predict | sens | vfg | fgnr | other-src)
//   logic_test --tool measure_series <file>...     one value per line through the same quantile rule
#include "logic_test.h"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include "../../logic/auto/costs.h"
#include "../../logic/measure/frame_time.h"
#include "../../engine/src/StageCost.h"
#include "../../engine/include/pushmpc/pushcore_abi.h"

using namespace pm;
static bool near(double a, double b, double t) { return std::fabs(a - b) <= t; }

LOGIC_MODULE(measure) {
    // quantile rule (type 7) and median/MAD on known values
    CHECK(near(measure::quantile({1, 2, 3, 4}, 0.5), 2.5, 1e-12));
    CHECK(near(measure::quantile({1, 2, 3, 4, 5}, 0.95), 4.8, 1e-12));
    CHECK(std::isnan(measure::quantile({}, 0.5)));
    CHECK(near(measure::mad({1, 2, 3, 4, 100}), 1.4826, 1e-9));
    // robust affine fit recovers a known line through an outlier
    std::vector<double> x{1, 2, 3, 4, 5, 6}, y;
    for (double v : x) y.push_back(2.0 + 0.5 * v);
    y[3] += 50;  // one gross outlier
    auto f = measure::fitAffine(x, y);
    CHECK(f.ok && near(f.a, 2.0, 1e-9) && near(f.b, 0.5, 1e-9) && f.scaleDefined);
    // degenerate: two distinct sizes -> exact line, scale undefined; equal-x pairs skipped; one size -> no fit
    auto g = measure::fitAffine({2, 2, 8}, {3, 3.2, 9});
    CHECK(g.ok && g.distinctX == 2 && !g.scaleDefined);
    CHECK(!measure::fitAffine({5, 5}, {1, 2}).ok);
    CHECK(!measure::fitAffine({1, 2, 4}, {1, 3, 4}).scaleDefined);  // three non-collinear sizes: no scale either
    // costs: confidence tags and the residual margin
    auto law = costs::StageLaw::from({{2, 3}, {4, 4}, {8, 6}});
    CHECK(law.predict(4).confidence == costs::Confidence::Measured);
    CHECK(law.predict(6).confidence == costs::Confidence::Interpolated);
    CHECK(law.predict(10).confidence == costs::Confidence::Extrapolated);
    CHECK(std::isnan(law.predict(6).hi));  // no scored residuals -> no margin, never a default
    measure::ResidualScorer rs;
    for (double r : {-0.2, 0.1, 0.3, 0.5}) rs.add(law.predict(6).ms + r, law.predict(6).ms, false);
    rs.add(9, 1, true);  // a replicate never feeds the law margin
    CHECK(near(law.predict(6, &rs, 1.0).hi - law.predict(6).ms, 0.5, 1e-9));
    // the closed account, in any order: a part inside its stage and an overlap count once, the gap is waiting, a mark never written (its end
    // before its begin) is left out; the graph's own work apart from the host's beside it; no span, no account
    const auto closed = [](std::vector<measure::WorkSpan> w, int64_t beside = 0) { return measure::CloseAccount(w.data(), w.size(), beside); };
    const auto acc = closed({ { 60, 80, true }, { 0, 10 }, { 20, 50, true }, { 25, 30, true }, { 45, 55 }, { 40, 52, true }, { 90, 0, true } });
    CHECK(acc.busy == 10 + 35 + 20 && acc.graph == 32 + 20 && acc.span == 80);
    const auto other = closed({ { 0, 10 }, { 20, 50, true } }, 7);   // a stage timed on another device counts whole, in both
    CHECK(other.busy == 47 && other.graph == 37 && other.span == 50 && closed({}, 7).busy == 0);
    const auto none = closed({});
    CHECK(none.busy == 0 && none.graph == 0 && none.span == 0);
    // the samples waiting for their accounts: out of order in, in order out; an id that got no account and an account without work leave < 0; never
    // closed: the oldest goes out when too many wait
    measure::OpenSamples<PushCoreGpuTiming> open; std::string out;
    const auto hand = [&](const PushCoreGpuTiming& x) { out += std::to_string(x.sourceFrameId) + ":" + std::to_string(int(x.busyMs)) + "/" + std::to_string(int(x.graphBusyMs)) + " "; };
    for (uint64_t id : { 2, 1, 4, 3, 5 }) open.add(PushCoreGpuTiming{ .sourceFrameId = id, .busyMs = -1, .graphBusyMs = -1 }, hand);
    open.closed(1, { 0, 30000, 20000 }, hand); open.closed(3, { 0, 50000, 40000 }, hand); open.closed(4, {}, hand);
    for (uint64_t id = 6; id < 6 + open.kMost; ++id) open.add(PushCoreGpuTiming{ .sourceFrameId = id, .busyMs = -1, .graphBusyMs = -1 }, hand);
    CHECK(out == "1:3/2 2:-1/-1 3:5/4 4:-1/-1 5:-1/-1 ");
    // frame time: all from the account; the rest is the graph's own work minus the stages timed (< 0: not timed), never < 0; no account: not measured
    PushCoreGpuTiming t{ .colorMs = 0.5, .srMs = 2, .fgBatchMs = 3, .fg1Ms = 9, .graphMs = 60, .nrMs = -1, .videoHdrMs = 0.25, .busyMs = 7, .graphBusyMs = 5.75 };
    CHECK(measure::FrameTime(t).gpuMs == 7 && measure::FrameTime(t).restMs == 0.5);
    // the sign hold, half of it inside frame generation's batch: a cost of its own, in neither of the two; without a time of it (an older core) nothing is split
    PushCoreGpuTiming held = t; held.subtitleMs = 0.5; held.subtitleInFgMs = 0.25; const measure::FrameTimes own = measure::FrameTime(held, true), off = measure::FrameTime(held), old = measure::FrameTime(t, true);
    CHECK(own.signsMs == 0.5 && own.fgMs == 2.75 && own.restMs == 0.25 && off.signsMs < 0 && off.fgMs == 3 && off.restMs == 0.5 && old.signsMs < 0 && old.fgMs == 3 && old.restMs == 0.5);
    // what the admission decides from: the account's graph work per source frame (here of a pair over two), never the stages added up (5.75) nor all our work (7);
    // a reduced and a fast group apart from the full one; another decision, no frame generation, no account: no cost
    pushmpc::stagecost::GroupCosts costs; t.graphBusyMs = 6.5; PushCoreGpuTiming noFg = t, open1 = t; noFg.fgBatchMs = -1; open1.busyMs = open1.graphBusyMs = -1;
    for (int decision : { 0, 1, 2, 3, 5 }) costs.pushGroup(decision, 2, t, 0);
    costs.pushGroup(0, 1, noFg, 0); costs.pushGroup(1, 1, open1, 0);
    std::string got; costs.eachCost([&](auto& w) { got += std::to_string(w.count(0)) + ":" + std::to_string(w.pct(0.5, 0)).substr(0, 5) + " "; });
    CHECK(got == "1:3.250 1:3.250 1:9.000 1:1.500 1:3.250 ");
    t.graphBusyMs = 5; CHECK(measure::FrameTime(t).restMs == 0);
    t.busyMs = -1; CHECK(measure::FrameTime(t).gpuMs < 0 && measure::FrameTime(t).restMs < 0);
}

struct Arm { std::string name, dir, role; double mpx; std::vector<double> graph, fg, color, sr; };

static std::vector<double> col(const std::vector<std::vector<double>>& rows, int c) {
    std::vector<double> v;
    for (auto& r : rows) if (r[c] >= 0) v.push_back(r[c]);
    return v;
}

static bool load(Arm& a) {
    std::ifstream in(a.dir + "/gpu-timings.csv");
    if (!in) return false;
    std::string line;
    std::getline(in, line);
    std::vector<std::vector<double>> rows;
    while (std::getline(in, line)) {
        std::vector<double> r;
        std::stringstream ss(line);
        std::string cell;
        while (std::getline(ss, cell, ',')) r.push_back(std::atof(cell.c_str()));
        if (r.size() >= 6 && r[0] > 30) rows.push_back(r);  // the harness's own warm-up rule (source frames > 30)
    }
    a.color = col(rows, 1); a.sr = col(rows, 2); a.fg = col(rows, 3); a.graph = col(rows, 5);
    return !a.graph.empty();
}

LOGIC_TOOL(measure_replay) {
    if (argc < 1) { std::printf("usage: logic_test --tool measure_replay <manifest>\n"); return 2; }
    const char* manifest = argv[0];
    std::ifstream in(manifest);
    std::vector<Arm> arms;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        Arm a;
        std::stringstream ss(line);
        ss >> a.name >> a.dir >> a.mpx >> a.role;
        if (!load(a)) { std::printf("cannot read %s\n", a.dir.c_str()); return 2; }
        arms.push_back(a);
    }
    using measure::quantile;
    std::printf("ARM name role Mpx n graph_p50 graph_p95 graph_p99 fg_p50 fg_p95 color_p50 sr_p50\n");
    for (auto& a : arms)
        std::printf("ARM %s %s %.3f %zu %.3f %.3f %.3f %.3f %.3f %.3f %.3f\n", a.name.c_str(), a.role.c_str(), a.mpx,
                    a.graph.size(), quantile(a.graph, .5), quantile(a.graph, .95), quantile(a.graph, .99),
                    quantile(a.fg, .5), quantile(a.fg, .95), quantile(a.color, .5), quantile(a.sr, .5));
    for (double q : {0.5, 0.95}) {
        std::vector<costs::Sample> fitS;
        for (auto& a : arms) if (a.role == "fit") fitS.push_back({a.mpx, quantile(a.graph, q)});
        auto law = costs::StageLaw::from(fitS);
        std::printf("LAW q%.2f a %.3f b %.4f distinct %d scale %s\n", q, law.fit.a, law.fit.b, law.fit.distinctX,
                    law.fit.scaleDefined ? std::to_string(law.fit.residualScale).c_str() : "undefined");
        // leave-one-fit-arm-out (secondary check)
        for (size_t k = 0; k < fitS.size(); ++k) {
            std::vector<costs::Sample> s;
            for (size_t j = 0; j < fitS.size(); ++j) if (j != k) s.push_back(fitS[j]);
            auto l = costs::StageLaw::from(s);
            auto e = l.predict(fitS[k].workMpx);
            std::printf("LOO q%.2f %.3fMpx measured %.3f predicted %.3f err %+.3f %s\n", q, fitS[k].workMpx, fitS[k].ms,
                        e.ms, fitS[k].ms - e.ms, costs::name(e.confidence));
        }
        // cross-session prediction of every non-fit arm (NR part = graph minus the FG bracket for FG arms)
        for (auto& a : arms) {
            if (a.role == "fit") continue;
            auto e = law.predict(a.mpx);
            double m = quantile(a.graph, q);
            double fgq = a.fg.empty() ? 0 : quantile(a.fg, q);
            std::printf("XS q%.2f %s %s %.3fMpx graph %.3f fg %.3f | NR law %.3f (%s) + fg = %.3f | err(graph - law - fg) %+.3f\n",
                        q, a.name.c_str(), a.role.c_str(), a.mpx, m, fgq, e.ms, costs::name(e.confidence), e.ms + fgq,
                        m - e.ms - fgq);
        }
    }
    return 0;
}

// series mode: one value per line (e.g. OS-counter busy ms per source frame per 250 ms interval) -> the same quantile rule.
LOGIC_TOOL(measure_series) {
    if (argc < 1) { std::printf("usage: logic_test --tool measure_series <file>...\n"); return 2; }
    const int n = argc;
    char** files = argv;
    for (int i = 0; i < n; ++i) {
        std::ifstream in(files[i]);
        std::vector<double> v;
        for (double x; in >> x;) v.push_back(x);
        if (v.empty()) { std::printf("cannot read %s\n", files[i]); return 2; }
        std::printf("SERIES %s n %zu p50 %.3f p95 %.3f mad %.3f\n", files[i], v.size(), measure::quantile(v, .5),
                    measure::quantile(v, .95), measure::mad(v));
    }
    return 0;
}
