// win_anime_route_test: Auto's anime upscaler decisions of the Kodi add-on (routes/kodi/src/engine/win_anime_route.h), CPU
// only, no Kodi, no FFmpeg, no GPU. The decisions for given inputs (the Windows plan, the SR method rules, the step down, the
// pushcore gate's switch hold) are the kodi rows of tests/data/route_output.txt; here: those rows' rules
// and the property checks. The late film's rule (logic/auto/step/film.h) is in tests/contract, module step_cap. The model pick and the switch's hold rule are logic/auto/anime_switch.h's: tests/contract/anime_switch.cpp.
#include "win_anime_route.h"
#include "../../logic/auto/anime_sr.h"
#include "../../logic/auto/policy_set.h"
#include "../row_table.h"
#include <cmath>
#include <cstdio>
#include <algorithm>
#include <string>

static int g_fail = 0, g_checks = 0;
#define CHECK(c) do { ++g_checks; if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

using namespace pushmpc::content;
static const pm::policy::Layer& kVisuals = pm::policy::OrderOf("visuals").policy;

static void StepDown()
{
    {   // the step down (fixed answers: the kodi/stepdown rows): a variant steps down like its base; every step down is
        // cheaper at the same scale and allowed at this size by the preset's ranks
        CHECK(pm::AnimeSrStepDown(kVisuals, 1, 1920, 1080, 3840, 2160, 24.0, 1.0, nullptr) == pm::AnimeSrStepDown(kVisuals, 0, 1920, 1080, 3840, 2160, 24.0, 1.0, nullptr));
        const std::vector<int> allowed = pm::AnimeSrRanksOf(kVisuals, 1080).models;
        for (int m = 0; m < pm::kAnimeSrModels; ++m) {
            const int d = pm::AnimeSrStepDown(kVisuals, m, 1920, 1080, 3840, 2160, 24.0, 1.0, nullptr);
            const int b = pm::AnimeSrModel(m).variantOf >= 0 ? pm::AnimeSrModel(m).variantOf : m;
            CHECK(d == -1 || (pm::AnimeSrMsPerMpx(d) < pm::AnimeSrMsPerMpx(b) && pm::AnimeSrModel(d).scale == pm::AnimeSrModel(b).scale && std::count(allowed.begin(), allowed.end(), d)));
        }
    }
}

// the names the kodi rows use
static const rows::Names kNames = {{"before_vsr", kAnimeSrBeforeDriverVsr ? 1.0 : 0.0}};

// the kodi rows of tests/data/route_output.txt (grammar in its head): rule + input -> the output text
static std::string KodiRow(rows::Row& r)
{
    rows::Cells& in = r.in;
    std::string out;
    auto put = [&out](const std::string& x) { out += (out.empty() ? "" : " ") + x; };
    auto b = [](bool v) { return std::string(v ? "1" : "0"); };
    auto size = [&in](int& w, int& h) { char x = 0; in >> w >> x >> h; };
    auto has = [](const std::string& s, char c) { return s.find(c) != std::string::npos; };
    auto cls = [](char c) { return int(c == 'D' ? kDrawn : c == 'L' ? kLive : c == 'G' ? kGame : kUnknown); };
    auto name = [](const std::string& m) { return m.empty() ? std::string("-") : m; };
    if (r.rule == "vsr") { int screen = 0; in >> screen; for (int w; in.Next(w);) put(b(pmk::KodiVsrSuitable(w, screen))); return out; }
    if (r.rule == "plan") {
        pmk::WinAnimeIn x; std::string dar, model, flags;
        size(x.srcW, x.srcH); size(x.screenW, x.screenH); in >> dar >> model >> flags;
        const size_t c = dar.find(':');
        x.dar = c == std::string::npos ? std::stod(dar) : std::stod(dar.substr(0, c)) / std::stod(dar.substr(c + 1));
        x.autoModel = model == "-" ? "" : model;
        x.pushcore = has(flags, 'p'); x.pushcoreSr = has(flags, 's'); x.upscaleSet = has(flags, 'u');
        const pmk::WinAnimePlan p = pmk::PlanWindowsAnime(x);
        put(p.route == pmk::WinUpscale::PushcoreSr ? "pushcore" : "kodi"); put(std::to_string(p.outW) + "x" + std::to_string(p.outH));
        put(b(p.vsr)); put(p.autoModel.empty() ? "-" : p.autoModel);
        return out;
    }
    if (r.rule == "sr") { int sr = 0; in >> sr; for (unsigned m; in.Next(m);) put(b(pmk::PushcoreSrDriverVsr(sr != 0, m))); return out; }
    if (r.rule == "allowed") { int sr = 0; unsigned m = 0; in >> sr >> m; for (unsigned h; in.Next(h);) put(b(pmk::PushcoreAnimeAllowed(sr != 0, m, h))); return out; }
    if (r.rule == "stepdown") {
        int m = 0, sw = 0, sh = 0, ow = 0, oh = 0; double fps = 0;
        in >> m; size(sw, sh); size(ow, oh); in >> fps;
        put(std::to_string(pm::AnimeSrStepDown(kVisuals, m, sw, sh, ow, oh, fps, 1.0, nullptr)));
        return out;
    }
    if (r.rule == "transfer") {
        std::string feed; in >> feed;
        for (int tc; in.Next(tc);) put(b(AutoAnimeSrTakesTransfer(feed == "proxy" ? AnimeSrFeed::PushcoreProxy : AnimeSrFeed::CodedPlanes, tc)));
        return out;
    }
    if (r.rule == "override") { for (std::string t; in.Next(t);) put(std::to_string(pmk::KodiDrawnOverride(t == "null" ? nullptr : t == "empty" ? "" : t.c_str()))); return out; }
    if (r.rule == "switch") {   // one AnimeAutoSwitch armed with the first column's model
        std::string model; in >> model;
        pmk::AnimeAutoSwitch s; s.Arm(model);
        for (std::string op; in.Next(op);) {
            const std::string w = op.substr(0, op.find(':')), v = op.substr(std::min(op.size(), w.size() + 1));
            if (w == "pause") s.Pause(); else if (w == "resume") s.Resume(); else if (w == "stop") s.Stop();
            else if (w == "commit") s.Commit(in.Lead(v));
            else if (w == "step") s.StepDown(v.substr(v.find(':') + 1), in.Lead(v));
            else if (w == "armed") put(b(s.Armed())); else if (w == "paused") put(b(s.Paused())); else if (w == "running") put(name(s.Running()));
            else if (op[0] >= 'A' && op[0] <= 'Z') put(s.Update(cls(op[0]), has(op, 'c'), in.Lead(op.substr(1))) ? "1:" + name(s.Next()) : "0");
            else return "no op '" + op + "'";
        }
        return out;
    }
    if (r.rule != "gate") return "no rule '" + r.rule + "'";
    std::string model, running; int up = 0, drawn = 0, ovr = -1;
    in >> model >> up >> drawn >> ovr;
    pmk::AnimeAutoSwitch sw;
    if (model != "-") sw.Arm(model);
    pmk::PushcoreContentGate g;
    g.SetDrawn(drawn != 0, ovr);
    for (std::string op; in.Next(op);) {
        if (op == "a") { put(b(sw.Armed())); continue; }
        if (op[0] == '?') { put(b(g.WantDrawn(cls(op[1]), has(op, 'c')))); continue; }
        const double t = in.Lead(op.substr(1));
        const bool ok = !has(op, '!');
        const pmk::PushcoreContentGate::Ask a = g.Update(cls(op[0]), has(op, 'c'), t, sw, up != 0, running);
        if (a.update) { g.Done(a, ok, t, sw); if (ok) running = a.model; }
        std::string s = a.update ? "u" : "-";
        if (a.update) s += std::string(a.switched ? "s" : "") + (a.cg ? "c" : "") + (a.drawnChanged ? "d" : "") + (a.drawn ? "D" : "") + ":" + (a.model.empty() ? "-" : a.model);
        put(s + "/" + b(g.Drawn()));
    }
    return out;
}

int main()
{
    StepDown();
    const int rowsFailed = rows::Check(rows::Table("route_output.txt"), "kodi/", KodiRow, kNames);
    std::printf(g_fail ? "win_anime_route_test: %d of %d check(s) failed\n" : "win_anime_route_test: all %d checks passed\n", g_fail ? g_fail : g_checks, g_checks);
    return g_fail || rowsFailed ? 1 : 0;
}
