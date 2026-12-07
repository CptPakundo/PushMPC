// Module "osd": contract check of the on-screen status text, change line, layout and graph data model
// (filter/src/PushMpcOsdText.h, PushMpcOsdGraph.h) and of Auto's one decision record (AutoWhyOf). Pure code: no filter, no GPU.
// Moved out of filter/tools/auto_test.cpp (OSD-M2); each row keeps its label.
#include "logic_test.h"
#include "../../filter/src/PushMpcAuto.h"
#include "../../filter/src/PushMpcOsdSources.h"   // + PushMpcOsdText.h
#include "../../filter/src/PushMpcOsdGraph.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <format>
#include <string>
#include <vector>

using namespace pm;

namespace {
std::string Utf8(const std::wstring& w) { std::string o; for (wchar_t c : w) o += c < 128 ? char(c) : '?'; return o; }
}

LOGIC_MODULE(osd)
{
    auto check = [&](bool ok, const auto& what, const std::wstring& got) { logic_test::Report(lt_counts_, ok, Utf8(std::wstring(what)).c_str(), __FILE__, __LINE__, ok ? std::string() : Utf8(got)); };
    auto one = [](wchar_t) { return 1.0; };
    const double wide = 1e9;
    Gpu nv;   // RTX 50 (default)
    Gpu amd; amd.family = kRdna4; amd.name = L"Radeon";
    auto fgOnly = [](FgMethod m, int mult, int q, const wchar_t* ver) { OsdState s; s.fg = true; s.fgMethod = m; s.multiplier = mult; s.fgQuality = q; s.fgVersion = ver; return s; };
    struct FgRow { FgMethod m; int q; const Gpu* g; const wchar_t* ver; const wchar_t* want; };
    const FgRow fgRows[] = {
        { FgMethod::Dlssg, 0, &nv, L"310.2.1", L"3x DLSS Frame Generation 310.2.1 \u00B7 240 fps" },
        { FgMethod::Dlssg, kDlssgLiteQ, &nv, L"310.2.1", L"3x DLSS Frame Generation 310.2.1 FG Lite \u00B7 240 fps" },
        { FgMethod::Vfg, 2, &nv, L"TensorRT", L"3x NVIDIA Frame Generation (VFG) TensorRT High \u00B7 240 fps" },
        { FgMethod::Vfg, 1, &amd, L"", L"3x DirectML VFG (Experimental) Medium \u00B7 240 fps" },
        { FgMethod::PushFlow, 2, &nv, L"", L"3x PushFlow Quality \u00B7 240 fps" },
        { FgMethod::Fsr, 0, &nv, L"3.1.4", L"3x AMD FSR Frame Generation 3.1.4 \u00B7 240 fps" },
        { FgMethod::AmdFrc, 0, &amd, L"", L"3x AMD Fluid Motion \u00B7 240 fps" },
        { FgMethod::Nvof, 0, &nv, L"", L"3x NVIDIA Optical Flow FG \u00B7 240 fps" },
        { FgMethod::XeFg, 0, &nv, L"2.1.0", L"3x Intel XeSS Frame Generation 2.1.0 \u00B7 240 fps" },
        { FgMethod::Vpl, 0, &nv, L"", L"3x Intel VPL Frame Interpolation \u00B7 240 fps" },
        { FgMethod::HelixFg, 0, &nv, L"", L"3x HelixSR Frame Generation \u00B7 240 fps" },
    };
    for (const auto& r : fgRows) {
        const std::wstring t = FitOsdLine(OsdRunSegments(fgOnly(r.m, 3, r.q, r.ver), *r.g, 240.0), one, wide);
        check(t == r.want, L"P814 frame generation: full name + version + quality", t);
    }
    auto srOnly = [](Upscaler u, int lvl, int model, const wchar_t* ver) { OsdState s; s.sr = true; s.srMethod = u; s.srLevel = lvl; s.animeModel = model; s.srVersion = ver; return s; };
    struct SrRow { Upscaler u; int lvl, model; const wchar_t* ver; const wchar_t* want; };
    const SrRow srRows[] = {
        { Upscaler::Rtx, 4, -1, L"1.5.2", L"RTX Video Super Resolution 1.5.2 level 4 \u00B7 60 fps" },
        { Upscaler::Rtx, 3, -1, L"", L"RTX Video Super Resolution level 3 \u00B7 60 fps" },
        { Upscaler::Fsr, 0, -1, L"1.0", L"AMD FSR 1.0 \u00B7 60 fps" },
        { Upscaler::Nis, 0, -1, L"", L"NVIDIA Image Scaling \u00B7 60 fps" },
        { Upscaler::Xess, 0, -1, L"2, 1, 0, 0", L"Intel XeSS Super Resolution 2.1.0.0 \u00B7 60 fps" },
        { Upscaler::IntelVsr, 0, -1, L"", L"Intel Video Super Resolution \u00B7 60 fps" },
        { Upscaler::Anime, 0, 3, L"pmml 1", L"ArtCNN C4F32 pmml 1 \u00B7 60 fps" },
    };
    for (const auto& r : srRows) {
        const std::wstring t = FitOsdLine(OsdRunSegments(srOnly(r.u, r.lvl, r.model, r.ver), nv, 60.0), one, wide);
        check(t == r.want, L"P814 upscaler: full name + version (+ RTX VSR level, never as a version)", t);
    }
    OsdState full = fgOnly(FgMethod::Dlssg, 3, 0, L"310.2.1"); full.sr = true; full.srMethod = Upscaler::Rtx; full.srLevel = 4; full.srVersion = L"1.5.2";
    full.hdr = true; full.vrr = true; full.battery = true;
    const std::wstring fl = FitOsdLine(OsdRunSegments(full, nv, 240.0), one, wide);
    check(fl == L"3x DLSS Frame Generation 310.2.1 \u00B7 RTX Video Super Resolution 1.5.2 level 4 \u00B7 240 fps \u00B7 SDR\u2192HDR \u00B7 VRR \u00B7 battery"
          && int(fl.size()) <= kOsdLineChars && OsdGlyphsOk(fl), L"P814 everything on: one line under the cap, atlas glyphs only", fl);
    // width guard: versions from the end first, then whole segments, never a cut name
    const std::wstring g1 = FitOsdLine(OsdRunSegments(full, nv, 240.0), one, double(fl.size() - 1));
    check(g1 == L"3x DLSS Frame Generation 310.2.1 \u00B7 RTX Video Super Resolution level 4 \u00B7 240 fps \u00B7 SDR\u2192HDR \u00B7 VRR \u00B7 battery", L"P814 width guard: the last version goes first", g1);
    const std::wstring g2 = FitOsdLine(OsdRunSegments(full, nv, 240.0), one, double(g1.size() - 1));
    check(g2 == L"3x DLSS Frame Generation \u00B7 RTX Video Super Resolution level 4 \u00B7 240 fps \u00B7 SDR\u2192HDR \u00B7 VRR \u00B7 battery", L"P814 width guard: then the earlier version", g2);
    const std::wstring g3 = FitOsdLine(OsdRunSegments(full, nv, 240.0), one, double(g2.size() - 1));
    check(g3 == L"3x DLSS Frame Generation \u00B7 RTX Video Super Resolution level 4 \u00B7 240 fps \u00B7 SDR\u2192HDR \u00B7 VRR", L"P814 width guard: then whole segments from the end", g3);
    const std::wstring g4 = FitOsdLine(OsdRunSegments(full, nv, 240.0), one, 30.0);
    check(g4 == L"3x DLSS Frame Generation", L"P814 width guard: narrow: the first name whole", g4);
    const std::wstring g5 = FitOsdLine(OsdRunSegments(full, nv, 240.0), one, wide, 40);
    check(g5 == L"3x DLSS Frame Generation", L"P814 width guard: the character cap uses the same order", g5);
    // off path, line 2
    const std::wstring off1 = FitOsdLine(OsdOffSegments(false, L""), one, wide);
    check(off1 == L"PushMPC \u00B7 off", L"P814 off (disabled): unchanged", off1);
    const std::wstring off2 = FitOsdLine(OsdOffSegments(true, L"the source is not supported: 4:4:4 \u2026 10-bit"), one, 40.0);
    check(off2 == L"PushMPC \u00B7 off: the source is not..." && OsdGlyphsOk(off2), L"P814 off (reason): shortened at a word, ASCII only", off2);
    OsdVersions ver; ver.pushmpc = L"1.0.0"; ver.engine = L"Veyra 2.2.4 with PushMPC changes"; ver.driver = L"591.44"; ver.driverVendor = L"NVIDIA";
    const std::wstring l2 = FitOsdLine(OsdVersionSegments(ver), one, wide);
    check(l2 == L"PushMPC 1.0.0 \u00B7 Veyra 2.2.4 \u00B7 NVIDIA driver 591.44", L"P814 line 2: PushMPC, the engine (suffix dropped), the driver", l2);
    OsdVersions v2; v2.pushmpc = L"1.0.0"; v2.engine = L"PushFPS 4.5.9"; v2.engineCore = L"pc-17";
    const std::wstring l2b = FitOsdLine(OsdVersionSegments(v2), one, wide);
    check(l2b == L"PushMPC 1.0.0 \u00B7 PushFPS 4.5.9 \u00B7 core pc-17", L"P814 line 2: an older core's PushFPS name, the engine's own string", l2b);
    OsdVersions v3; v3.pushmpc = L"1.0.0";
    const std::wstring l2c = FitOsdLine(OsdVersionSegments(v3), one, wide);
    check(l2c == L"PushMPC 1.0.0", L"P814 line 2: engine and driver unknown: nothing made up", l2c);
    const std::wstring l2d = FitOsdLine(OsdVersionSegments(ver), one, 30.0);
    check(l2d == L"PushMPC \u00B7 Veyra", L"P814 line 2 width guard: versions from the end, then segments", l2d);
    // the change line: only what changed, "was \u2192 now", plus the plain reason
    const OsdState d3 = fgOnly(FgMethod::Dlssg, 3, 0, L"310.2.1");
    OsdState d2 = d3; d2.multiplier = 2;
    OsdState a = d3; a.sr = true; a.srMethod = Upscaler::Rtx; a.srLevel = 4; OsdState b = d2; b.sr = true; b.srMethod = Upscaler::Rtx; b.srLevel = 3;
    const std::wstring c1 = FitOsdLine(OsdChangeSegments(a, b, nv, OsdWhy::GpuOver), one, wide);
    check(c1 == L"3x \u2192 2x DLSS Frame Generation \u00B7 RTX Video Super Resolution level 4 \u2192 3 \u00B7 why: the GPU could not keep up", L"P814 change: multiplier and VSR level, the reason", c1);
    const OsdState pf = fgOnly(FgMethod::PushFlow, 3, 2, L"");
    const std::wstring c2 = FitOsdLine(OsdChangeSegments(pf, d3, nv, OsdWhy::Setting), one, wide);
    check(c2 == L"3x PushFlow Quality \u2192 3x DLSS Frame Generation \u00B7 why: you changed a setting", L"P814 change: method switch, full names on both sides", c2);
    OsdState pfb = pf; pfb.fgQuality = 1;
    const std::wstring c3 = FitOsdLine(OsdChangeSegments(pf, pfb, nv, OsdWhy::GpuCost), one, wide);
    check(c3 == L"3x PushFlow Quality \u2192 Balanced \u00B7 why: the GPU's measured load changed", L"P814 change: quality only", c3);
    OsdState none; OsdState an = none; an.sr = true; an.srMethod = Upscaler::Anime; an.animeModel = 0; an.hdr = true;
    const std::wstring c4 = FitOsdLine(OsdChangeSegments(none, an, nv, OsdWhy::Content, L"hand-drawn animation"), one, wide);
    check(c4 == L"upscaling off \u2192 ArtCNN C4F16 \u00B7 SDR\u2192HDR off \u2192 on \u00B7 why: the picture was measured: hand-drawn animation", L"P814 change: upscaler on, SDR to HDR on (P814b: the measurement's finding)", c4);
    const std::wstring c5 = FitOsdLine(OsdChangeSegments(d3, OsdState{}, nv, OsdWhy::Display), one, wide);
    check(c5 == L"3x DLSS Frame Generation \u2192 frame generation off \u00B7 why: the display changed", L"P814 change: frame generation off", c5);
    OsdState v1 = d3; v1.fgVersion = L"other";
    check(OsdChangeSegments(d3, v1, nv, OsdWhy::GpuRoom).empty(), L"P814 change: nothing shown changed (a version only): no change line", L"(empty)");
    struct WhyRow { OsdWhy w; const wchar_t* want; };
    const WhyRow whys[] = { { OsdWhy::Setting, L"you changed a setting" }, { OsdWhy::Display, L"the display changed" }, { OsdWhy::SourceRate, L"the video's frame rate changed" },
                            { OsdWhy::GpuOver, L"the GPU could not keep up" }, { OsdWhy::GpuRoom, L"the GPU has room for more" }, { OsdWhy::GpuCost, L"the GPU's measured load changed" },
                            { OsdWhy::Content, L"the picture was measured" }, { OsdWhy::HeldArmed, L"repeated frames found in the video" },
                            { OsdWhy::HeldDisarmed, L"no more repeated frames in the video" }, { OsdWhy::HeldGrew, L"handling repeated frames costs more now" },
                            { OsdWhy::Open, L"a new video started" },
                            // P814b: the paths split out (delivery check, playback speed, battery / mains, VRR)
                            { OsdWhy::DeliveryCheck, L"frames were not delivered in time" }, { OsdWhy::PlaybackRate, L"the playback speed changed" },
                            { OsdWhy::Battery, L"switched to battery" }, { OsdWhy::Mains, L"back on mains power" }, { OsdWhy::Vrr, L"variable refresh (VRR) changed" },
                            { OsdWhy::DeliveryOk, L"frames are delivered in time again" } };
    for (const auto& r : whys) {
        const std::wstring t = FitOsdLine(OsdChangeSegments(d3, d2, nv, r.w), one, wide);
        check(t == std::wstring(L"3x \u2192 2x DLSS Frame Generation \u00B7 why: ") + r.want && OsdGlyphsOk(t), L"P814 change reason: plain words, one per path", t);
    }
    check(OsdVer(L"  3, 10, 2, 1 ") == L"3.10.2.1" && OsdVer(L"5\u00E9.1") == L"5.1" && OsdVer(std::wstring(40, L'9')).empty()
          && OsdVer(L"31.0.15.5222-hotfix-build-777") == L"31.0.15.5222-hotfix",
          L"P814 version text: ASCII, trimmed, dotted, capped at a separator (never a cut number)", OsdVer(L"  3, 10, 2, 1 "));
    const std::wstring offc = FitOsdLine(OsdOffSegments(true, L"3840x2160, 60 fps is not supported"), one, wide);
    check(offc == L"PushMPC \u00B7 off: 3840x2160, 60 fps is not supported", L"P814 off reason: commas stay (dotting is for versions only)", offc);
    const OsdState dl = fgOnly(FgMethod::Dlssg, 3, kDlssgLiteQ, L"");
    const std::wstring q1 = FitOsdLine(OsdChangeSegments(d3, dl, nv, OsdWhy::GpuOver), one, wide);
    check(q1 == L"3x DLSS Frame Generation \u2192 3x DLSS Frame Generation FG Lite \u00B7 why: the GPU could not keep up", L"P814 change: FG Lite on (an empty quality name: full form)", q1);
    const std::wstring q2 = FitOsdLine(OsdChangeSegments(dl, d3, nv, OsdWhy::GpuRoom), one, wide);
    check(q2 == L"3x DLSS Frame Generation FG Lite \u2192 3x DLSS Frame Generation \u00B7 why: the GPU has room for more", L"P814 change: FG Lite off", q2);
    const OsdState fs1 = fgOnly(FgMethod::Fsr, 2, 1, L""), fs2 = fgOnly(FgMethod::Fsr, 2, 2, L"");
    check(OsdChangeSegments(fs1, fs2, nv, OsdWhy::GpuCost).empty(), L"P814 change: a quality number the method does not show: no change line", L"(empty)");
    OsdState big = fgOnly(FgMethod::PushFlow, 4, 2, L""); big.sr = true; big.srMethod = Upscaler::Rtx; big.srLevel = 4;
    OsdState big2 = d2; big2.sr = true; big2.srMethod = Upscaler::Anime; big2.animeModel = 3; big2.hdr = true;
    const std::wstring cw = FitOsdLine(OsdChangeSegments(big, big2, nv, OsdWhy::Content), one, 90.0);
    check(cw.size() <= 90 && cw.ends_with(L"why: the picture was measured") && cw.starts_with(L"4x PushFlow Quality \u2192 2x DLSS"),
          L"P814 change width guard: parts dropped from the end, the why always kept", cw);
    const auto an2 = FitOsdLine(OsdAutoNowSegments({ L"", L"measuring the GPU cost of 3x", L"anime check: 0.92, anime", L"third" }), one, wide);
    check(an2 == L"Auto now: measuring the GPU cost of 3x \u00B7 anime check: 0.92, anime", L"P814 Auto now line: at most two phrases, empty ones skipped", an2);
    const auto ls = FitOsdLines({ OsdRunSegments(d3, nv, 240.0), {}, OsdVersionSegments(ver), OsdChangeSegments(d3, d2, nv, OsdWhy::GpuOver) }, one, wide);
    check(ls.size() == 3 && ls[1] == l2 && ls[2] == L"3x \u2192 2x DLSS Frame Generation \u00B7 why: the GPU could not keep up", L"P814 lines: in order, an empty line skipped", ls.empty() ? L"" : ls[0]);
    OsdLinesIn li; li.run = OsdRunSegments(d3, nv, 240.0); li.versions = OsdVersionSegments(ver); li.autoNow = OsdAutoNowSegments({ L"steady, nothing to check" });
    li.facts = { { L"1920x1080 23.976 fps", L"", L"" } }; li.stats = { { { L"frame time", L"", L"" } } };
    const size_t nb = FitOsdLines(OsdLinesFor(OsdDetail::Basic, li), one, wide).size(), nd = FitOsdLines(OsdLinesFor(OsdDetail::Detailed, li), one, wide).size(),
                 ns = FitOsdLines(OsdLinesFor(OsdDetail::Stats, li), one, wide, 8).size();
    check(nb == 2 && nd == 4 && ns == 5, L"P814 Detail levels: Basic 2 (no change now), Detailed + Auto now + facts, Stats + its block", std::format(L"{} {} {}", nb, nd, ns));
    // P836: every "Auto now" phrase, one per state the filter has
    {
        const std::pair<OsdNowItem, const wchar_t*> rows[] = {
            { { OsdNow::Steady }, L"steady, nothing to check" },
            { { OsdNow::FgLevel2 }, L"GPU busy: no generated frames for now" },
            { { OsdNow::FgLevel1 }, L"GPU busy: 2x for now" },
            { { OsdNow::DeliveryCap, 3 }, L"at most 3x: frames came late" },
            { { OsdNow::UpgradeCheck, 4 }, L"checking that the step up holds" },   // P846: no number
            { { OsdNow::InterlaceCheck }, L"checking for interlacing" },
            { { OsdNow::PictureCheck, 3.2, 5, L"drawn animation" }, L"checking the picture: drawn animation (3 of 5 s)" },
            { { OsdNow::PictureMeasure }, L"measuring the picture" },
            { { OsdNow::GpuMeasure }, L"measuring the GPU time" },
            { { OsdNow::SpeedTest }, L"testing PushFlow's speed" },
            { { OsdNow::UpgradeBlocked, 4 }, L"waiting to retry the step up (4 min)" },
            { { OsdNow::None }, L"" },
        };
        for (const auto& [item, want] : rows) {
            const std::wstring got = OsdNowText(item);
            const std::wstring name = std::format(L"P836 Auto now phrase {}: \"{}\"", int(item.kind), want);
            check(got == want && OsdGlyphsOk(got), name.c_str(), got);
        }
        const auto ph0 = OsdNowPhrases({});
        check(ph0.size() == 1 && ph0[0] == L"steady, nothing to check", L"P836 Auto now: nothing true -> steady", ph0.empty() ? L"" : ph0[0]);
        const auto ph = OsdNowPhrases({ { OsdNow::FgLevel1 }, { OsdNow::None }, { OsdNow::InterlaceCheck }, { OsdNow::GpuMeasure } });
        check(ph.size() == 2 && ph[0] == L"GPU busy: 2x for now" && ph[1] == L"checking for interlacing", L"P836 Auto now: the first two true states, in order", ph.empty() ? L"" : ph[0]);
        const auto an = FitOsdLine(OsdAutoNowSegments(ph), one, wide);
        check(an.starts_with(L"Auto now: GPU busy: 2x for now") && an.ends_with(L"checking for interlacing"), L"P836 Auto now line", an);
        check(OsdCadence(23.976, false, false) == L"24p" && OsdCadence(59.94, true, false) == L"interlaced" && OsdCadence(29.97, false, true) == L"3:2 telecine"
              && OsdCadence(0, false, false).empty(), L"P836 cadence words", OsdCadence(23.976, false, false));
        OsdFacts f; f.srcW = 1920; f.srcH = 1080; f.srcFps = 23.976; f.cadence = L"24p"; f.outW = 3840; f.outH = 2160; f.outFps = 71.9;
        f.gpuMs = 9.44; f.intervalMs = 41.71; f.dropGen = 2; f.dropReal = 0; f.hdrOut = true; f.peakNits = 1000; f.picture = L"drawn animation";
        const auto fs = OsdFactsSegments(f);
        check(fs.size() == 5 && fs[0].name == L"1920x1080 23.976 fps \u2192 3840x2160 72 fps" && fs[1].name == L"GPU 9.4 of 41.7 ms"
              && fs[2].name == L"dropped in 10 s: 2 generated, 0 real" && fs[3].name == L"SDR\u2192HDR 1000 nits" && fs[4].name == L"drawn animation",
              L"P846 facts line: source -> output, GPU, drops over 10 s (before HDR and picture), HDR, picture", fs.size() > 2 ? fs[2].name : L"");
        OsdFacts f0; const auto fs0 = OsdFactsSegments(f0);
        check(fs0.size() == 2 && fs0[0].name == L"GPU time not measured yet" && fs0[1].name == L"SDR", L"P836 facts line: nothing known -> no made-up numbers", fs0.empty() ? L"" : fs0[0].name);
        {   // P846: the usual facts line fits 128 chars with the drops; a long one loses the picture / HDR before the drops
            OsdFacts fu = f; fu.peakNits = 0;
            const std::wstring lu = FitOsdLine(OsdFactsSegments(fu), one, 1e9);
            OsdFacts fl = f; fl.srcW = 3840; fl.srcH = 2160; fl.srcFps = 29.97; fl.cadence = L"3:2 telecine"; fl.outFps = 239.8; fl.dropGen = 1234; fl.dropReal = 56;
            fl.hdrIn = true; fl.gpuMs = 12.34; fl.intervalMs = 33.37;
            const std::wstring ll = FitOsdLine(OsdFactsSegments(fl), one, 128.0);
            check(lu.size() <= 128 && lu.find(L"dropped in 10 s: 2 generated, 0 real") != std::wstring::npos && lu.ends_with(L"drawn animation")
                  && ll.size() <= 128 && ll.find(L"dropped in 10 s: 1234 generated, 56 real") != std::wstring::npos && ll.find(L"3:2 telecine") != std::wstring::npos,
                  L"P846 facts line <= 128 chars with the drops (usual and long case)", std::format(L"{} / {}: {}", lu.size(), ll.size(), ll));
            check(OsdFactsSegments([&] { OsdFacts h = f; h.hdrIn = true; h.hdrOut = false; return h; }())[3].name == L"HDR\u2192SDR"
                  && OsdFactsSegments([&] { OsdFacts h = f; h.hdrIn = true; h.peakNits = 0; return h; }())[3].name == L"HDR",
                  L"P846 facts HDR words: HDR->SDR, HDR", L"");
        }
        {   // P846: drops over the last 10 s from a cumulative count; reset per file
            OsdRecent r; long long c = 0; bool ok = r.Recent(5) == 0;
            for (int t = 0; t <= 30; ++t) { if (t == 3) c += 4; if (t == 20) c += 1; r.Add(100.0 + t, c);
                if (t == 5) ok = ok && r.Recent(c) == 4; if (t == 15) ok = ok && r.Recent(c) == 0; if (t == 22) ok = ok && r.Recent(c) == 1; }
            r.Add(130.5, c + 9); ok = ok && r.Recent(c + 9) == 9;   // a count between samples shows at once
            r.Reset(); r.Add(200.0, 0); ok = ok && r.Recent(3) == 3;
            check(ok, L"P846 drops over the last 10 s: window slides, counts between samples show, reset per file", L"");
        }
        std::vector<double> iv(80, 10.0); iv[40] = 21.0; iv[79] = 16.0;
        const std::wstring g = OsdFrameGraph(iv, 10.0);
        check(g.size() == 40 && g[20] == L'=' && g[39] == L'-' && g[0] == L'_' && OsdFrameGraph({}, 10.0).empty(), L"P836 frame-time graph: ASCII marks per slice, worst interval", g);
        OsdStats st; st.inFps = 23.976; st.cadence = L"24p"; st.format = L"NV12"; st.outFps = 71.9; st.queue = 2; st.gpuMs = 9.4; st.intervalMs = 41.7;
        st.intervalsMs = { 10.0, 10.0, 20.0, 12.0 }; st.targetMs = 10.0; st.late = 3; st.dropGen = 2; st.dropReal = 0; st.skippedIn = 0;
        const auto sl = OsdStatsLines(st);
        const auto j = [&](size_t i) { return i < sl.size() ? FitOsdLine(sl[i], one, wide) : std::wstring(); };
        check(sl.size() == 4 && j(0).starts_with(L"in 23.976 fps 24p NV12") && j(0).find(L"out 71.9 fps") != std::wstring::npos && j(0).find(L"queue 2") != std::wstring::npos
              && j(1).starts_with(L"frame time 2 s: min 10.00 avg 13.00 max 20.00 ms") && j(2).find(L"out: 3 late, 2 + 0 dropped") != std::wstring::npos
              && j(2).find(L"renderer") == std::wstring::npos && j(3).find(L"not visible to PushMPC") != std::wstring::npos,
              L"P836 stats block: PushMPC's own numbers; no renderer counters unless read; display timing named as not visible", j(1));
        st.rdrDrawn = 100; st.rdrDropped = 1; st.intervalsMs.clear();
        const auto sl2 = OsdStatsLines(st);
        check(FitOsdLine(sl2[1], one, wide) == L"frame time: not measured yet" && FitOsdLine(sl2[2], one, wide).ends_with(L"renderer says: 100 drawn, 1 dropped"),
              L"P836 stats block: the renderer's counters labelled as the renderer's; no frame times -> said so", FitOsdLine(sl2[2], one, wide));
        OsdLinesIn l8; l8.run = OsdRunSegments(d3, nv, 240.0); l8.versions = OsdVersionSegments(ver); l8.change = OsdChangeSegments(d3, d2, nv, OsdWhy::GpuOver);
        l8.autoNow = an.empty() ? std::vector<OsdSeg>{} : OsdAutoNowSegments(ph); l8.facts = fs; l8.stats = sl;
        const auto all = FitOsdLines(OsdLinesFor(OsdDetail::Stats, l8), one, wide, 8);   // P867: the old composer's cap (kOsdCbLines is 10 now)
        check(all.size() == 8 && all[2].find(L"why:") != std::wstring::npos && all.back().starts_with(L"in: 0 skipped"),
              L"P836 Detailed + stats with a change line: 8 lines, the change line kept, the display-timing note is the one left out", all.empty() ? L"" : all.back());
        // P851: each fact once: GPU time only in the facts line; the picture class not in the facts line while "Auto now" checks it
        check(j(0).find(L"GPU") == std::wstring::npos, L"P851 stats line 1 has no GPU time (the facts line has it)", j(0));
        {
            OsdLinesIn lp; lp.facts = fs; lp.autoNow = OsdAutoNowSegments({ L"checking that the step up holds", L"checking the picture: drawn animation (3 of 5 s)" });
            const auto fp = FitOsdLines(OsdLinesFor(OsdDetail::Detailed, lp), one, 1e9);
            lp.autoNow = OsdAutoNowSegments({ L"steady, nothing to check" });
            const auto fq = FitOsdLines(OsdLinesFor(OsdDetail::Detailed, lp), one, 1e9);
            const auto count = [](const std::vector<std::wstring>& v, const wchar_t* w) { size_t n = 0; for (const auto& t : v) for (size_t p = t.find(w); p != std::wstring::npos; p = t.find(w, p + 1)) ++n; return n; };
            check(fp.size() == 2 && count(fp, L"drawn animation") == 1 && fp[1].find(L"GPU 9.4 of 41.7 ms") != std::wstring::npos
                  && fq.size() == 2 && count(fq, L"drawn animation") == 1 && fq[1].ends_with(L"drawn animation"),
                  L"P851 picture class once: left out of the facts while Auto now checks it, kept otherwise", fp.size() > 1 ? fp[1] : L"");
            OsdLinesIn lh; lh.run = { { L"72 fps", L"", L"" }, { L"SDR\u2192HDR", L"", L"" } };
            lh.facts = OsdFactsSegments([&] { OsdFacts h = f; h.peakNits = 0; return h; }());
            const auto fh = FitOsdLines(OsdLinesFor(OsdDetail::Detailed, lh), one, 1e9);
            check(fh.size() == 2 && count(fh, L"SDR\u2192HDR") == 1 && fh[1].ends_with(L"drawn animation") && fh[1].find(L"GPU 9.4") != std::wstring::npos,
                  L"P851 SDR->HDR once: line 1 has it, the facts line leaves it out", fh.size() > 1 ? fh[1] : L"");
        }
    }
    {   // P851: the step-down level in the change line, with a plain reason
        OsdState a; a.fg = true; a.fgMethod = FgMethod::Dlssg; a.multiplier = 3;
        OsdState b1 = a; b1.fgLevel = 1; OsdState b2 = a; b2.fgLevel = 2;
        const std::wstring s1 = FitOsdLine(OsdChangeSegments(a, b1, nv, OsdWhy::GpuOver), one, 1e9);
        const std::wstring s2 = FitOsdLine(OsdChangeSegments(b1, b2, nv, OsdWhy::GpuOver), one, 1e9);
        const std::wstring s0 = FitOsdLine(OsdChangeSegments(b2, a, nv, OsdWhy::DeliveryOk), one, 1e9);
        check(s1 == L"step-down level 0 \u2192 1: 2x for now \u00B7 why: the GPU could not keep up"
              && s2 == L"step-down level 1 \u2192 2: no generated frames for now \u00B7 why: the GPU could not keep up"
              && s0 == L"step-down level 2 \u2192 0: back to 3x \u00B7 why: frames are delivered in time again"
              && OsdChangeSegments(a, a, nv, OsdWhy::GpuOver).empty() && OsdGlyphsOk(s1),
              L"P851 change line: step-down level with a plain reason; no level change -> nothing", s1 + L" / " + s0);
    }
    // P814b: the box layout FillOsd and the picture tool share (advance 20 atlas px per glyph, cell 48, 1920x1080)
    {
        float adv[kOsdAtlasGlyphs][2] = {};
        for (auto& a : adv) { a[0] = 0.0f; a[1] = 20.0f; }
        const OsdLayout lo = OsdLayoutFor({ L"abc", L"abcdef", L"x" }, adv, 48.0f, 1920, 1080);
        const float sc = 1080.0f * 0.022f / 48.0f, pad = 0.35f * 48.0f * sc, mg = 1080.0f * 0.015f;
        check(lo.lines.size() == 3 && lo.lines[1].first == 3 && lo.lines[1].second == 6 && lo.glyphs.size() == 10 && lo.glyphs[4].x == 20.0f
              && std::fabs(lo.box[2] - (mg + 2 * pad + (20.0f + 120.0f) * sc)) < 1e-3f && std::fabs(lo.box[3] - (mg + 0.6f * pad + (OsdPitchAtlas(30.0f, 48.0f) + OsdPitchAtlas(26.0f, 48.0f) + 48.0f) * sc)) < 1e-3f,
              L"P814b layout: the box as wide as the longest line + one space right (OSD-M4); height (P871): headline pitch + row pitch + one cell for the last line", std::format(L"{} lines, box {:.1f} x {:.1f}", lo.lines.size(), lo.box[2], lo.box[3]));
        std::vector<std::wstring> many(12, L"a");
        check(OsdLayoutFor(many, adv, 48.0f, 1920, 1080).lines.size() == size_t(kOsdCbLines) && OsdLayoutFor({}, adv, 48.0f, 1920, 1080).box[2] == 0.0f
              && OsdLayoutFor({ std::wstring(300, L'a') }, adv, 48.0f, 1920, 1080).glyphs.size() == size_t(kOsdLineChars),
              L"P814b layout: at most the cbuffer's lines and glyphs; nothing to show = no box", L"");
        check(OsdGlyphIndex(L'A') == 33 && OsdGlyphIndex(0x00B7) == 95 && OsdGlyphIndex(0x2192) == 96 && OsdGlyphIndex(0x00E9) == '?' - 32,
              L"P814b glyph index: ASCII, the dot, the arrow, else '?'", L"");
        // P864: colour marks + the five new glyphs
        check(OsdGlyphIndex(kOsdTimes) == 97 && OsdGlyphIndex(kOsdDot) == 98 && OsdGlyphIndex(kOsdUp) == 99 && OsdGlyphIndex(kOsdDown) == 100
              && OsdGlyphIndex(kOsdBusy) == 101 && kOsdAtlasGlyphs == 102 && OsdGlyphIndex(0x25A0) == '?' - 32,
              L"P864 glyph index: multiplication sign, dot, up, down, busy at 97..101; an unknown shape still '?'", L"");
        const std::wstring cm = OsdColMark(OsdCol::Warn) + L"ab" + OsdColMark(OsdCol::Text) + L"c";
        const OsdLayout lc = OsdLayoutFor({ cm, std::wstring(1, kOsdDot) + L"d" }, adv, 48.0f, 1920, 1080);
        check(lc.lines.size() == 2 && lc.lines[0].second == 3 && lc.glyphs.size() == 5 && lc.glyphs[0].glyph == OsdGlyphIndex(L'a') + 256 * 2
              && lc.glyphs[1].glyph == OsdGlyphIndex(L'b') + 256 * 2 && lc.glyphs[1].x == 20.0f && lc.glyphs[2].glyph == OsdGlyphIndex(L'c')
              && lc.glyphs[3].glyph == 98 && lc.glyphs[4].glyph == OsdGlyphIndex(L'd'),
              L"P864 layout: a colour mark takes no glyph and no width, the code is glyph + 256 x colour, each line starts in colour 0",
              std::format(L"{} glyphs, first code {}", lc.glyphs.size(), lc.glyphs.empty() ? -1 : lc.glyphs[0].glyph));
        auto one20 = [](wchar_t) { return 20.0; };
        const std::vector<OsdSeg> cs = { { L"ab", L"", L"" }, { L"cd", L"", L"", false, OsdCol::Warn } };
        const std::wstring cf = FitOsdLine(cs, one20, 20.0 * 7);   // "ab . cd" = 7 glyphs: fits only if the marks are free
        check(cf == L"ab \u00B7 " + OsdColMark(OsdCol::Warn) + L"cd" + OsdColMark(OsdCol::Text) && OsdGlyphsOk(cf)
              && FitOsdLine(cs, one20, 20.0 * 7, 7) == cf && FitOsdLine(cs, one20, 20.0 * 6) == L"ab"
              && OsdSegText({ L"x", L"", L"" }, true) == L"x" && OsdSegText({ L"", L"", L"", false, OsdCol::Bad }, true).empty(),
              L"P864 width guard: colour marks count neither width nor characters; colour 0 adds no mark; an empty segment no stray marks", cf);
        check(OsdGlyphsOk(std::wstring(1, kOsdBusy) + kOsdUp + kOsdDown + kOsdTimes + kOsdDot + wchar_t(kOsdColMark + 7)) && !OsdGlyphsOk(std::wstring(1, wchar_t(kOsdColMark + 8)))
              && kOsdPalette[0][0] == 0.93f && kOsdPalette[0][1] == 0.93f && kOsdPalette[0][2] == 0.93f,
              L"P864 glyph check: the new glyphs and the eight colour marks pass (G2: + Line, Mark), a ninth mark does not; colour 0 = today's white", L"");
        {   // no green among the TEXT inks (design 6b-9): no entry before Line whose green clearly beats both red and blue
            bool green = false;
            for (int i = 0; i < int(OsdCol::Line); ++i) { const float* p = kOsdPalette[i]; green = green || (p[1] > p[0] + 0.05f && p[1] > p[2] + 0.05f); }
            check(!green, L"P864 palette: no green text ink (G2: green is only the graph line ink)", L"");
        }
        {   // G2 (m): the graph inks; Bad unchanged (reserved for dropped frames); every channel < 0.93 (no PQ clip)
            const float* l = kOsdPalette[int(OsdCol::Line)]; const float* m = kOsdPalette[int(OsdCol::Mark)]; const float* b = kOsdPalette[int(OsdCol::Bad)];
            bool under = true; for (int k = 0; k < 3; ++k) under = under && l[k] < 0.93f && m[k] < 0.93f;
            const bool ok = int(OsdCol::Count) == 8 && l[0] == 0x56 / 255.f && l[1] == 0xD3 / 255.f && l[2] == 0x64 / 255.f
                            && m[0] == 0xE5 / 255.f && m[1] == 0x53 / 255.f && m[2] == 0x4B / 255.f && b[0] == 0xCC / 255.f && b[1] == 0x79 / 255.f && b[2] == 0xA7 / 255.f && under;
            check(ok, L"G2 (m) palette 8: Line #56D364, Mark #E5534B, Bad #CC79A7 unchanged, graph inks < 0.93 per channel", L"");
        }
        {   // P865: the redesign's composer (new functions; the old rows above unchanged)
            const std::wstring W = OsdColMark(OsdCol::Warn), T = OsdColMark(OsdCol::Text), D = OsdColMark(OsdCol::Dim), B = OsdColMark(OsdCol::Busy);
            const std::wstring tab(1, kOsdTab), dsep = D + L" \u00B7 " + T, dot(1, kOsdDot);
            // tab: positional width (8.5 x 'M' = 170 at 20 per glyph), zero glyph in the layout, stripped for other readers
            const std::wstring tl = L"ab" + tab + L"c";
            const OsdLayout lt = OsdLayoutFor({ tl, std::wstring(12, L'a') + tab + L"c" }, adv, 48.0f, 1920, 1080);
            check(lt.glyphs.size() == 3 + 13 && lt.glyphs[2].x == 170.0f && lt.glyphs[2].glyph == OsdGlyphIndex(L'c') && lt.glyphs[15].x == 260.0f
                  && FitOsdLine({ { tl, L"", L"" } }, one20, 190.0) == tl && FitOsdLine({ { tl, L"", L"" } }, one20, 189.0).empty()
                  && FitOsdLine({ { tl, L"", L"" } }, one20, 190.0, 3) == tl && OsdGlyphsOk(tl) && !OsdIsColMark(kOsdTab) && OsdIsMark(kOsdTab),
                  L"P865 tab mark: jumps to the label column (or one space past a long label), no glyph, no char count", std::format(L"x {}", lt.glyphs.size() > 2 ? lt.glyphs[2].x : -1.0f));
            check(OsdStripMarks(W + L"a" + T + L"b" + tab + L"c" + D) == L"ab: c" && OsdStripMarks(L"plain") == L"plain",
                  L"P865 strip: colour marks gone and the tab reads ': ' for logs / status pages", OsdStripMarks(W + L"a" + T + L"b" + tab + L"c"));
            // the headline
            OsdState hs = d3; hs.sr = true; hs.srMethod = Upscaler::Rtx; hs.srLevel = 4; hs.hdr = true;
            OsdHeadIn hi; hi.st = hs; hi.srcFps = 23.976; hi.outFps = 71.928; hi.measuredFps = 71.9;
            const std::wstring h1 = FitOsdLine(OsdHeadlineSegments(hi, nv), one, wide);
            check(h1 == dot + L" 3x DLSS Frame Generation   RTX Video Super Resolution level 4   24 \u2192 72 fps   SDR\u2192HDR" && h1.find(L"310") == std::wstring::npos,
                  L"P865 headline: white dot, what runs WITHOUT versions, 24 -> 72 fps, SDR->HDR, three spaces between items", h1);
            OsdHeadIn hl = hi; hl.late10s = true; hl.st.vrr = true; hl.st.battery = true;
            const std::wstring h2 = FitOsdLine(OsdHeadlineSegments(hl, nv), one, wide);
            check(h2 == W + dot + T + L" 3x DLSS Frame Generation   RTX Video Super Resolution level 4   24 \u2192 " + W + L"71.9 fps" + T + L"   SDR\u2192HDR   VRR   battery",
                  L"P865 headline: late / dropped in 10 s -> amber dot and the measured rate in amber; VRR, battery", OsdStripMarks(h2));
            OsdHeadIn hd = hi; hd.st.fgLevel = 1;
            const std::wstring h3 = FitOsdLine(OsdHeadlineSegments(hd, nv), one, wide);
            OsdHeadIn ho; ho.off = true; ho.offEnabled = false;
            OsdHeadIn he; he.off = true; he.offWhy = L"the engine failed to start";
            const std::wstring h4 = FitOsdLine(OsdHeadlineSegments(ho, nv), one, wide), h5 = FitOsdLine(OsdHeadlineSegments(he, nv), one, wide);
            check(h3.starts_with(W + dot + T + L" 3x") && h3.ends_with(L"24 \u2192 72 fps   SDR\u2192HDR") && h4 == OsdColMark(OsdCol::Off) + dot + T + L" PushMPC off",
                  L"P865 headline: stepped down -> amber dot (target rate kept); off by choice: grey dot", OsdStripMarks(h4));
            check(h5 == OsdColMark(OsdCol::Bad) + L"!" + T + L" PushMPC off: the engine failed to start", L"P865 headline: off for an error: purple '!', the reason in text colour", OsdStripMarks(h5));
            OsdHeadIn hn; hn.srcFps = 24; hn.outFps = 24;
            const std::wstring h6 = FitOsdLine(OsdHeadlineSegments(hn, nv), one, wide);
            check(h6 == dot + L" 24 \u2192 24 fps", L"P865 headline: nothing runs -> dot + the rate (no leading separator)", h6);
            // the rows
            {   // OSD-M7b: ONE table for the Detail rows fed by OsdFacts + OsdSources (Video, HDR, Display; replaces the P865 / P867 / P869
                // per-case Video rows): each field known once and unknown once; an unknown field leaves no words, an all-unknown row is absent,
                // no scaling words at equal sizes; the last rows read through OsdSourcesRead (pm::Display + the DXVA2 colour word; OSD-M7c: an unread
                // display gives no words, PQ says HDR10 only once side data was seen without HDR10+, the transfer is not repeated on the Video row;
                // OSD-M7d: each display value only from its own query, PQ / HLG without side data say so, the decoder + destination via OsdSeen)
                OsdFacts vf; vf.srcW = 1920; vf.srcH = 1080; vf.srcFps = 23.976; vf.cadence = L"24p"; vf.outW = 3840; vf.outH = 2160; vf.format = L"P010";
                OsdFacts vt = vf; vt.cadence = L"3:2 telecine"; vt.format.clear(); OsdFacts fo; fo.outW = 3840; fo.outH = 2160;
                OsdSources a; a.decoding = L"D3D11"; a.matrix = 4; a.range = 2; a.transfer = 15; a.dvProfile = 8; a.masteringNits = 1000; a.maxCll = 1000;
                a.maxFall = 400; a.peakNits = 1000; a.fullFrameNits = 250; a.minNits = 0.0005f; a.destW = 2560; a.destH = 1440; a.scaler = L"Catmull-Rom"; a.refreshHz = 239.97; a.displayBits = 10;
                a.hdrKnown = a.displayHdr = true; a.vrrKnown = true; a.vrr = true;
                OsdSources p10; p10.transfer = 15; p10.sideRead = true; p10.hdr10Plus = true; OsdSources hlg; hlg.transfer = 16; OsdSources pq; pq.transfer = 15; OsdSources pqr = pq; pqr.sideRead = true; OsdSources eq = a; eq.destW = 3840; eq.destH = 2160; eq.refreshHz = 59.94;
                eq.displayBits = 0; eq.displayHdr = false; eq.vrrKnown = false; eq.peakSetting = true; eq.fullFrameNits = eq.minNits = 0;
                Display dd; dd.refreshRead = dd.hdrRead = true; dd.refreshHz = 60; dd.bitsPerColor = 8; DXVA2_ExtendedFormat ex{}; ex.VideoTransferMatrix = 1; ex.NominalRange = 2;
                ex.VideoTransferFunction = 15; OsdSeen hs; hs.decoder = OsdLavDecoderIndex(L"d3d11 cb"); hs.dest = 2560ull << 32 | 1440; hs.peakNits = 800; hs.minNits = 0.05f; const OsdSeen h0;
                Display dr; dr.refreshRead = true; dr.refreshHz = 144; dr.hdr = true; dr.bitsPerColor = 10;   // the HDR query failed: refresh only
                const OsdSources rd = OsdSourcesRead(dd, ex.value, -1, hs), unread = OsdSourcesRead(Display{}, 0, -1, h0), ro = OsdSourcesRead(dr, 0, -1, h0);
                const struct { std::vector<OsdSeg> row; const wchar_t* want; } rows[] = {
                    { OsdVideoRow(vf, a), L"Video: 1920\u00D71080 23.976 fps \u2192 3840\u00D72160 \u2192 2560\u00D71440 Catmull-Rom \u00B7 P010 \u00B7 D3D11 \u00B7 BT.2020, limited range" },
                    { OsdVideoRow(vt), L"Video: 1920\u00D71080 23.976 fps 3:2 telecine \u2192 3840\u00D72160" },
                    { OsdVideoRow(fo), L"Video: output 3840\u00D72160" }, { OsdVideoRow(OsdFacts{}, a), L"" },
                    { OsdHdrRow(a, true), L"HDR: Dolby Vision profile 8 \u00B7 mastered at 1000 nits \u00B7 MaxCLL 1000 \u00B7 MaxFALL 400" },
                    { OsdHdrRow(p10, true), L"HDR: HDR10+" }, { OsdHdrRow(hlg, true), L"HDR: HLG \u00B7 no HDR metadata from the decoder" }, { OsdHdrRow(pqr, true), L"HDR: HDR10" }, { OsdHdrRow(a, false), L"" },
                    { OsdHdrRow(pq, true), L"HDR: PQ \u00B7 no HDR metadata from the decoder" },
                    { OsdDisplayRow(a), L"Display: peak 1000 \u00B7 full-frame 250 \u00B7 min 0.0005 nits \u00B7 240 Hz \u00B7 10-bit \u00B7 HDR on \u00B7 VRR on" },
                    { OsdDisplayRow(eq), L"Display: peak 1000 nits (your setting) \u00B7 59.94 Hz \u00B7 HDR off" }, { OsdDisplayRow({}), L"" },
                    { OsdVideoRow(fo, rd), L"Video: output 3840\u00D72160 \u2192 2560\u00D71440 \u00B7 D3D11 copy-back \u00B7 BT.709, limited range" },
                    { OsdDisplayRow(rd), L"Display: peak 800 \u00B7 min 0.05 nits \u00B7 60 Hz \u00B7 8-bit \u00B7 HDR off" }, { OsdDisplayRow(unread), L"" },
                    { OsdDisplayRow(ro), L"Display: 144 Hz" } };
                std::wstring bad;
                for (const auto& r : rows) { const std::wstring got = OsdStripMarks(FitOsdLine(r.row, one, wide)); if (got != r.want) bad += got + L" | "; }
                check(bad.empty(), L"OSD-M7b Detail rows from OsdFacts + OsdSources: known / unknown per field, empty rows absent, scaling only when sizes differ", bad);
            }
            const std::wstring g1 = FitOsdLine(OsdGpuRow(9.4, 41.7), one, wide), g2 = FitOsdLine(OsdGpuRow(30.0, 41.7), one, wide), g3 = FitOsdLine(OsdGpuRow(0, 41.7), one, wide);
            check(g1 == D + L"PushMPC GPU" + T + tab + L"9.4 of 41.7 ms per source frame" && g2 == D + L"PushMPC GPU" + T + tab + L"! 30.0 of 41.7 ms per source frame"
                  && g3 == D + L"PushMPC GPU" + T + tab + L"-" && FitOsdLine(OsdGpuRow(29.2, 41.7), one, wide) == D + L"PushMPC GPU" + T + tab + L"! 29.2 of 41.7 ms per source frame",
                  L"P865 PushMPC GPU row: per source frame, '!' (text colour) from 70 %, a dash when not measured", OsdStripMarks(g2));
            const std::wstring an = FitOsdLine(OsdAutoNowRow({ L"checking that the step up holds", L"measuring the picture", L"third" }), one, wide);
            const std::wstring as = FitOsdLine(OsdAutoNowRow(OsdNowPhrases({})), one, wide);
            check(an == D + L"Auto now" + T + tab + B + L"checking that the step up holds" + T + dsep + B + L"measuring the picture" + T
                  && as == D + L"Auto now" + T + tab + L"steady, nothing to check" && OsdAutoNowRow({}).empty(),
                  L"P865 Auto now row: blue while Auto works (two phrases, dim dot), text colour when steady", OsdStripMarks(an));
            check(FitOsdLine(OsdPictureRow(L"drawn animation", { L"measuring the picture" }), one, wide) == D + L"Picture" + T + tab + L"drawn animation"
                  && OsdPictureRow(L"drawn animation", { L"checking the picture: drawn animation (3 of 5 s)" }).empty() && OsdPictureRow(L"", {}).empty(),
                  L"P865 Picture row: only when Auto now does not already say it", L"");
            OsdVersions vv; vv.pushmpc = L"1.0.0"; vv.engine = L"Veyra 2.2.4 with PushMPC changes"; vv.driver = L"591.44"; vv.driverVendor = L"NVIDIA";
            const std::wstring vr1 = FitOsdLine(OsdVersionsRow(vv), one, wide);
            check(vr1 == D + L"Versions" + T + tab + D + L"PushMPC 1.0.0" + T + dsep + D + L"Veyra 2.2.4" + T + dsep + D + L"NVIDIA driver 591.44" + T
                  && FitOsdLine(OsdVersionsRow(vv), one, 30.0) == D + L"Versions" + T + tab + D + L"PushMPC" + T + dsep + D + L"Veyra" + T,
                  L"P865 Versions row: all dim, dim dots; the width guard still drops versions first", OsdStripMarks(vr1));
            // the change row
            const std::wstring ch1 = FitOsdLine(OsdChangeRowSegments(d3, d2, nv, OsdWhy::GpuOver), one, wide);
            const std::wstring ch2 = FitOsdLine(OsdChangeRowSegments(d2, d3, nv, OsdWhy::GpuRoom), one, wide);
            const std::wstring ch3 = FitOsdLine(OsdChangeRowSegments(d2, d3, nv, OsdWhy::Setting), one, wide);
            OsdState l1 = d3; l1.fgLevel = 1;
            const std::wstring ch4 = FitOsdLine(OsdChangeRowSegments(d3, l1, nv, OsdWhy::DeliveryCheck), one, wide);
            check(ch1 == W + std::wstring(1, kOsdDown) + L" 3x \u2192 2x DLSS Frame Generation" + T + L"   the GPU could not keep up"
                  && ch2 == std::wstring(1, kOsdUp) + L" 2x \u2192 3x DLSS Frame Generation   the GPU has room for more"
                  && ch3 == B + dot + T + L" 2x \u2192 3x DLSS Frame Generation   you changed a setting" && ch1.find(L"why") == std::wstring::npos
                  && ch4.starts_with(W + std::wstring(1, kOsdDown) + L" step-down level 0 \u2192 1: 2x for now" + T) && ch4.ends_with(L"   frames were not delivered in time")
                  && OsdChangeRowSegments(d3, d3, nv, OsdWhy::GpuOver).empty(),
                  L"P865 change row: amber down triangle for a step-down, up triangle, blue dot for a setting; no 'why:', reason in text colour", OsdStripMarks(ch1));
            // the line plan per Detail level
            OsdLinesV2In li; li.head = { { L"h", L"", L"" } }; li.video = { { L"v", L"", L"" } }; li.gpu = { { L"g", L"", L"" } }; li.autoNow = { { L"a", L"", L"" } };
            li.versions = { { L"r", L"", L"" } }; li.change = { { L"c", L"", L"" } }; li.stats = { { { L"s", L"", L"" } } };
            const auto pb = FitOsdLines(OsdLinesV2(OsdDetail::Basic, li), one, wide, kOsdCbLines);
            OsdLinesV2In li5 = li; li5.versionsInBasic = true;
            const auto pb5 = FitOsdLines(OsdLinesV2(OsdDetail::Basic, li5), one, wide, kOsdCbLines);
            const auto pd = FitOsdLines(OsdLinesV2(OsdDetail::Detailed, li), one, wide, kOsdCbLines);
            const auto ps = FitOsdLines(OsdLinesV2(OsdDetail::Stats, li), one, wide, kOsdCbLines);
            check(OsdJoin(pb) == L"h\nc" && OsdJoin(pb5) == L"h\nr\nc" && OsdJoin(pd) == L"h\nv\ng\na\nr\nc" && OsdJoin(ps) == L"h\nv\ng\na\nr\ns\nc",
                  L"P865 lines: Basic = headline + change (Versions only the first 5 s); Detailed rows; stats; the change row last", OsdJoin(pd));
            // P867: the line cap (kOsdCbLines) never cuts the change row; Detailed shows the drops row, stats do not repeat it
            OsdLinesV2In lc = li; lc.drops = { { L"d", L"", L"" } }; lc.picture = { { L"p", L"", L"" } };
            for (int k = 0; k < 8; ++k) lc.stats.push_back({ { L"s" + std::to_wstring(k), L"", L"" } });
            const auto pc = FitOsdLines(OsdLinesV2(OsdDetail::Stats, lc), one, wide, kOsdCbLines);
            const auto pcd = FitOsdLines(OsdLinesV2(OsdDetail::Detailed, lc), one, wide, kOsdCbLines);
            check(int(pc.size()) == kOsdCbLines && pc.front() == L"h" && pc.back() == L"c" && pc[kOsdCbLines - 2] == L"s" + std::to_wstring(kOsdCbLines - 9) && OsdJoin(pc).find(L"\nd\n") == std::wstring::npos
                  && OsdJoin(pcd) == L"h\nv\ng\na\np\nr\nd\nc" && FitOsdLines(OsdLinesV2(OsdDetail::Stats, lc, 3), one, wide, kOsdCbLines).size() == 3
                  && OsdJoin(FitOsdLines(OsdLinesV2(OsdDetail::Stats, lc, 3), one, wide, kOsdCbLines)) == L"h\nv\nc",
                  L"P867 the line cap (kOsdCbLines; 5 body rows + 9 stats here): headline first, change row last, stats cut from the end; Detailed has the drops row, stats do not repeat it", OsdJoin(pc));
            // P867: the stats rows with named windows, no Display row
            OsdStats s7; s7.intervalsMs = { 10.0, 20.0 }; s7.targetMs = 13.0; s7.queue = 2; s7.late = 3; s7.dropGen = 2; s7.dropReal = 0; s7.skippedIn = 0;
            s7.rdrDrawn = 100; s7.rdrDropped = 1;
            const auto sr7 = OsdStatsRows(s7);
            const std::wstring r70 = sr7.size() == 3 ? FitOsdLine(sr7[0], one, wide) : L"", r71 = sr7.size() == 3 ? FitOsdLine(sr7[1], one, wide) : L"",
                               r72 = sr7.size() == 3 ? FitOsdLine(sr7[2], one, wide) : L"";
            check(r70 == D + L"Delivery" + T + tab + L"interval, last 2 s: min 10.00 avg 15.00 max 20.00 ms" + dsep + L"queue 2"   // P906: exact (no text-art graph)
                  && r71 == D + L"Frames" + T + tab + L"since open: ! 3 late, ! 2 generated + 0 real dropped"
                  && r72 == D + L"Renderer" + T + tab + L"says 100 drawn, 1 dropped since open"
                  && OsdPlainText(sr7).find(L"isplay") == std::wstring::npos,
                  L"P867 stats rows: Delivery (last 2 s), Frames (since open, '!' on counts > 0, text colour), Renderer (its own words); no Display row", OsdStripMarks(r70));
            {   // OSD-T3 present probe boundary (PushMpcPresentProbe.h): the hide rules, measured-vblank dating, the reduce and the Renderer row words
                const double r240 = 1000.0 / 240;
                struct DR { ProbeDraw d; double refresh; bool shown; };
                const DR dr[] = { { { 2.7f, 0.2f, 0.3f, false }, r240, true }, { { 41.6f, 0.2f, 0.3f, true }, r240, false },   // early submit: idle may leak in
                                  { { 4.1f, 4.15f, 0.2f, false }, r240, false }, { { 4.1f, 0.2f, 2.5f, false }, r240, false },     // either Present blocked > half a refresh
                                  { { 2.7f, 0.2f, 0.3f, false }, 0.0, false } };                                                     // refresh unknown: hidden, no constant
                bool ok = true; for (const DR& r : dr) ok = ok && ProbeDrawShown(r.d, r.refresh) == r.shown;
                ProbeVblanks vb; vb.Note(100, 5000); vb.Note(101, 0); vb.Note(100, 6000);   // a frame is dated only by its OWN measured refresh
                ok = ok && vb.At(100) == 5000 && vb.At(101) == 0 && vb.n == 1;
                const float iv[] = { 0, 41.6f, 41.8f }, cl[] = { 0.1f, 0.2f, 0.3f }, of[] = { 10.0f, 10.6f };
                const ProbeStats ps = ProbeReduce(iv, cl, 3, std::vector<ProbeDraw>{ dr[0].d, dr[1].d, dr[2].d, dr[3].d }.data(), 4, of, 2, 1, r240, 0);   // statistics period used, display rate unknown
                ok = ok && ps.draw.n == 1 && ps.early == 1 && ps.blocked == 2 && ps.interval.n == 2 && ps.named == 3 && ps.offset.n == 2;
                s7.rdrTiming = OsdRendererTiming(ps);
                const auto sr = OsdStatsRows(s7); const std::wstring got = sr.size() == 3 ? FitOsdLine(sr[2], one, wide) : L"";
                check(ok && got == r72 + dsep + L"presents every 41.6 / 41.7 / 41.8 ms" + dsep + L"GPU 2.7 / 2.7 / 2.7 ms" + dsep + L"on screen after 10.0 / 10.3 / 10.6 ms (2 of 3)"
                      && OsdRendererTiming(ProbeStats{}).empty(),
                      L"OSD-T3 present probe: draw time hidden on early submit / blocked Present / unknown refresh; offsets only from the frame's own measured vblank; Renderer row min / avg / max", OsdStripMarks(got));
            }
            {   // P906: a full 2 s window (osd_picture's 143 intervals, two spikes): numbers + queue only, no text-art graph marks
                OsdStats s9; s9.targetMs = 1000.0 / (23.976 * 3.0); s9.queue = 2;
                for (int i = 0; i < 143; ++i) s9.intervalsMs.push_back(i == 60 ? 27.8 : i == 110 ? 20.9 : 13.9);
                const auto sr9 = OsdStatsRows(s9);
                const std::wstring r90 = sr9.empty() ? L"" : FitOsdLine(sr9[0], one, wide), p90 = OsdStripMarks(r90);
                check(!OsdFrameGraph(s9.intervalsMs, s9.targetMs).empty()
                      && r90 == D + L"Delivery" + T + tab + L"interval, last 2 s: min 13.90 avg 14.05 max 27.80 ms" + dsep + L"queue 2"
                      && p90.find_first_of(L"_=#") == std::wstring::npos,
                      L"P906 Delivery row: min / avg / max + queue, no text-art graph (graph A draws the intervals)", p90);
            }
            OsdStats s8; s8.late = 0; s8.dropGen = 0; s8.dropReal = 0; s8.skippedIn = 4;
            const auto sr8 = OsdStatsRows(s8);
            check(sr8.size() == 2 && OsdStripMarks(FitOsdLine(sr8[0], one, wide)) == L"Delivery: interval, last 2 s: not measured yet"
                  && FitOsdLine(sr8[1], one, wide) == D + L"Frames" + T + tab + L"since open: 0 late, 0 generated + 0 real dropped" + dsep + L"! 4 source frames skipped"
                  && OsdDropsRow(-1, 0, 0).empty(),
                  L"P867 stats rows: not measured said so; no drops = text colour; skipped source frames '!'; no renderer counters = no row", FitOsdLine(sr8[1], one, wide));
            // P867: the plain text for other readers: each segment's own separator, marks stripped (tab -> ": ")
            const std::vector<std::vector<OsdSeg>> pl = { { { L"x", L"", L"" }, { L"y", L"", L"", false, OsdCol::Text, L"   " }, { L"z", L"", L"" } },
                                                          OsdRow(L"Auto now", { { L"a", L"", L"" }, { L"b", L"", L"", false, OsdCol::Busy } }) };
            check(OsdPlainText(pl) == L"x   y \u00B7 z\nAuto now: a \u00B7 b" && OsdPlainText(pl, false).find(B + L"b" + T) != std::wstring::npos && OsdPlainText({}).empty(),
                  L"P867 plain text: each segment's separator, colour and tab marks stripped; the key keeps them", OsdPlainText(pl));
            // advisor gaps on P865: the Video row's output-only branch; the change direction for FG / SR on and off and a falling level
            OsdState fOff = d3; fOff.fg = false; OsdState sA = d3; sA.sr = false; OsdState sB = sA; sB.sr = true;
            OsdState lv2 = d3; lv2.fgLevel = 2; OsdState lv1 = d3; lv1.fgLevel = 1;
            check(OsdChangeDir(fOff, d3, OsdWhy::None) == OsdDir::Up && OsdChangeDir(d3, fOff, OsdWhy::None) == OsdDir::Down
                  && OsdChangeDir(sA, sB, OsdWhy::None) == OsdDir::Up && OsdChangeDir(sB, sA, OsdWhy::None) == OsdDir::Down
                  && OsdChangeDir(lv2, lv1, OsdWhy::None) == OsdDir::Up && OsdChangeDir(lv1, lv2, OsdWhy::None) == OsdDir::Down,
                  L"P867 change direction: FG on / off, SR on / off, step-down level falling = up", L"");
            {   // P869 rows (own scope: the names below are taken further up)
            // P869 (orchestrator decision 1): the headline's 10 s warning counts late OR dropped frames
            check(OsdLate10s(1, 0, 0) && OsdLate10s(0, 1, 0) && OsdLate10s(0, 0, 1) && !OsdLate10s(0, 0, 0),
                  L"P869 headline 10 s warning: late alone, generated dropped alone, real dropped alone each turn it amber; none = fine", L"");
            // P869 / OSD-M7e: the Picture row's HDR words, one table: who maps the brightness and to what (the video's peak = MaxCLL, else
            // the mastering peak), nothing when nothing maps; SDR->HDR names only the boost; the verdict left out when Auto now says it
            OsdFacts tp; tp.hdrIn = true; tp.hdrOut = true; OsdFacts tr; tr.hdrIn = true; OsdFacts tu = tr; tu.toSdrByUs = true; OsdFacts to; to.hdrOut = true;
            OsdFacts tb; tb.hdrOut = true; tb.sdrToHdr = true; tb.boost = L"Medium";
            OsdSources dm; dm.peakNits = 1000; dm.maxCll = 4000; dm.masteringNits = 1000; OsdSources du = dm; du.maxCll = 800;
            OsdSources dv = dm; dv.vrToneMapType = 7; dv.vrToneMapNits = 1000; OsdSources dx; dx.vrToneMapType = 9; dx.vrToneMapNits = 600;
            const struct { std::wstring got; const wchar_t* want; } tm[] = {
                { OsdHdrText(tp, dm), L"HDR pass-through, display tone-maps (video up to 4000 nits, display 1000)" }, { OsdHdrText(tp, du), L"HDR pass-through" },
                { OsdHdrText(tp, dv), L"HDR pass-through, MPC-VR tone-maps to 1000 nits (Spline)" }, { OsdHdrText(tp, dx), L"HDR pass-through, MPC-VR tone-maps to 600 nits" },
                { OsdHdrText(tr), L"HDR\u2192SDR by the renderer" }, { OsdHdrText(tu), L"HDR\u2192SDR by PushMPC" }, { OsdHdrText(tb), L"SDR\u2192HDR boost Medium" },
                { OsdHdrText(to), L"" }, { OsdHdrText(OsdFacts{}), L"" },
                { OsdStripMarks(FitOsdLine(OsdPictureRow(L"live action", {}, OsdHdrText(tp, du)), one, wide)), L"Picture: live action \u00B7 HDR pass-through" },
                { OsdStripMarks(FitOsdLine(OsdPictureRow(L"live action", { L"checking the picture: live action" }, OsdHdrText(tp, du)), one, wide)), L"Picture: HDR pass-through" } };
            std::wstring tmBad;
            for (const auto& r : tm) if (r.got != r.want) tmBad += r.got + L" | ";
            check(tmBad.empty() && OsdPictureRow(L"", {}, L"").empty() && OsdPictureRow(L"live action", { L"checking the picture: live action" }).empty(),
                  L"P869 / OSD-M7e Picture row: pass-through + who tone-maps, HDR->SDR by whom, SDR->HDR boost, nothing when nothing maps, no row when empty", tmBad);
            // P869 Round B: the panel in linear light, x0.10 then the brightest channel capped at 3 % of the text white (mirror of the shader's OsdPanel)
            float pw[3] = { 1.0f, 1.0f, 1.0f }, pk[3] = { 0.0f, 0.0f, 0.0f }, pm2[3] = { 0.2f, 0.2f, 0.2f };
            const bool capW = OsdPanelSdr(pw), capK = OsdPanelSdr(pk), capM = OsdPanelSdr(pm2);
            const float capLin = 0.03f * std::pow(0.93f, 2.2f), midWant = std::pow(std::pow(0.2f, 2.2f) * 0.10f, 1.0f / 2.2f);
            check(kOsdPanelGain == 0.10f && kOsdPanelCapFrac == 0.03f && capW && !capK && !capM
                  && std::fabs(std::pow(pw[0], 2.2f) - capLin) < 1e-4f * capLin && pk[0] == 0.0f && std::fabs(pm2[1] - midWant) < 1e-5f
                  && std::fabs(OsdPanelPqNits(1000.0) - 6.09) < 1e-5 && std::fabs(OsdPanelPqNits(20.0) - 2.0) < 1e-5,   // float constants: 1e-5 tolerance
                  L"P869 panel: linear x0.10, capped at 3 % of the white (SDR white -> cap, mid grey x0.10 uncapped; PQ 1000 nits -> 6.09, 20 -> 2)",
                  std::format(L"white {:.4f} mid {:.4f} pq1000 {:.3f}", pw[0], pm2[1], OsdPanelPqNits(1000.0)));
            }
            {   // P871 rows
            // (1) the whole headline + Picture row for all 8 (source HDR, output HDR, setting): never SDR->HDR next to pass-through;
            // the headline says SDR->HDR exactly for an SDR source into an HDR output with the setting on (the filter's SetItm rule)
            bool okAll = true; std::wstring bad;
            for (int m = 0; m < 8; ++m) {
                const bool sIn = m & 1, sOut = (m >> 1) & 1, set = (m >> 2) & 1;
                OsdHeadIn hh; hh.st.hdr = OsdSdrToHdrOn(sIn, sOut, set); hh.srcFps = 24.0; hh.outFps = 72.0; hh.measuredFps = 72.0;
                OsdFacts ff; ff.hdrIn = sIn; ff.hdrOut = sOut && (sIn || set); ff.sdrToHdr = hh.st.hdr;
                const std::wstring head = OsdStripMarks(FitOsdLine(OsdHeadlineSegments(hh, nv), one, wide));
                const std::wstring pic = OsdStripMarks(FitOsdLine(OsdPictureRow(L"live action", {}, OsdHdrText(ff)), one, wide));
                const bool says = head.find(L"SDR\u2192HDR") != std::wstring::npos, pass = pic.find(L"pass-through") != std::wstring::npos;
                const bool ok = !(says && pass) && says == (!sIn && sOut && set) && pass == (sIn && sOut);
                if (!ok) { okAll = false; bad += std::format(L"[{}{}{}: {} | {}] ", int(sIn), int(sOut), int(set), head, pic); }
            }
            OsdFacts fc; fc.hdrIn = true; fc.hdrOut = true; fc.sdrToHdr = true;   // a caller passing both anyway: the Picture row stays quiet
            check(okAll && OsdHdrText(fc).empty(), L"P871 HDR words: all 8 source / output / setting cases, SDR->HDR only when it runs, never next to HDR pass-through", bad);
            // (3) the pitch split: atlas-px pitches (30 / 26 px at 1080p), rows from OsdRowAt, the gap below a cell = no line
            const float hp = OsdPitchAtlas(30.0f, 48.0f), rp = OsdPitchAtlas(26.0f, 48.0f), sc = 1080.0f * 0.022f / 48.0f;
            int r0 = -1, r1 = -1, r2 = -1, rg = -1; float y0 = -1, y1 = -1, y2 = -1, yg = -1;
            const bool in0 = OsdRowAt(10.0f, hp, rp, 48.0f, r0, y0), in1 = OsdRowAt(hp + 5.0f, hp, rp, 48.0f, r1, y1);
            const bool in2 = OsdRowAt(hp + rp + 1.0f, hp, rp, 48.0f, r2, y2), gap = OsdRowAt(hp - 1.0f, hp, rp, 48.0f, rg, yg);
            const OsdLayout l4 = OsdLayoutFor({ L"a", L"b", L"c", L"d" }, adv, 48.0f, 1920, 1080), l1 = OsdLayoutFor({ L"a" }, adv, 48.0f, 1920, 1080);
            const OsdLayout k4 = OsdLayoutFor({ L"a", L"b", L"c", L"d" }, adv, 48.0f, 3840, 2160);
            const float pad = 0.35f * 48.0f * sc, mg = 1080.0f * 0.015f;
            check(std::fabs(hp * sc - 30.0f) < 1e-3f && std::fabs(rp * sc - 26.0f) < 1e-3f && l4.style[0] == hp && l4.style[1] == rp && k4.style[0] == hp
                  && in0 && r0 == 0 && y0 == 10.0f && in1 && r1 == 1 && std::fabs(y1 - 5.0f) < 1e-4f && in2 && r2 == 2 && std::fabs(y2 - 1.0f) < 1e-3f
                  && !gap && rg == 0 && !OsdRowAt(-1.0f, hp, rp, 48.0f, rg, yg)
                  && std::fabs(l4.box[3] - (mg + 0.6f * pad + (hp + 2 * rp + 48.0f) * sc)) < 1e-3f && std::fabs(l1.box[3] - (mg + 0.6f * pad + 48.0f * sc)) < 1e-3f
                  && std::fabs((k4.box[3] - k4.box[1]) - 2.0f * (l4.box[3] - l4.box[1])) < 1e-2f,
                  L"P871 pitch split: headline 30 / rows 26 px at 1080p, rows by pitch, the gap under a cell is panel only, box = pitches + one cell, 4K = 2x",
                  std::format(L"hp {:.3f} rp {:.3f} box 4 lines {:.2f} px", hp, rp, l4.box[3] - l4.box[1]));
            // (2) rounded corners: radius 8 px at 1080p, 16 at 4K; the corner pixel outside, inset and edge midpoints inside
            const float bx[4] = { 16.2f, 16.2f, 400.0f, 120.0f };
            check(l4.style[2] == 8.0f && k4.style[2] == 16.0f && OsdCornerPx(1440) == 8.0f * 1440.0f / 1080.0f
                  && !OsdInRoundedBox(bx, 8.0f, 16.7f, 16.7f) && !OsdInRoundedBox(bx, 8.0f, 399.5f, 119.5f) && !OsdInRoundedBox(bx, 8.0f, 16.7f, 119.5f)
                  && OsdInRoundedBox(bx, 8.0f, 16.2f + 8.0f, 16.7f) && OsdInRoundedBox(bx, 8.0f, 16.7f, 16.2f + 8.0f) && OsdInRoundedBox(bx, 8.0f, 208.0f, 16.7f)
                  && OsdInRoundedBox(bx, 8.0f, 21.0f, 21.0f) && OsdInRoundedBox(bx, 8.0f, 200.0f, 70.0f) && !OsdInRoundedBox(bx, 8.0f, 400.5f, 70.0f)
                  && OsdInRoundedBox(bx, 0.0f, 16.7f, 16.7f),
                  L"P871 rounded panel: radius 8 px at 1080p / 16 at 4K; corner pixels outside (the picture), edges and inside in; radius 0 = square", L"");
            }
            {   // P873 rows
            // (1) the headline follows the OUTPUT FORMAT: Windows HDR on after the file opened (display HDR, format still SDR,
            // setting on, SDR source) -> the conversion is off (SetItm: c.hdr && hdrFmt && !InputHdr()) and nothing says SDR->HDR
            const bool late = OsdSdrToHdrOn(false, false, true), normal = OsdSdrToHdrOn(false, true, true);
            OsdHeadIn hl; hl.st.hdr = late; hl.srcFps = 24.0; hl.outFps = 72.0; hl.measuredFps = 72.0;
            OsdFacts fl; fl.hdrIn = false; fl.hdrOut = true; fl.sdrToHdr = late;   // the display IS HDR (the Picture row's own input)
            const std::wstring headL = OsdStripMarks(FitOsdLine(OsdHeadlineSegments(hl, nv), one, wide));
            const std::wstring picL = OsdStripMarks(FitOsdLine(OsdPictureRow(L"live action", {}, OsdHdrText(fl)), one, wide));
            OsdHeadIn hn = hl; hn.st.hdr = normal;
            const std::wstring headN = OsdStripMarks(FitOsdLine(OsdHeadlineSegments(hn, nv), one, wide));
            check(!late && normal && headL.find(L"SDR\u2192HDR") == std::wstring::npos && picL.find(L"SDR\u2192HDR") == std::wstring::npos
                  && headN.find(L"SDR\u2192HDR") != std::wstring::npos,
                  L"P873 SDR->HDR follows the output format: Windows HDR on after opening (format SDR) -> no SDR->HDR anywhere; format HDR -> SDR->HDR",
                  headL + L" | " + picL + L" | " + headN);
            // (2) the top-right corner: the same box mirrored (width, height, y, text offset, style), right edge one margin from w
            bool okC = true; std::wstring badC;
            for (unsigned hh2 : { 1080u, 2160u }) {
                const unsigned ww2 = hh2 * 16 / 9;
                const std::vector<std::wstring> ls = { L"abc", L"abcdef", L"x" };
                const OsdLayout L0 = OsdLayoutFor(ls, adv, 48.0f, ww2, hh2), R0 = OsdLayoutFor(ls, adv, 48.0f, ww2, hh2, true);
                const float mg2 = float(hh2) * 0.015f;
                const bool ok = std::fabs(R0.box[2] - (float(ww2) - mg2)) < 1e-3f && std::fabs(R0.box[0] - (float(ww2) - L0.box[2])) < 1e-3f
                    && std::fabs((R0.box[2] - R0.box[0]) - (L0.box[2] - L0.box[0])) < 1e-3f && R0.box[1] == L0.box[1] && R0.box[3] == L0.box[3]
                    && std::fabs((R0.text[0] - R0.box[0]) - (L0.text[0] - L0.box[0])) < 1e-3f && R0.text[1] == L0.text[1] && R0.text[2] == L0.text[2]
                    && R0.text[3] == L0.text[3] && std::memcmp(R0.style, L0.style, sizeof(R0.style)) == 0 && R0.glyphs.size() == L0.glyphs.size()
                    && L0.box[0] == mg2;
                if (!ok) { okC = false; badC += std::format(L"[{}p L {:.2f}-{:.2f} R {:.2f}-{:.2f}] ", hh2, L0.box[0], L0.box[2], R0.box[0], R0.box[2]); }
            }
            const OsdLayout R1 = OsdLayoutFor({ L"abc" }, adv, 48.0f, 1920, 1080, true), R4 = OsdLayoutFor({ L"abc" }, adv, 48.0f, 3840, 2160, true);
            check(okC && std::fabs((3840.0f - R4.box[0]) - 2.0f * (1920.0f - R1.box[0])) < 1e-2f && OsdLayoutFor({}, adv, 48.0f, 1920, 1080, true).box[2] == 0.0f,
                  L"P873 top-right corner: the top-left box mirrored at 1080p and 4K (same size, y, text offset, style), right edge = width - margin, 4K = 2x, no lines = no box", badC);
            // P878 (R1b-2): the graph block. Advance 20, cell 48; one 80-char line + 8 short ones (a Stats-like 9 rows).
            // Hand-computed px sizes: 1080p U 23.76 -> gap 6, A 95 high, C 14, D 10, B 119 wide, gutter round(170 x .495) = 84,
            // A wide round(792) - 84 - 6 - 119 = 583 (bins 47); 4K U 47.52 -> gap 12, A 190, C 29, D 19, B 238, gutter 168,
            // A 1584 - 168 - 12 - 238 = 1166 (bins 95). 4K is NOT 2x 1080p after snapping (C 14 / 29, D 10 / 19).
            // graphH 0 = the old layout exactly (the six layout rows above run with it) and no graph rects.
            bool okG = true; std::wstring badG;
            std::vector<std::wstring> gl = { std::wstring(80, L'a') };
            for (int k = 0; k < 8; ++k) gl.push_back(L"bb");
            struct GE { unsigned h; float gap, ah, ch, dh, bw, gut, aw; int bins; };
            // P907: A is fixed per output height (716 at 1080p, 1432 at 4K); the graph block (gutter + A + gap + B = 925 / 1850 px)
            // is wider than this 80-'a' text (792 / 1584 px), so the box widens to it and B ends at the box's right pad
            for (const GE e : { GE{ 1080u, 6, 95, 14, 10, 119, 84, 716, 47 }, GE{ 2160u, 12, 190, 29, 19, 238, 168, 1432, 95 } }) {
                const unsigned ww = e.h * 16 / 9;
                const float gh = OsdGraphBlockH(e.h), sc2 = float(e.h) * 0.022f / 48.0f, pd = 0.35f * 48.0f * sc2;
                const OsdLayout L0 = OsdLayoutFor(gl, adv, 48.0f, ww, e.h), Lz = OsdLayoutFor(gl, adv, 48.0f, ww, e.h, false, 0.0f);
                const OsdLayout LG = OsdLayoutFor(gl, adv, 48.0f, ww, e.h, false, gh), RG = OsdLayoutFor(gl, adv, 48.0f, ww, e.h, true, gh);
                const float zero[4] = {};
                bool ok = std::memcmp(L0.box, Lz.box, sizeof(L0.box)) == 0 && std::memcmp(L0.text, Lz.text, sizeof(L0.text)) == 0
                    && std::memcmp(L0.graph, zero, sizeof(zero)) == 0 && std::memcmp(L0.graphA, zero, sizeof(zero)) == 0 && L0.graphCols == 0 && L0.graphBins == 0;
                for (const OsdLayout* p : { &LG, &RG }) {
                    const OsdLayout& G = *p;
                    const float* A = G.graphA; const float* B = G.graphB; const float* C = G.graphC; const float* D = G.graphD;
                    const float gTop = std::round(L0.box[3] - 0.3f * pd);
                    const float blk = e.gut + e.aw + e.gap + e.bw;   // P907: the box widens to the graph block
                    ok = ok && G.box[1] == L0.box[1] && std::fabs(G.box[3] - (L0.box[3] + gh)) < 1e-3f
                        && std::fabs((G.box[2] - G.box[0]) - (L0.box[2] - L0.box[0]) - (blk - L0.contentW)) < 1e-2f && G.contentW == blk
                        && std::memcmp(G.text + 1, L0.text + 1, 3 * sizeof(float)) == 0 && G.glyphs.size() == L0.glyphs.size()
                        && G.graph[1] == gTop && A[1] - gTop == e.gap && A[3] - A[1] == e.ah && A[2] - A[0] == e.aw && A[0] - G.graph[0] == e.gut
                        && G.graph[0] == std::round(G.text[0]) && B[0] - A[2] == e.gap && B[2] - B[0] == e.bw && B[1] == A[1] && B[3] == A[3]
                        && C[0] == A[0] && C[2] == A[2] && C[1] - A[3] == e.gap && C[3] - C[1] == e.ch && D[0] == A[0] && D[2] == A[2]
                        && D[1] - C[3] == e.gap && D[3] - D[1] == e.dh && G.graph[2] == B[2] && G.graph[3] == D[3] && D[3] <= G.box[3]
                        && std::fabs(B[2] - (G.box[2] - pd - adv[0][1] * sc2)) <= 1.0f && G.graphCols == int(e.aw) && G.graphBins == e.bins;
                    for (const float* r : { G.graph, A, B, C, D }) for (int j = 0; j < 4; ++j) ok = ok && r[j] == std::round(r[j]);
                }
                ok = ok && std::fabs(RG.box[2] - (float(ww) - float(e.h) * 0.015f)) < 1e-3f && LG.box[0] == L0.box[0];
                if (!ok) { okG = false; badG += std::format(L"[{}p A {}x{} at {},{} B {} C {} D {} cols {} bins {} box {:.2f}-{:.2f}] ", e.h, LG.graphA[2] - LG.graphA[0],
                    LG.graphA[3] - LG.graphA[1], LG.graphA[0], LG.graphA[1], LG.graphB[2] - LG.graphB[0], LG.graphC[3] - LG.graphC[1], LG.graphD[3] - LG.graphD[1],
                    LG.graphCols, LG.graphBins, LG.box[1], LG.box[3]); }
            }
            // a narrow text block ("abc") widens the box so A keeps 8 U (190 px at 1080p), both corners; A = 3 U variant (graphH 4.75 U)
            const OsdLayout N0 = OsdLayoutFor({ L"abc" }, adv, 48.0f, 1920, 1080), NL = OsdLayoutFor({ L"abc" }, adv, 48.0f, 1920, 1080, false, OsdGraphBlockH(1080));
            const OsdLayout NR = OsdLayoutFor({ L"abc" }, adv, 48.0f, 1920, 1080, true, OsdGraphBlockH(1080)), N3 = OsdLayoutFor(gl, adv, 48.0f, 1920, 1080, false, OsdGraphBlockH(1080, 3.0f));
            const bool okN = NL.graphCols == 716 && NR.graphCols == 716 && std::fabs(NL.box[2] - (N0.box[2] + 925.0f - N0.contentW)) < 1e-2f && NL.box[0] == N0.box[0]
                && std::fabs(NR.box[2] - (1920.0f - 16.2f)) < 1e-3f && std::fabs((NR.box[2] - NR.box[0]) - (NL.box[2] - NL.box[0])) < 1e-3f
                && NR.graphA[3] - NR.graphA[1] == 95.0f && N3.graphA[3] - N3.graphA[1] == 71.0f && N3.graphBins == 35 && N3.graphCols == 716;
            check(okG && okN, L"P878 graph layout: graphH 0 = the old box and no graph; 1080p / 4K px sizes (P907: A 4 U x FIXED 716 / 1432 px, B 5 U, C .6 U, D .4 U, gaps .25 U), whole px, same sizes in both corners, cols = A px, bins = A px / 2; a narrower text widens the box to the graph block; A = 3 U variant",
                  badG + std::format(L"narrow cols {} / {} box {:.2f} vs {:.2f}; 3U A {} bins {}", NL.graphCols, NR.graphCols, NL.box[2], N0.box[2], N3.graphA[3] - N3.graphA[1], N3.graphBins));
            {   // P907: the Stats box width latch (OsdWidthLatch + OsdLayoutFor's minContentW, as OsdCbFillLive runs them)
                OsdWidthLatch wl; const float gh1 = OsdGraphBlockH(1080);
                auto step = [&](const std::wstring& t, uint32_t key, unsigned ow, unsigned oh) {
                    const OsdLayout l = OsdLayoutFor({ L"head", t }, adv, 48.0f, ow, oh, false, OsdGraphBlockH(oh), wl.Min(key, ow, oh));
                    wl.Keep(l.contentW); return l; };
                const std::wstring sS = L"abc", sL(150, L'a'), sM(100, L'a');
                const OsdLayout a1 = step(sS, 1, 1920, 1080), a2 = step(sL, 1, 1920, 1080), a3 = step(sS, 1, 1920, 1080), a4 = step(sM, 1, 1920, 1080);
                const bool grows = a2.box[2] > a1.box[2] && a3.box[2] == a2.box[2] && a4.box[2] == a2.box[2] && a1.contentW == 925.0f;
                const bool cols = a1.graphCols == 716 && a2.graphCols == 716 && a3.graphCols == 716 && a4.graphCols == 716
                    && std::memcmp(a1.graphA, a3.graphA, sizeof(a1.graphA)) == 0 && std::memcmp(a1.graphA, a2.graphA, sizeof(a1.graphA)) == 0;
                const OsdLayout r1 = step(sS, 2, 1920, 1080);                 // a reset (new file / seek / resume / Basic -> Stats)
                const OsdLayout s1 = step(sL, 2, 1920, 1080), s2 = step(sS, 2, 3840, 2160);   // an output size change
                const bool resets = r1.box[2] == a1.box[2] && s1.box[2] == a2.box[2] && s2.contentW == 1850.0f && s2.graphCols == 1432;
                const OsdLayout n0 = OsdLayoutFor({ L"head", sS }, adv, 48.0f, 1920, 1080), nz = OsdLayoutFor({ L"head", sS }, adv, 48.0f, 1920, 1080, false, 0.0f, 2000.0f);
                const bool noGraph = std::memcmp(n0.box, nz.box, sizeof(n0.box)) == 0;   // graphH 0: the latch never touches the box
                // portrait output: A clamped so the graph block fits the width guard (box right within the output)
                const OsdLayout pt = OsdLayoutFor({ L"head", sS }, adv, 48.0f, 1080, 1920, false, OsdGraphBlockH(1920));
                const bool portrait = pt.graphCols < 1273 && pt.box[2] <= 1080.0f && pt.graphCols >= int(std::round(8.0f * OsdGraphU(1920)));
                (void)gh1;
                check(grows && cols && resets && noGraph && portrait,
                      L"P907 box width latch: short -> long -> short -> medium Auto now texts: the box grows once and never shrinks; graph A 716 cols and the same rect throughout; a reset key or an output size change clears it (4K: block 1850, A 1432); graphH 0 ignores it; portrait A clamped to fit",
                      std::format(L"box {:.2f} {:.2f} {:.2f} {:.2f} cw1 {:.2f}; cols {} {} {} {}; reset {:.2f} size {:.2f}/{}; portrait cols {} right {:.2f}",
                                  a1.box[2], a2.box[2], a3.box[2], a4.box[2], a1.contentW, a1.graphCols, a2.graphCols, a3.graphCols, a4.graphCols,
                                  r1.box[2], s2.contentW, s2.graphCols, pt.graphCols, pt.box[2]));
            }
            // the setting: registry string TopRight / TopLeft, anything else = top-left (the default)
            Settings sd;
            check(sd.osdCorner == OsdCorner::TopLeft && ParseOsdCorner(L"TopRight") == OsdCorner::TopRight && ParseOsdCorner(L"topright") == OsdCorner::TopRight
                  && ParseOsdCorner(L"TopLeft") == OsdCorner::TopLeft && ParseOsdCorner(L"") == OsdCorner::TopLeft && ParseOsdCorner(L"Bottom") == OsdCorner::TopLeft
                  && ParseOsdCorner(OsdCornerStr(OsdCorner::TopRight)) == OsdCorner::TopRight && ParseOsdCorner(OsdCornerStr(OsdCorner::TopLeft)) == OsdCorner::TopLeft,
                  L"P873 corner setting: top-left default; TopRight / TopLeft round trip (any case); an unknown value = top-left", L"");
            }
        }
        check(std::fabs(OsdMaxAdvance(3840, 2160, 48.0f) - (0.9 * 3840 - 2 * 2160 * 0.015 - 2 * 0.35 * 2160 * 0.022)) < 1e-2,
              L"P814b width guard: 90 % of the width less margins and padding", std::format(L"{:.1f}", OsdMaxAdvance(3840, 2160, 48.0f)));
        const std::wstring j = OsdJoin({ L"one", L"two", L"three" });
        const auto sp = OsdSplit(j);
        check(j == L"one\ntwo\nthree" && sp.size() == 3 && sp[2] == L"three" && OsdSplit(L"").empty(), L"P814b lines joined and split", j);
        const std::wstring bt = FitOsdLine(OsdChangeSegments(d3, [&] { OsdState b = d3; b.battery = true; return b; }(), nv, OsdWhy::Battery), one, wide);
        check(bt == L"battery saving off \u2192 on \u00B7 why: switched to battery", L"P814b change: battery has its own reason (not the display)", bt);
        const std::wstring vr = FitOsdLine(OsdChangeSegments(d3, [&] { OsdState b = d3; b.vrr = !d3.vrr; return b; }(), nv, OsdWhy::Vrr), one, wide);
        check(vr.ends_with(L"why: variable refresh (VRR) changed") && vr.starts_with(L"VRR "), L"P814b change: VRR has its own reason", vr);
        OsdVersions rv; rv.pushmpc = L"1.0.0"; rv.engine = L"PushFPS 4.5.9"; rv.runtime = L"veyra-2.2.1-nvidia"; rv.driver = L"591.44"; rv.driverVendor = L"NVIDIA";
        const std::wstring r2 = FitOsdLine(OsdVersionSegments(rv), one, wide);
        OsdVersions rv2 = rv; rv2.engine = L"Veyra 2.2.1 with PushMPC changes";
        const std::wstring r3 = FitOsdLine(OsdVersionSegments(rv2), one, wide);
        check(r2 == L"PushMPC 1.0.0 \u00B7 Veyra 2.2.1 \u00B7 PushFPS 4.5.9 \u00B7 NVIDIA driver 591.44" && r3 == L"PushMPC 1.0.0 \u00B7 Veyra 2.2.1 \u00B7 NVIDIA driver 591.44"
              && OsdRuntimeName(L"pushfps-4.5.9").empty() && OsdRuntimeName(L"veyra-").empty(),
              L"P814b line 2: the Veyra runtime from its manifest (once; not twice when the engine is Veyra)", r2);
        {   // P846: runtime and engine Veyra versions differ -> one labelled entry; equal -> one plain entry; the PushFPS layer when named
            OsdVersions a = rv; a.runtime = L"veyra-2.2.4-nvidia"; a.engine = L"Veyra 2.2.3 with PushMPC changes";
            const std::wstring la = FitOsdLine(OsdVersionSegments(a), one, wide);
            OsdVersions b = a; b.engine = L"Veyra 2.2.4 with PushMPC changes"; b.pushfpsLayer = L"4.7.1";
            const std::wstring lb = FitOsdLine(OsdVersionSegments(b), one, wide);
            OsdVersions p = rv; p.pushfpsLayer = L"4.7.1";   // the engine itself is PushFPS: no second PushFPS entry
            const std::wstring lp = FitOsdLine(OsdVersionSegments(p), one, wide);
            const std::wstring lan = FitOsdLine(OsdVersionSegments(a), one, 40.0);   // narrow: the label goes with the version, never "Veyra runtime"
            check(la == L"PushMPC 1.0.0 \u00B7 Veyra runtime 2.2.4 \u00B7 engine 2.2.3 \u00B7 NVIDIA driver 591.44"
                  && lb == L"PushMPC 1.0.0 \u00B7 Veyra 2.2.4 \u00B7 PushFPS 4.7.1 \u00B7 NVIDIA driver 591.44"
                  && lp == L"PushMPC 1.0.0 \u00B7 Veyra 2.2.1 \u00B7 PushFPS 4.5.9 \u00B7 NVIDIA driver 591.44"
                  && lan.find(L"runtime") == std::wstring::npos && lan.find(L"Veyra") != std::wstring::npos,
                  L"P846 line 2: Veyra runtime vs engine labelled (never two bare Veyra), PushFPS layer once", la + L" / " + lan);
        }
    }

    // OSD-M2: Auto's one decision record (AutoWhyOf): the change line's reason is the record's, for the paths that had no row
    {
        auto rec = [](auto set) { AutoWhyIn in; set(in); return AutoWhyOf(in); };
        // the playback-speed change: an input, only the rate serial moved -> "the playback speed changed" (was "the video's frame rate changed")
        const AutoWhy sp = rec([](AutoWhyIn& in) { in.inputs = in.inputsBase = true; in.rate = true; });
        check(sp.osd == OsdWhy::PlaybackRate && std::strcmp(sp.log, "playback rate") == 0, L"OSD-M2 speed change: the record says playback speed (log and screen)", OsdWhyText(sp.osd));
        const AutoWhy sr = rec([](AutoWhyIn& in) { in.inputs = in.inputsBase = true; in.rate = true; in.rateRecalled = true; });
        check(sr.osd == OsdWhy::PlaybackRate && std::strcmp(sr.log, "playback rate (the graph this rate ran before)") == 0, L"OSD-M2 speed change back to a known rate: same reason, the recall named in the log", OsdWhyText(sr.osd));
        const AutoWhy fr = rec([](AutoWhyIn& in) { in.inputs = in.inputsBase = true; });
        check(fr.osd == OsdWhy::SourceRate, L"OSD-M2 input with no setting, display or speed change: the video's frame rate", OsdWhyText(fr.osd));
        // NR off at the scene cut (hand-drawn): the record's Content reason with its content word; the log text is the loop's NR line
        const AutoWhy nr = rec([](AutoWhyIn& in) { in.nrCut = true; in.contentClass = 3; });
        check(nr.osd == OsdWhy::Content && std::wstring(nr.what) == L"hand-drawn animation" && nr.dyn == AutoWhyDyn::Nr, L"OSD-M2 NR off at the cut: picture measured, hand-drawn animation", nr.what);
        // a held ladder lowering lands after Auto's hold: the GPU has room (the ladder's recovery)
        const AutoWhy he = rec([](AutoWhyIn& in) { in.heldEnd = true; });
        check(he.osd == OsdWhy::GpuRoom && he.dyn == AutoWhyDyn::Ladder, L"OSD-M2 held ladder lowering lands: the GPU has room for more", OsdWhyText(he.osd));
        // the ladder's cost ask alone: a step = the GPU could not keep up; a lowered ask (recovery) = room for more
        const AutoWhy ls = rec([](AutoWhyIn& in) { in.inputs = true; });
        const AutoWhy lr = rec([](AutoWhyIn& in) { in.inputs = true; in.askLowered = true; });
        check(ls.osd == OsdWhy::GpuOver && lr.osd == OsdWhy::GpuRoom && ls.dyn == AutoWhyDyn::Ladder && lr.dyn == AutoWhyDyn::Ladder,
              L"OSD-M2 ladder step: could not keep up; its recovery: room for more", std::wstring(OsdWhyText(ls.osd)) + L" / " + OsdWhyText(lr.osd));
    }
}
