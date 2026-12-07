// hdr_tier_test: the HDR tier parser and the per-display route decision (pushmpc/include/pushmpc/hdr_tier.h) on
// anonymised EDIDs from real displays (hdr_tier_fakes.inc): a monitor in its HDR10 and Dolby Vision menu modes, a TV
// with its game mode on and off, a base-only read. Every row of the design's decision table is a case. CPU only.
// Optional arguments: EDID .bin files to parse and print (a local cross-check of real reads against the fakes).
// Exit code 0 = all passed.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define _CRT_SECURE_NO_WARNINGS
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../../pushmpc/include/pushmpc/hdr_tier.h"
#include "hdr_tier_fakes.inc"

using namespace pm::hdr;
static int g_fail = 0, g_pass = 0;
static void Check(bool ok, const std::string& what)
{
    (ok ? g_pass : g_fail)++;
    std::printf("  %-78s [%s]\n", what.c_str(), ok ? "PASS" : "FAIL");
}
template <size_t N> static EdidCaps P(const unsigned char (&a)[N]) { return ParseEdid(a, N); }
static void Print(const char* name, const EdidCaps& c)
{
    std::printf("%s: valid %d blocks %d ext %d eeodb %d bad %d | static %d eotf sdr%d pq%d hlg%d max %.1f fall %.1f | hdr10+ %d app %d peak %d ff %d | dv %d v%d if %d minPq %d maxPq %d (%.0f nits) | hf %d allm %d | hash %016llx\n",
        name, c.valid, c.blocks, c.declaredExt, c.eeodb, c.badChecksums, c.staticBlock, c.eotfSdr, c.eotfPq, c.eotfHlg, c.maxNits, c.maxFallNits,
        c.hdr10plus, c.hdr10plusAppVersion, c.hdr10plusPeakIndex, c.hdr10plusFullFramePeakIndex, c.dolbyVision, c.dvVersion, c.dvInterface,
        c.dvTargetMinPq, c.dvTargetMaxPq, c.dvTargetMaxNits, c.hfVsdb, c.allm, (unsigned long long)c.hash);
}
static bool Near(double a, double b, double tol) { return a > b - tol && a < b + tol; }

int main(int argc, char** argv)
{
    if (argc > 1) {   // local cross-check of real reads (never committed)
        for (int i = 1; i < argc; ++i) {
            FILE* f = std::fopen(argv[i], "rb"); if (!f) { std::printf("%s: cannot open\n", argv[i]); continue; }
            std::vector<uint8_t> b(4096); const size_t n = std::fread(b.data(), 1, b.size(), f); std::fclose(f);
            Print(argv[i], ParseEdid(b.data(), n));
        }
        return 0;
    }
    std::printf("parser\n");
    const EdidCaps mon = P(kMonitorHdr10Mode), monDv = P(kMonitorDvMode), tvOn = P(kTvGameModeOn), tvOff = P(kTvGameModeOff), base = P(kMonitorBaseOnly);
    Print("monitor HDR10 mode", mon); Print("monitor DV mode", monDv); Print("TV game mode on", tvOn); Print("TV game mode off", tvOff); Print("base only", base);
    // hand-computed: max = 50 * 2^(CV/32): 0x8b -> 1015.2, 0x66 -> 455.3, 0x4d -> 265.1
    Check(mon.valid && mon.blocks == 3 && mon.badChecksums == 0, "monitor HDR10 mode: valid, 3 blocks (CTA + DisplayID), checksums OK");
    Check(mon.staticBlock && mon.eotfSdr && mon.eotfPq && !mon.eotfHlg, "monitor HDR10 mode: static block, EOTF SDR + PQ, no HLG");
    Check(Near(mon.maxNits, 1015.2, 1.0) && Near(mon.maxFallNits, 265.1, 1.0), "monitor HDR10 mode: max 1015 nits, max frame average 265 nits");
    Check(!mon.dolbyVision && !mon.hdr10plus && !mon.hfVsdb, "monitor HDR10 mode: no DV, no HDR10+, no HDMI Forum block");
    Check(monDv.dolbyVision && monDv.dvVersion == 2, "monitor DV mode: Dolby Vision block, version 2");
    Check(monDv.dvTargetMaxPq == 2770 && monDv.dvTargetMinPq == 0 && monDv.dvInterface == 1, "monitor DV mode: target max PQ 2770 (2055 + 65 x 11), min PQ 0, interface field 1");
    Check(Near(monDv.dvTargetMaxNits, 500, 50), "monitor DV mode: target max ~500 nits (PQ 2770 / 4095 = 0.676)");
    Check(Near(monDv.maxNits, 455.3, 1.0) && !monDv.hdr10plus, "monitor DV mode: static max 455 nits, no HDR10+");
    Check(mon.hash != monDv.hash, "monitor: the menu switch changes the EDID hash");
    Check(tvOn.valid && tvOn.eeodb && tvOn.declaredExt == 3 && tvOn.blocks == 4 && tvOn.badChecksums == 0, "TV game mode on: HF-EEODB count 3 overrides byte 126 (1), 4 blocks");
    Check(tvOn.hdr10plus && tvOn.hdr10plusAppVersion == 1 && tvOn.hdr10plusPeakIndex == 9 && tvOn.hdr10plusFullFramePeakIndex == 0, "TV game mode on: HDR10+ block app version 1, peak index 9");
    Check(tvOn.staticBlock && tvOn.eotfSdr && tvOn.eotfPq && tvOn.eotfHlg && tvOn.maxNits == 0, "TV game mode on: EOTF SDR + PQ + HLG, no luminance advertised");
    Check(tvOn.hfVsdb && tvOn.allm && !tvOn.dolbyVision, "TV game mode on: HDMI Forum block with ALLM, no DV");
    Check(tvOff.valid && tvOff.eeodb && tvOff.blocks == 4 && tvOff.badChecksums == 0, "TV game mode off: valid, EEODB, 4 blocks");
    Check(tvOff.hdr10plus && tvOff.hdr10plusAppVersion == 1 && tvOff.hdr10plusPeakIndex == 0, "TV game mode off: HDR10+ block still present, peak index 0");
    Check(tvOff.hfVsdb && !tvOff.allm && !tvOff.dolbyVision, "TV game mode off: no ALLM, no DV");
    Check(tvOn.hash != tvOff.hash, "TV: the game mode switch changes the EDID hash");
    Check(base.valid && base.blocks == 1 && base.declaredExt == 2 && !base.staticBlock, "base only: 128 bytes declaring 2 extensions -> 1 block, no reads past the end");
    // robustness
    {
        Check(!ParseEdid(nullptr, 0).valid && !ParseEdid(kMonitorHdr10Mode, 100).valid, "null / short buffer: invalid");
        std::vector<uint8_t> b(std::begin(kMonitorHdr10Mode), std::end(kMonitorHdr10Mode));
        b[20] ^= 1; Check(!ParseEdid(b.data(), b.size()).valid, "base checksum broken: invalid");
        b.assign(std::begin(kMonitorDvMode), std::end(kMonitorDvMode));
        b[128 + 50] ^= 1; const EdidCaps c1 = ParseEdid(b.data(), b.size());
        Check(c1.valid && c1.badChecksums == 1 && !c1.dolbyVision, "extension checksum broken: block skipped, counted");
        b.assign(std::begin(kMonitorDvMode), std::end(kMonitorDvMode));
        auto fixSum = [&](size_t blk) { unsigned s = 0; for (int i = 0; i < 127; ++i) s += b[blk * 128 + i]; b[blk * 128 + 127] = uint8_t(-int(s)); };
        b[128 + 2] = 2; fixSum(1); Check(!ParseEdid(b.data(), b.size()).staticBlock, "CTA data offset below 4: no data blocks read");
        b[128 + 2] = 200; fixSum(1); Check(!ParseEdid(b.data(), b.size()).staticBlock, "CTA data offset above 127: no data blocks read");
        b.assign(std::begin(kMonitorDvMode), std::end(kMonitorDvMode));
        b[128 + 4] = uint8_t((b[128 + 4] & 0xe0) | 31); b[128 + 2] = 8; fixSum(1);   // first block claims 31 bytes, collection is 4
        const EdidCaps c2 = ParseEdid(b.data(), b.size());
        Check(c2.valid && !c2.staticBlock && !c2.dolbyVision, "data block longer than its collection: parse stops there");
        std::vector<uint8_t> g(512, 0xA5); Check(!ParseEdid(g.data(), g.size()).valid, "garbage: invalid");
        Check(Fnv1a64(reinterpret_cast<const uint8_t*>("a"), 1) == 0xaf63dc4c8601ec8cull, "FNV-1a 64 reference value for \"a\"");
        Check(Near(PqToNits(2081.0), 100, 2) && Near(PqToNits(3079.0), 1000, 10) && Near(PqToNits(4095.0), 10000, 1), "PQ codes 2081 / 3079 / 4095 -> 100 / 1000 / 10000 nits");
    }

    std::printf("decision\n");
    const Policy gated = [] { Policy p; p.gamingGatesPassed = true; return p; }(), ungated{};
    auto disp = [](const EdidCaps& e, bool gaming, Connector c) { DisplayState d; d.edid = e; d.caps.known = true; d.caps.hdr10plus = e.hdr10plus; d.caps.hdr10plusGaming = gaming; d.connector = c; d.windowsHdr = true; return d; };
    const DisplayState monitor = disp(mon, false, Connector::DisplayPort), monitorDv = disp(monDv, false, Connector::DisplayPort);
    const DisplayState tvGame = disp(tvOn, true, Connector::Hdmi), tvMovie = disp(tvOff, false, Connector::Hdmi);
    // row 1
    {
        const Route dv = Decide(TitleTier::DolbyVision, monitor, gated), plus = Decide(TitleTier::Hdr10Plus, monitor, gated), h = Decide(TitleTier::Hdr10, monitor, gated);
        Check(dv.wire == Wire::Hdr10Static && dv.dvPlayerLed && !dv.dvWireUnproven, "row 1 monitor HDR10 mode, DV title: player-led DV, HDR10 static");
        Check(plus.wire == Wire::Hdr10Static && plus.hdr10plusKeptForRenderer && !plus.hdr10plusSentAsHdr10, "row 1, HDR10+ title: kept for the renderer, HDR10 static");
        Check(h.wire == Wire::Hdr10Static && !h.dvPlayerLed && h.mapper == Mapper::Display, "row 1, HDR10 title: HDR10 static, display maps");
    }
    // row 2
    {
        const Route dv = Decide(TitleTier::DolbyVision, monitorDv, gated), h = Decide(TitleTier::Hdr10, monitorDv, gated);
        Check(dv.wire == Wire::Hdr10Static && dv.dvPlayerLed && dv.dvWireUnproven, "row 2 monitor DV mode, DV title: as row 1, DV wire flagged unproven");
        Check(h.wire == Wire::Hdr10Static && !h.dvWireUnproven, "row 2, HDR10 title: HDR10 static");
    }
    // row 3
    {
        const Route dv = Decide(TitleTier::DolbyVision, tvGame, gated), plus = Decide(TitleTier::Hdr10Plus, tvGame, gated), h = Decide(TitleTier::Hdr10, tvGame, gated);
        Check(dv.wire == Wire::Hdr10PlusGaming && dv.dvPlayerLed && dv.mapper == Mapper::None, "row 3 TV game mode, DV title: Gaming, DV reshaping only, no mapping of ours");
        Check(plus.wire == Wire::Hdr10PlusGaming && plus.mapper == Mapper::None && plus.reason == Reason::GamingEngaged, "row 3, HDR10+ title: Gaming, no mapping of ours (provisional, G7)");
        Check(h.wire == Wire::Hdr10PlusGaming, "row 3, HDR10 title: Gaming (un-clips HDR10 too)");
        Check(Decide(TitleTier::Hdr10Plus, tvGame, ungated).wire == Wire::Hdr10Static && Decide(TitleTier::Hdr10Plus, tvGame, ungated).reason == Reason::GamingNotGated, "row 3 before the gates pass: HDR10 static, reason not gated");
        Policy off = gated; off.gamingSetting = false;
        Check(Decide(TitleTier::Hdr10Plus, tvGame, off).wire == Wire::Hdr10Static && Decide(TitleTier::Hdr10Plus, tvGame, off).reason == Reason::GamingSettingOff, "row 3 with the Gaming setting off: HDR10 static");
    }
    // row 4
    {
        const Route dv = Decide(TitleTier::DolbyVision, tvMovie, gated), plus = Decide(TitleTier::Hdr10Plus, tvMovie, gated), h = Decide(TitleTier::Hdr10, tvMovie, gated);
        Check(dv.wire == Wire::Hdr10Static && dv.dvPlayerLed && !dv.dvWireUnproven, "row 4 TV game mode off, DV title: player-led DV, HDR10 static");
        Check(plus.wire == Wire::Hdr10Static && plus.hdr10plusSentAsHdr10 && plus.reason == Reason::NoGamingCaps, "row 4, HDR10+ title: sent as HDR10, reason no Gaming caps");
        Check(h.wire == Wire::Hdr10Static && h.mapper == Mapper::Display, "row 4, HDR10 title: HDR10 static, TV maps");
    }
    // row 5: HDR10+ video block, caps unknown (no NVAPI answer)
    {
        DisplayState d = tvMovie; d.caps = {};
        const Route plus = Decide(TitleTier::Hdr10Plus, d, gated);
        Check(plus.wire == Wire::Hdr10Static && plus.hdr10plusSentAsHdr10, "row 5 HDR10+ block, no Gaming caps known: HDR10 static, sent as HDR10");
        Check(Decide(TitleTier::DolbyVision, d, gated).dvPlayerLed, "row 5, DV title: player-led as row 1");
    }
    // row 6: an unknown display with Gaming caps (synthetic: the TV block without any model knowledge) follows row 3
    {
        DisplayState d = tvGame; d.edid.hash ^= 0x1234;
        Check(Decide(TitleTier::Hdr10Plus, d, gated).wire == Wire::Hdr10PlusGaming, "row 6 unknown display with Gaming caps + HDR10+ block, gates passed: Gaming");
        Check(Decide(TitleTier::Hdr10Plus, d, ungated).wire == Wire::Hdr10Static, "row 6, gates not passed: HDR10 static");
    }
    // row 7: DisplayPort never Gaming, even if caps claim it
    {
        DisplayState d = tvGame; d.connector = Connector::DisplayPort;
        const Route r = Decide(TitleTier::Hdr10Plus, d, gated);
        Check(r.wire == Wire::Hdr10Static && r.reason == Reason::DisplayPort, "row 7 DisplayPort with Gaming caps: HDR10 static, reason DisplayPort");
        Check(Decide(TitleTier::Hdr10, monitor, gated).reason == Reason::DisplayPort, "row 7 monitor on DisplayPort: reason DisplayPort");
    }
    // row 8: HDR off wins over everything
    {
        DisplayState d = tvGame; d.windowsHdr = false;
        Check(Decide(TitleTier::DolbyVision, d, gated).wire == Wire::SdrToneMap && Decide(TitleTier::Hdr10Plus, d, gated).reason == Reason::HdrOff, "row 8 HDR off with Gaming caps: SDR tone map");
        DisplayState m = monitorDv; m.windowsHdr = false;
        Check(Decide(TitleTier::Hdr10, m, gated).wire == Wire::SdrToneMap, "row 8 HDR off on the DV-mode monitor: SDR tone map");
    }
    // row 9: AMD / Intel
    {
        for (GpuVendor g : { GpuVendor::Amd, GpuVendor::Intel, GpuVendor::Unknown }) {
            Policy p = gated; p.gpu = g;
            const Route r = Decide(TitleTier::Hdr10Plus, tvGame, p);
            Check(r.wire == Wire::Hdr10Static && r.reason == Reason::NotNvidia && Decide(TitleTier::DolbyVision, tvGame, p).dvPlayerLed,
                  std::string("row 9 ") + (g == GpuVendor::Amd ? "AMD" : g == GpuVendor::Intel ? "Intel" : "unknown GPU") + ": HDR10 static, DV player-led");
        }
    }
    // rows 10 / 11
    {
        for (Os o : { Os::MacOs, Os::Linux }) {
            Policy p = gated; p.os = o;
            const Route r = Decide(TitleTier::DolbyVision, tvGame, p);
            Check(r.wire == Wire::Hdr10Static && r.dvPlayerLed && r.reason == Reason::NonWindows, std::string(o == Os::MacOs ? "row 10 macOS" : "row 11 Linux") + ": player-led DV, HDR10 static");
        }
    }
    // row 12: refused, or caps / EDID / id disagree
    {
        DisplayState d = tvGame; d.gamingRefused = true;
        Check(Decide(TitleTier::Hdr10Plus, d, gated).wire == Wire::Hdr10Static && Decide(TitleTier::Hdr10Plus, d, gated).reason == Reason::GamingRefused, "row 12 Gaming refused (in use): HDR10 static, as row 4");
        d = tvGame; d.edid = mon;   // caps claim Gaming, EDID has no HDR10+ block
        Check(Decide(TitleTier::Hdr10Plus, d, gated).reason == Reason::CapsDisagree, "row 12 Gaming caps without an HDR10+ block in the EDID: caps disagree");
        d = tvGame; d.idsAgree = false;
        Check(Decide(TitleTier::Hdr10Plus, d, gated).wire == Wire::Hdr10Static && Decide(TitleTier::Hdr10Plus, d, gated).reason == Reason::CapsDisagree, "row 12 active monitor id does not match: caps disagree");
        d = tvGame; d.connector = Connector::Unknown;
        Check(Decide(TitleTier::Hdr10Plus, d, gated).reason == Reason::CapsDisagree, "row 12 Gaming caps on an unknown connector: caps disagree");
        d = tvGame; d.postEngageMismatch = true;
        Check(Decide(TitleTier::Hdr10Plus, d, gated).wire == Wire::Hdr10Static, "rule g: post-engage mismatch releases to HDR10 static");
        d = tvGame; d.caps.known = false;
        Check(Decide(TitleTier::Hdr10Plus, d, gated).wire == Wire::Hdr10Static, "caps unknown (read failed): never Gaming");
        // precedence: refused + disagree -> disagree first (cross-check before anything else)
        d = tvGame; d.gamingRefused = true; d.idsAgree = false;
        Check(Decide(TitleTier::Hdr10Plus, d, gated).reason == Reason::CapsDisagree, "precedence: caps disagree before refused");
    }
    // settings and other titles
    {
        Policy p = gated; p.output = HdrOutputSetting::Hdr10Only;
        Check(Decide(TitleTier::Hdr10Plus, tvGame, p).wire == Wire::Hdr10Static && Decide(TitleTier::Hdr10Plus, tvGame, p).reason == Reason::Hdr10OnlySetting, "setting HDR10 only: HDR10 static even with Gaming");
        Check(Decide(TitleTier::Hlg, tvMovie, gated).wire == Wire::Hdr10Static && !Decide(TitleTier::Hlg, tvMovie, gated).dvPlayerLed, "HLG title: unchanged route (no tier work)");
        Check(Decide(TitleTier::Sdr, monitor, gated).wire == Wire::Hdr10Static, "SDR title on an HDR display: HDR wire as today");
        Check(Decide(TitleTier::Sdr, tvGame, gated).wire == Wire::Hdr10Static && Decide(TitleTier::Sdr, tvGame, gated).reason == Reason::NotHdrTitle, "SDR title on the TV in game mode, gates passed: never Gaming");
        Check(Decide(TitleTier::Hlg, tvGame, gated).wire == Wire::Hdr10Static && Decide(TitleTier::Hlg, tvGame, gated).reason == Reason::NotHdrTitle, "HLG title on the TV in game mode, gates passed: never Gaming");
    }
    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
