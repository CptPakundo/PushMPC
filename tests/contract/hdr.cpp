// logic_test module "hdr": the HDR tier rules (logic/hdr) and their Windows / NVIDIA adapters against fakes, moved
// unchanged from the three HDR test programs (tier: parser + route decision on anonymised EDIDs, hdr_edids.inc; watch:
// the 1.5 s debounce and the change lines, injected time; gaming: every engage/release transition against a scripted
// fake driver, crash records in a temp folder it creates and removes) and the side data trace + Dolby Vision RPU rule rows
// (logic/hdr/side_trace.h) from auto_test. CPU only; no display, driver or registry is touched.
// Tools (read-only on the real system, never run by the checks):
//   logic_test --tool hdr_edid <file.bin>...        parse and print EDID files (a local cross-check of real reads)
//   logic_test --tool hdr_watch [--live <s>] [--dump <folder>]   the active displays' EDIDs, then the watcher for <s>
//   logic_test --tool hdr_gaming_dry                per display: connector, driver id, HDR caps, mode, EDIDs (no switch)
// Built with PM_NVAPI_SDK (local only), the NVAPI layout mirrors are checked against the official SDK header.
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "logic_test.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>
#include "../../logic/hdr/tier.h"
#include "../../platform/display/hdr_watch.h"

#include "../../platform/os/crash_store.h"
#include "../../platform/store/own_root.h"
#include "../../platform/gpu/nvidia/hdr_gaming.h"
#include "../../logic/hdr/side_trace.h"
#include "../../logic/hdr/tier_host.h"
#include <shlobj.h>   // the data-root row reads the known folder itself (SHGetKnownFolderPath)
#ifdef PM_NVAPI_SDK
#include <nvapi.h>
#endif
#include "hdr_edids.inc"

using namespace pm::hdr;
static logic_test::Counts* g_hdr = nullptr;   // the running module's (or tool's) counts
static void Check(bool ok, const std::string& what) { logic_test::Report(*g_hdr, ok, what.c_str(), __FILE__, __LINE__); }

namespace tier_t {
template <size_t N> static EdidCaps P(const unsigned char (&a)[N]) { return ParseEdid(a, N); }
static void Print(const char* name, const EdidCaps& c)
{
    std::printf("%s: valid %d blocks %d ext %d eeodb %d bad %d | static %d eotf sdr%d pq%d hlg%d max %.1f fall %.1f | hdr10+ %d app %d peak %d ff %d | dv %d v%d if %d minPq %d maxPq %d (%.0f nits) | hf %d allm %d | hash %016llx\n",
        name, c.valid, c.blocks, c.declaredExt, c.eeodb, c.badChecksums, c.staticBlock, c.eotfSdr, c.eotfPq, c.eotfHlg, c.maxNits, c.maxFallNits,
        c.hdr10plus, c.hdr10plusAppVersion, c.hdr10plusPeakIndex, c.hdr10plusFullFramePeakIndex, c.dolbyVision, c.dvVersion, c.dvInterface,
        c.dvTargetMinPq, c.dvTargetMaxPq, c.dvTargetMaxNits, c.hfVsdb, c.allm, (unsigned long long)c.hash);
}
static bool Near(double a, double b, double tol) { return a > b - tol && a < b + tol; }

static void Checks()
{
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

    std::printf("the kinds of Dolby Vision a screen takes\n");
    {
        // the monitor's block with other first bytes: version, the third byte (version 2: its interface), the fourth (version 1: low latency)
        const auto kind = [](int first, int third, int fourth) {
            std::vector<uint8_t> b(std::begin(kMonitorDvMode), std::end(kMonitorDvMode));
            const uint8_t oui[] = { 0x01, 0x46, 0xD0, 0x00 };
            const auto at = std::search(b.begin() + 128, b.end(), std::begin(oui), std::end(oui)); if (at == b.end()) return EdidCaps{};
            const size_t v = size_t(at - b.begin()) + 4, ext = v / 128 * 128;
            b[v] = uint8_t(first); b[v + 2] = uint8_t(third); b[v + 3] = uint8_t(fourth);
            unsigned sum = 0; for (size_t i = ext; i < ext + 127; ++i) sum += b[i];
            b[ext + 127] = uint8_t(0 - sum); return ParseEdid(b.data(), b.size()); };
        const struct { const char* what; int first, third, fourth; bool standard, lowLatency; } kinds[] = {
            { "version 0", 0x04, 0x5d, 0, true, false }, { "version 1", 0x26, 0x03, 0x90, true, false }, { "version 1 with low latency", 0x26, 0x03, 0x91, true, true },
            { "version 2, interface 0", 0x4c, 0x5c, 0x89, false, true }, { "version 2, interface 1 (the monitor)", 0x4c, 0x5d, 0x89, false, true },
            { "version 2, interface 2", 0x4c, 0x5e, 0x89, true, true }, { "version 2, interface 3", 0x4c, 0x5f, 0x89, true, true } };
        for (const auto& k : kinds) { const EdidCaps c = kind(k.first, k.third, k.fourth); Check(c.dolbyVision && c.dvStandard == k.standard && c.dvLowLatency == k.lowLatency, std::string("Dolby Vision ") + k.what + (k.standard ? ": the film's data in the signal" : "") + (k.lowLatency ? ": low latency" : "")); }
        Check(monDv.dvLowLatency && !monDv.dvStandard && !mon.dvLowLatency && !mon.dvStandard && !tvOn.dvStandard, "the monitor in Dolby mode: low latency only; without a block: neither");
        for (int meta = -1; meta < 5; ++meta) for (int eotf = 0; eotf < 2; ++eotf) {
            const Sent want = meta == 3 ? Sent::DolbyVision : meta == 2 ? Sent::Hdr10Plus : meta == 1 ? Sent::Hdr10 : meta == 0 ? eotf ? Sent::Hdr10 : Sent::Sdr : Sent::Unknown;
            Check(SentOf(meta, eotf) == want, "Windows' numbers " + std::to_string(meta) + ", " + std::to_string(eotf)); }
    }

    std::printf("decision\n");
    const Policy gated = [] { Policy p; p.gamingGatesPassed = true; return p; }(), ungated{};
    auto disp = [](const EdidCaps& e, bool gaming, Connector c) { DisplayState d; d.edid = e; d.caps.known = true; d.caps.hdr10plus = e.hdr10plus; d.caps.hdr10plusGaming = gaming; d.connector = c; d.windowsHdr = true; return d; };
    const DisplayState monitor = disp(mon, false, Connector::DisplayPort), monitorDv = disp(monDv, false, Connector::DisplayPort);
    const DisplayState tvGame = disp(tvOn, true, Connector::Hdmi), tvMovie = disp(tvOff, false, Connector::Hdmi);
    // row 1
    {
        const Route dv = Decide(TitleTier::DolbyVision, monitor, gated), plus = Decide(TitleTier::Hdr10Plus, monitor, gated), h = Decide(TitleTier::Hdr10, monitor, gated);
        Check(dv.wire == Wire::Hdr10Static && dv.dvPlayerLed && dv.dolby == DolbyOut::NotAsked, "row 1 monitor HDR10 mode, DV title: player-led DV, HDR10 static");
        Check(plus.wire == Wire::Hdr10Static && plus.hdr10plusKeptForRenderer && !plus.hdr10plusSentAsHdr10, "row 1, HDR10+ title: kept for the renderer, HDR10 static");
        Check(h.wire == Wire::Hdr10Static && !h.dvPlayerLed && h.mapper == Mapper::Display, "row 1, HDR10 title: HDR10 static, display maps");
    }
    // row 2
    {
        const Route dv = Decide(TitleTier::DolbyVision, monitorDv, gated), h = Decide(TitleTier::Hdr10, monitorDv, gated);
        Check(dv.wire == Wire::Hdr10Static && dv.dvPlayerLed && dv.dolby == DolbyOut::NotAsked, "row 2 monitor DV mode, Windows says nothing: as row 1, no word");
        Check(h.wire == Wire::Hdr10Static && h.dolby == DolbyOut::NotAsked, "row 2, HDR10 title: HDR10 static");
        for (TitleTier t : { TitleTier::Sdr, TitleTier::Hlg, TitleTier::Hdr10, TitleTier::Hdr10Plus, TitleTier::DolbyVision }) for (Sent s : { Sent::Sdr, Sent::Hdr10, Sent::Hdr10Plus, Sent::DolbyVision })
            for (GpuVendor g : { GpuVendor::Nvidia, GpuVendor::Amd, GpuVendor::Intel }) for (Connector c : { Connector::DisplayPort, Connector::Hdmi, Connector::Internal }) {
                DisplayState d = monitorDv; d.sent = s; d.connector = c; Policy p = gated; p.gpu = g;
                DisplayState silent = d; silent.sent = Sent::Unknown;
                const Route r = Decide(t, d, p), was = Decide(t, silent, p); const bool byWindows = s == Sent::DolbyVision, film = t == TitleTier::DolbyVision;
                Check(byWindows ? r.wire == Wire::DolbyVision && r.mapper == Mapper::Source && r.reason == Reason::DolbyByWindows && r.dolby == DolbyOut::ByWindows && r.dvPlayerLed == film
                                : r.wire == was.wire && r.reason == was.reason && r.mapper == was.mapper && r.dolby == (film ? DolbyOut::Hdr10Instead : DolbyOut::NotAsked),
                      std::string("row 2, Windows sends ") + std::to_string(int(s)) + ", " + TitleText(t) + (byWindows ? ": Dolby Vision goes out, whatever plays, card and cable" : ": as before, a word for a Dolby Vision title only")); }
        DisplayState box = monitorDv; box.edid.dvLowLatency = false; box.edid.dvStandard = true;
        Check(Decide(TitleTier::DolbyVision, box, gated).dolby == DolbyOut::StandardOnly && Decide(TitleTier::DolbyVision, box, gated).wire == Wire::Hdr10Static && Decide(TitleTier::Hdr10, box, gated).dolby == DolbyOut::NotAsked,
              "row 2, a screen that wants the film's data in the signal: HDR10, and why");
        DisplayState both = tvGame; both.edid.dolbyVision = both.edid.dvLowLatency = true; both.sent = Sent::DolbyVision;
        Check(Decide(TitleTier::Hdr10Plus, both, gated).wire == Wire::DolbyVision, "row 2 before row 3: a TV Windows sends Dolby Vision is never switched to HDR10+ Gaming");
    }
    // row 3
    {
        const Route dv = Decide(TitleTier::DolbyVision, tvGame, gated), plus = Decide(TitleTier::Hdr10Plus, tvGame, gated), h = Decide(TitleTier::Hdr10, tvGame, gated);
        Check(dv.wire == Wire::Hdr10PlusGaming && dv.dvPlayerLed && dv.mapper == Mapper::None, "row 3 TV game mode, DV title: Gaming, DV reshaping only, no mapping of ours");
        Check(plus.wire == Wire::Hdr10PlusGaming && plus.mapper == Mapper::None && plus.reason == Reason::GamingEngaged, "row 3, HDR10+ title: Gaming, no mapping of ours (provisional, G7)");
        Check(h.wire == Wire::Hdr10PlusGaming, "row 3, HDR10 title: Gaming (un-clips HDR10 too)");
        for (int i = 0; i < 16; ++i) {   // every mix of what a host can tell: an HLG or SDR picture stays that, Dolby Vision before HDR10+ before HDR10
            const bool pq = i & 1, hlg = !pq && (i & 2), plus = i & 4, dv = i & 8;
            const TitleTier want = hlg ? TitleTier::Hlg : !pq ? TitleTier::Sdr : dv ? TitleTier::DolbyVision : plus ? TitleTier::Hdr10Plus : TitleTier::Hdr10;
            Check(TitleOf(pq, hlg, plus, dv) == want, ("title of pq " + std::to_string(pq) + " hlg " + std::to_string(hlg) + " hdr10+ " + std::to_string(plus) + " dv " + std::to_string(dv)).c_str());
        }
        Check(Decide(TitleTier::Hdr10Plus, tvGame, ungated).wire == Wire::Hdr10Static && Decide(TitleTier::Hdr10Plus, tvGame, ungated).reason == Reason::GamingNotGated, "row 3 before the gates pass: HDR10 static, reason not gated");
        Policy off = gated; off.gamingSetting = false;
        Check(Decide(TitleTier::Hdr10Plus, tvGame, off).wire == Wire::Hdr10Static && Decide(TitleTier::Hdr10Plus, tvGame, off).reason == Reason::GamingSettingOff, "row 3 with the Gaming setting off: HDR10 static");
    }
    // row 4
    {
        const Route dv = Decide(TitleTier::DolbyVision, tvMovie, gated), plus = Decide(TitleTier::Hdr10Plus, tvMovie, gated), h = Decide(TitleTier::Hdr10, tvMovie, gated);
        Check(dv.wire == Wire::Hdr10Static && dv.dvPlayerLed && dv.dolby == DolbyOut::NotAsked, "row 4 TV game mode off, DV title: player-led DV, HDR10 static");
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
        DisplayState m = monitorDv; m.windowsHdr = false; m.sent = Sent::DolbyVision;
        Check(Decide(TitleTier::Hdr10, m, gated).wire == Wire::SdrToneMap && Decide(TitleTier::DolbyVision, m, gated).dolby == DolbyOut::NotAsked, "row 8 HDR off on the DV-mode monitor: SDR tone map");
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
}
}  // namespace tier_t

namespace watch_t {
template <size_t N> static TierRecord Rec(const char* key, const char* inst, const unsigned char (&a)[N], bool hdr)
{
    TierRecord r; r.key = key; r.instance = inst; r.edidRead = true; r.edid = ParseEdid(a, N); r.windowsHdr = hdr;
    return r;
}
static bool Has(const std::vector<std::string>& v, const char* s) { for (const auto& l : v) if (l.find(s) != std::string::npos) return true; return false; }

static void Synthetic()
{
    std::printf("debounce\n");
    {
        Debounce d;
        Check(!d.Pending() && !d.Due(10000) && d.WaitMs(0) == -1, "idle: nothing pending, never due");
        d.Event(WatchEvent::MonitorRemoval, 1000); d.Event(WatchEvent::MonitorArrival, 1600); d.Event(WatchEvent::DisplayChange, 2400);
        Check(d.Pending() && d.WaitMs(2400) == 1500, "burst: waits 1.5 s from the last event");
        Check(!d.Due(2500) && !d.Due(3899), "burst: not due before 1.5 s after the last event");
        unsigned m = 0; int n = 0;
        Check(d.Due(3900, &m, &n), "burst: due at exactly 1.5 s after the last event");
        Check(n == 3 && m == (unsigned(WatchEvent::MonitorRemoval) | unsigned(WatchEvent::MonitorArrival) | unsigned(WatchEvent::DisplayChange)), "burst: one decision carries all 3 events and their kinds");
        Check(!d.Due(3901) && !d.Due(99999) && !d.Pending(), "burst: decided once, then quiet");
        Check(EventMaskText(m) == "arrival+removal+display-change", "event text lists the kinds");
    }
    {
        Debounce d; int decisions = 0;
        for (int64_t t = 0; t <= 6000; t += 1000) d.Event(WatchEvent::PollChange, t);   // events every 1 s keep it waiting
        for (int64_t t = 0; t <= 6000; t += 100) decisions += d.Due(t);
        Check(decisions == 0, "events closer than 1.5 s keep the decision waiting");
        for (int64_t t = 6100; t <= 9000; t += 100) decisions += d.Due(t);
        Check(decisions == 1, "then one decision once quiet");
    }
    {
        Debounce d; int decisions = 0;
        d.Event(WatchEvent::DisplayChange, 0); for (int64_t t = 0; t < 3000; t += 50) decisions += d.Due(t);
        d.Event(WatchEvent::DisplayChange, 5000); for (int64_t t = 5000; t < 8000; t += 50) decisions += d.Due(t);
        Check(decisions == 2, "two separate bursts: two decisions");
    }

    std::printf("change lines\n");
    const auto words = [](TitleTier t) { return [t](const TierRecord& r) { DisplayState s; s.edid = r.edid; s.windowsHdr = r.windowsHdr; s.connector = Connector::Hdmi; return RouteText(Decide(t, s, {})); }; };
    const auto note = words(TitleTier::Hdr10);
    const TierRecord monHdr = Rec("a:1", "MON\\1", kMonitorHdr10Mode, true), monDv = Rec("a:1", "MON\\1", kMonitorDvMode, true);
    const TierRecord tvOn = Rec("a:2", "TVGAME\\1", kTvGameModeOn, true), tvOff = Rec("a:2", "TVPLAIN\\1", kTvGameModeOff, true);
    Check(monHdr.edid.valid && monDv.edid.valid && tvOn.edid.valid && tvOff.edid.valid, "fakes parse valid");
    {
        auto l = ChangeLines({ monHdr }, { monHdr }, note);
        Check(l.empty(), "same hash, same device: no change line");
    }
    {
        auto l = ChangeLines({ monHdr }, { monDv }, note);
        Check(l.size() == 1 && Has(l, "EDID changed") && Has(l, "->"), "monitor menu switch (same device, new EDID): one 'EDID changed' line");
        Check(Has(l, "dv 1") && Has(l, "dv 0"), "the line shows old (no DV) and new (DV) tiers");
        Check(monHdr.edid.hash != monDv.edid.hash, "the two monitor modes hash differently");
    }
    {
        TierRecord a = monDv, b = monDv; a.sent = Sent::Hdr10; b.sent = Sent::DolbyVision;
        const auto l = ChangeLines({ a }, { b }, note);
        Check(l.size() == 1 && Has(l, "signal changed") && Has(l, "sends HDR10 ->") && Has(l, "sends Dolby Vision"), "Windows changes what it sends: one 'signal changed' line");
    }
    {
        auto l = ChangeLines({ monHdr, tvOff }, { monHdr, tvOn }, words(TitleTier::Hdr10Plus));
        Check(l.size() == 1 && Has(l, "device changed") && Has(l, "display a:2"), "TV mode switch (new device node on the same target): one 'device changed' line");
        Check(Has(l, "hdr10+ 1") && Has(l, "allm 1"), "new TV record shows HDR10+ and ALLM");
        Check(Has(l, "no Gaming caps"), "logged route: no caps known -> HDR10 static, no Gaming caps");
    }
    {
        auto l = ChangeLines({ monHdr, tvOn }, { monHdr }, note);
        Check(l.size() == 1 && Has(l, "gone"), "display gone: one 'gone' line");
        auto l2 = ChangeLines({ monHdr }, { monHdr, tvOn }, note);
        Check(l2.size() == 1 && Has(l2, "new display"), "display arrives: one 'new display' line");
    }
    {
        TierRecord off = monHdr; off.windowsHdr = false;
        auto l = ChangeLines({ monHdr }, { off }, note);
        Check(l.size() == 1 && Has(l, "HDR off") && Has(l, "SDR tone map"), "poll-detected HDR flip: 'HDR off' line, route SDR tone map");
    }
    {
        TierRecord noEdid = monHdr; noEdid.edidRead = false; noEdid.edid = EdidCaps{};
        auto l = ChangeLines({ monHdr }, { noEdid }, note);
        Check(l.size() == 1 && Has(l, "no EDID"), "EDID unreadable: logged as 'no EDID', never guessed");
    }
    {
        auto l = ChangeLines({}, {}, note);
        Check(l.empty(), "no displays before and after: nothing");
    }
}

#ifdef _WIN32
// display device nodes in the registry (present or not) whose hardware key holds an EDID: read-only, for the count only
static int RegistryEdidNodes(int* presentOut)
{
    ULONG len = 0; int withEdid = 0, present = 0;
    if (CM_Get_Device_ID_List_SizeW(&len, L"DISPLAY", CM_GETIDLIST_FILTER_ENUMERATOR) != CR_SUCCESS || !len) return -1;
    std::vector<wchar_t> buf(len);
    if (CM_Get_Device_ID_ListW(L"DISPLAY", buf.data(), len, CM_GETIDLIST_FILTER_ENUMERATOR) != CR_SUCCESS) return -1;
    for (const wchar_t* id = buf.data(); *id; id += wcslen(id) + 1) {
        DEVINST dev = 0; bool isPresent = true;
        if (CM_Locate_DevNodeW(&dev, const_cast<wchar_t*>(id), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) {
            isPresent = false;
            if (CM_Locate_DevNodeW(&dev, const_cast<wchar_t*>(id), CM_LOCATE_DEVNODE_PHANTOM) != CR_SUCCESS) continue;
        }
        HKEY key = nullptr;
        if (CM_Open_DevNode_Key(dev, KEY_READ, 0, RegDisposition_OpenExisting, &key, CM_REGISTRY_HARDWARE) != CR_SUCCESS || !key) continue;
        DWORD bytes = 0, vt = 0;
        if (RegQueryValueExW(key, L"EDID", nullptr, &vt, nullptr, &bytes) == ERROR_SUCCESS && bytes >= 128) { ++withEdid; present += isPresent; }
        RegCloseKey(key);
    }
    if (presentOut) *presentOut = present;
    return withEdid;
}

static void Live(int seconds, const char* dump)
{
    std::printf("live (read-only)\n");
    const auto act = ReadActiveDisplays();
    int read = 0, valid = 0, badSums = 0;
    for (size_t i = 0; i < act.size(); ++i) {
        const auto& a = act[i];
        read += a.record.edidRead; valid += a.record.edidRead && a.record.edid.valid; badSums += a.record.edid.badChecksums;
        std::printf("  active %s: %s, %zu bytes, %s, %s\n", a.record.key.c_str(), a.how.c_str(), a.edid.size(), TiersText(a.record).c_str(), a.record.windowsHdr ? "HDR on" : "HDR off");
        if (dump && !a.edid.empty()) {
            const std::string fn = std::string(dump) + "/active-edid-" + std::to_string(i) + ".bin";
            if (FILE* f = std::fopen(fn.c_str(), "wb")) { std::fwrite(a.edid.data(), 1, a.edid.size(), f); std::fclose(f); }
        }
    }
    int present = 0; const int nodes = RegistryEdidNodes(&present);
    std::printf("  active displays %zu, EDIDs read %d, valid %d, bad checksums %d; registry display nodes with an EDID %d (present %d)\n", act.size(), read, valid, badSums, nodes, present);
    Check(!act.empty() && read == int(act.size()), "every active display gave an EDID from its present node");
    Check(valid == read && badSums == 0, "every active EDID parses valid, all checksums OK");
    Check(nodes >= present && present >= read, "registry nodes >= present nodes >= active reads");

    DisplayWatcher w; int lines = 0;
    std::mutex mu;
    const bool ok = w.Start({ [&](const std::string& l) { std::lock_guard<std::mutex> lk(mu); ++lines; std::printf("  [watch] %s\n", l.c_str()); std::fflush(stdout); } });
    Check(ok, "watcher started (hidden window created, never shown)");
    Check(w.CmRegistered(), "monitor arrival/removal notification registered");
    Sleep(DWORD(seconds) * 1000);
    // the event path end to end: three poll notes (posted to the watcher's own hidden window) -> one decision 1.5 s later
    const int before = w.Decisions(), linesBefore = lines;
    for (int i = 0; i < 3; ++i) { w.NotePoll(); Sleep(200); }
    Sleep(2500);
    Check(w.Decisions() == before + 1, "3 poll notes 200 ms apart: one debounced decision");
    Check(lines > linesBefore, "the decision was logged");
    const int decisions = w.Decisions();
    w.Stop();
    std::printf("  watcher: %d decisions (start snapshot included), %d log lines in %d s\n", decisions, lines, seconds);
    Check(decisions >= 1, "watcher took its start snapshot");
}
#endif

}  // namespace watch_t

namespace gaming_t {

// One driver shared by every "instance"; each instance talks to it through its own view (owner tag).
struct FakeDriver {
    struct Disp { uint32_t id; GpuHdrCaps caps; OutputMode os = OutputMode::Hdr10; OutputMode mode = OutputMode::Hdr10; uint32_t owner = 0; uint64_t edid = 0x1111; bool present = true; };
    std::map<std::string, Disp> d;     // by GDI name
    std::vector<std::string> log;      // every call, in order
    int sets = 0;
    bool readBackLies = false;         // post-engage read-back says HDR10 (rule g)
    bool setLeavesValue = false;       // the switch call does not hand back the previous mode (leaves the in value)
    int handBack = -1;                 // >= 0: the switch call hands back this raw value
    Disp* ById(uint32_t id) { for (auto& [n, x] : d) if (x.id == id && x.present) return &x; return nullptr; }
};
struct FakeView : IGamingBackend {
    FakeDriver& f; uint32_t owner;
    FakeView(FakeDriver& fd, uint32_t o) : f(fd), owner(o) {}
    bool Available() override { return true; }
    Status DisplayIdFor(const std::string& g, uint32_t& id) override
    {
        f.log.push_back("id " + g);
        auto it = f.d.find(g);
        if (it == f.d.end() || !it->second.present) return Status::NotFound;
        id = it->second.id; return Status::Ok;
    }
    Status GetCaps(uint32_t id, GpuHdrCaps& c) override { auto* x = f.ById(id); if (!x) return Status::NotFound; c = x->caps; return Status::Ok; }
    Status GetOutputMode(uint32_t id, OutputMode& m) override
    {
        f.log.push_back("get " + std::to_string(id));
        auto* x = f.ById(id); if (!x) return Status::NotFound;
        m = (f.readBackLies && x->mode == OutputMode::Hdr10PlusGaming) ? OutputMode::Hdr10 : x->mode; return Status::Ok;
    }
    Status SetOutputMode(uint32_t id, OutputMode& m) override
    {
        ++f.sets; f.log.push_back("set " + std::to_string(id) + " " + std::to_string(int(m)));
        auto* x = f.ById(id); if (!x) return Status::NotFound;
        if (x->owner && x->owner != owner) return Status::ResourceInUse;
        const OutputMode before = x->mode;
        x->mode = m; x->owner = (m == x->os) ? 0 : owner;
        if (!f.setLeavesValue) m = before;
        if (f.handBack >= 0) m = OutputMode(f.handBack);
        return Status::Ok;
    }
    Status GetEdidHash(uint32_t id, uint64_t& h) override { auto* x = f.ById(id); if (!x) return Status::NotFound; h = x->edid; return Status::Ok; }
};
static GpuHdrCaps GamingCaps() { GpuHdrCaps c; c.known = true; c.hdr10plus = true; c.hdr10plusGaming = true; return c; }
static FakeDriver OneTv()
{
    FakeDriver f; f.d["\\\\.\\DISPLAY1"] = { 7, GamingCaps() };
    return f;
}
static const std::string K = "0000000000001234:1", G = "\\\\.\\DISPLAY1";
static int Count(const std::vector<std::string>& v, const char* p) { int n = 0; for (auto& s : v) n += s.rfind(p, 0) == 0; return n; }

static void Fake()
{
    std::printf("identity: engage then release\n");
    {
        FakeDriver f = OneTv(); FakeView v(f, 100); MemoryCrashStore s; GamingController c(v, s, 100);
        Check(c.Apply(K, G, 0x1111, true, 0) == Outcome::Engaged, "engage on a Gaming-capable display: engaged");
        Check(f.d[G].mode == OutputMode::Hdr10PlusGaming && f.d[G].owner == 100, "driver now in HDR10+ Gaming, owned by us");
        Check(c.Find(K)->prior == OutputMode::Hdr10, "restore target = the mode the switch call returned (HDR10)");
        Check(s.recs.size() == 1 && s.recs[0].prior == OutputMode::Hdr10 && s.recs[0].ownerPid == 100, "crash record held while engaged (prior HDR10, owner)");
        Check(c.Apply(K, G, 0x1111, true, 500) == Outcome::None && f.sets == 1, "engage again while engaged: no call");
        Check(c.Apply(K, G, 0x1111, false, 600) == Outcome::Released, "release: released");
        Check(f.d[G].mode == OutputMode::Hdr10 && f.d[G].owner == 0, "driver back to exactly HDR10, override freed");
        Check(s.recs.empty(), "crash record cleared on release");
        const std::vector<std::string> want = { "id " + G, "get 7", "set 7 2", "get 7", "set 7 1" };
        Check(f.log == want, "call sequence: id, get, set Gaming, re-check get, set back");
    }
    std::printf("crash record written before the switch\n");
    {
        FakeDriver f = OneTv(); MemoryCrashStore s;
        struct Spy : FakeView { MemoryCrashStore& s; bool seen = false; Spy(FakeDriver& f, MemoryCrashStore& s) : FakeView(f, 1), s(s) {}
            Status SetOutputMode(uint32_t id, OutputMode& m) override { if (m == OutputMode::Hdr10PlusGaming) seen = !s.recs.empty(); return FakeView::SetOutputMode(id, m); } } v(f, s);
        GamingController c(v, s, 1);
        c.Apply(K, G, 0x1111, true, 0);
        Check(v.seen, "a record existed when the Gaming switch was called");
    }
    std::printf("prior mode comes from the switch call, not the earlier read\n");
    {
        FakeDriver f = OneTv(); f.d[G].mode = OutputMode::Sdr; f.d[G].os = OutputMode::Sdr;
        FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        c.Apply(K, G, 0x1111, true, 0);
        Check(c.Find(K)->prior == OutputMode::Sdr && s.recs[0].prior == OutputMode::Sdr, "SDR before -> restore target SDR");
        c.Apply(K, G, 0x1111, false, 100);
        Check(f.d[G].mode == OutputMode::Sdr, "released back to SDR");
    }
    std::printf("two instances: the second gets RESOURCE_IN_USE (row 12)\n");
    {
        FakeDriver f = OneTv(); FakeView v1(f, 1), v2(f, 2); MemoryCrashStore s; GamingController a(v1, s, 1), b(v2, s, 2);
        Check(a.Apply(K, G, 0x1111, true, 0) == Outcome::Engaged, "instance 1 engages");
        Check(b.Apply(K, G, 0x1111, true, 0) == Outcome::Refused, "instance 2: refused");
        Check(b.Find(K)->state == SlotState::Refused, "instance 2 slot: refused");
        DisplayState ds; ds.windowsHdr = true; ds.connector = Connector::Hdmi; ds.caps = GamingCaps(); ds.edid.hdr10plus = true;
        Policy p; p.gamingGatesPassed = true;
        Check(Decide(TitleTier::Hdr10Plus, b.Annotate(ds, K), p).reason == Reason::GamingRefused, "Decide on instance 2 -> GamingRefused (row 12)");
        Check(Decide(TitleTier::Hdr10Plus, a.Annotate(ds, K), p).wire == Wire::Hdr10PlusGaming, "Decide on instance 1 -> still Gaming");
        Check(s.recs.size() == 1 && s.recs[0].ownerPid == 1, "only instance 1's crash record remains");
        const int setsBefore = f.sets;
        Check(b.Apply(K, G, 0x1111, false, 100) == Outcome::None && b.Stop(200) == 0, "instance 2 release + stop: nothing to undo");
        Check(f.sets == setsBefore && f.d[G].mode == OutputMode::Hdr10PlusGaming, "instance 2 made no switch call; instance 1 still engaged");
        a.Stop(300);
        Check(f.d[G].mode == OutputMode::Hdr10 && s.recs.empty(), "instance 1 stop: HDR10 back, record cleared");
    }
    std::printf("flap hold (2 s) delays engages only\n");
    {
        FakeDriver f = OneTv(); FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        c.Apply(K, G, 0x1111, true, 10000);
        Check(c.Apply(K, G, 0x1111, false, 10500) == Outcome::Released, "release 0.5 s after engage: not held");
        Check(c.Apply(K, G, 0x1111, true, 11000) == Outcome::Held, "re-engage 0.5 s after release: held");
        Check(c.Apply(K, G, 0x1111, true, 12400) == Outcome::Held, "re-engage 1.9 s after release: held");
        Check(c.Apply(K, G, 0x1111, true, 12500) == Outcome::Engaged, "re-engage 2.0 s after release: engaged");
        Check(f.sets == 3, "3 switch calls in total (engage, release, engage)");
    }
    std::printf("post-engage re-check (rule g)\n");
    {
        FakeDriver f = OneTv(); f.readBackLies = true; FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        Check(c.Apply(K, G, 0x1111, true, 0) == Outcome::Mismatch, "read-back not Gaming: mismatch");
        Check(f.d[G].mode == OutputMode::Hdr10 && s.recs.empty() && c.Find(K)->state == SlotState::Idle, "switched back at once, record cleared, idle");
        DisplayState ds; ds.windowsHdr = true; ds.connector = Connector::Hdmi; ds.caps = GamingCaps(); ds.edid.hdr10plus = true;
        Policy p; p.gamingGatesPassed = true;
        Check(Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).reason == Reason::CapsDisagree, "Decide after the mismatch -> CapsDisagree");
    }
    {
        FakeDriver f = OneTv(); FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        Check(c.Apply(K, G, 0x2222, true, 0) == Outcome::Mismatch && f.d[G].mode == OutputMode::Hdr10, "EDID the GPU sees != parsed EDID: mismatch, released");
        Check(!IdsAgree(v, 99, 0x1111), "ids cross-check: unknown display id -> disagree");
        Check(IdsAgree(v, 7, 0x1111) && !IdsAgree(v, 7, 0x1112), "ids cross-check: same hash agrees, other hash disagrees");
    }
    std::printf("display gone while engaged, then back\n");
    {
        FakeDriver f = OneTv(); FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        c.Apply(K, G, 0x1111, true, 0);
        f.d[G].present = false; const int sets = f.sets;
        Check(c.DisplayGone(K) == Outcome::RestorePending, "gone: restore pending");
        Check(c.Apply(K, G, 0x1111, false, 100) == Outcome::RestorePending && c.Stop(200) == 0 && f.sets == sets, "no call to a missing display (release/stop)");
        Check(s.recs.size() == 1, "crash record kept while gone");
        f.d[G].present = true; f.d[G].id = 9;          // comes back with a new display id
        Check(c.DisplayBack(K, G, 3000) == Outcome::Restored, "back, still Gaming: restored");
        Check(f.log.back() == "set 9 1" && f.d[G].mode == OutputMode::Hdr10 && s.recs.empty(), "restored on the fresh id to HDR10, record cleared");
    }
    {
        FakeDriver f = OneTv(); FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        c.Apply(K, G, 0x1111, true, 0);
        c.DisplayGone(K); f.d[G].mode = OutputMode::Hdr10; f.d[G].owner = 0;   // the driver dropped it by itself
        const int sets = f.sets;
        Check(c.DisplayBack(K, G, 3000) == Outcome::Cleared && f.sets == sets && s.recs.empty(), "back, no longer Gaming: record cleared, no call");
    }
    std::printf("suspend / resume\n");
    {
        FakeDriver f = OneTv(); f.d["\\\\.\\DISPLAY2"] = { 8, GamingCaps() };
        FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        c.Apply(K, G, 0x1111, true, 0); c.Apply("k2", "\\\\.\\DISPLAY2", 0x1111, true, 0);
        Check(c.Suspend(100) == 2 && f.d[G].mode == OutputMode::Hdr10 && f.d["\\\\.\\DISPLAY2"].mode == OutputMode::Hdr10, "suspend releases both displays");
        Check(s.recs.empty(), "no crash records after suspend");
        Check(c.Resume().size() == 2 && c.Find(K)->state == SlotState::Idle, "resume: both displays re-decided, nothing engaged");
    }
    std::printf("startup restore from crash records\n");
    {
        FakeDriver f = OneTv(); f.d[G].mode = OutputMode::Hdr10PlusGaming; f.d[G].owner = 55;   // killed instance 55 left it on
        FakeView v(f, 1); MemoryCrashStore s; s.Write({ K, G, OutputMode::Hdr10, 55 });
        f.d[G].owner = 0;   // the override died with the process; the mode stayed
        GamingController c(v, s, 1);
        Check(c.StartupRestoreBy([](uint32_t, uint64_t) { return false; }) == 1 && f.d[G].mode == OutputMode::Hdr10 && s.recs.empty(), "dead owner, still Gaming: restored to HDR10, cleared");
    }
    {
        FakeDriver f = OneTv(); f.d[G].mode = OutputMode::Hdr10PlusGaming; f.d[G].owner = 55;
        FakeView v(f, 1); MemoryCrashStore s; s.Write({ K, G, OutputMode::Hdr10, 55 });
        GamingController c(v, s, 1);
        Check(c.StartupRestoreBy([](uint32_t p, uint64_t) { return p == 55; }) == 0 && f.sets == 0 && s.recs.size() == 1, "live owner (other instance): left alone, no call");
    }
    {
        FakeDriver f = OneTv(); FakeView v(f, 1); MemoryCrashStore s; s.Write({ K, G, OutputMode::Hdr10, 55 });
        GamingController c(v, s, 1);
        Check(c.StartupRestoreBy([](uint32_t, uint64_t) { return false; }) == 0 && f.sets == 0 && s.recs.empty(), "dead owner, no longer Gaming: cleared, no call");
    }
    {
        FakeDriver f = OneTv(); f.d[G].present = false; FakeView v(f, 1); MemoryCrashStore s; s.Write({ K, G, OutputMode::Hdr10, 55 });
        GamingController c(v, s, 1);
        Check(c.StartupRestoreBy([](uint32_t, uint64_t) { return false; }) == 0 && s.recs.size() == 1, "dead owner, display absent: record kept for later");
    }
    {
        FakeDriver f = OneTv(); f.d[G].present = false; f.d[G].mode = OutputMode::Hdr10PlusGaming;
        FakeView v(f, 1); MemoryCrashStore s; s.Write({ K, G, OutputMode::Hdr10, 55 }); GamingController c(v, s, 1, 7);
        const auto dead = [](uint32_t, uint64_t) { return false; };
        const bool kept = c.StartupRestoreBy(dead) == 0 && s.recs.size() == 1;
        f.d["\\\\.\\DISPLAY3"] = f.d[G]; f.d.erase(G); f.d["\\\\.\\DISPLAY3"].present = true;   // back, under another name
        const auto now = [](const std::string& k) { return k == K ? std::string("\\\\.\\DISPLAY3") : std::string(); };
        Check(kept && c.StartupRestoreBy(dead, now) == 1 && f.d["\\\\.\\DISPLAY3"].mode == OutputMode::Hdr10 && s.recs.empty(), "a record whose screen was away: put back when it returns, under its new name");
    }
    {
        FakeDriver f = OneTv(); FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1, 7);
        c.Apply(K, G, 0x1111, true, 0);
        Check(c.StartupRestoreBy([](uint32_t, uint64_t) { return false; }) == 0 && f.sets == 1 && s.recs.size() == 1, "a second look at the records leaves our own engaged screen alone");
    }
    {   // another process has the turn: nothing is read, written or switched
        struct Busy : MemoryCrashStore { bool busy = true; std::shared_ptr<void> Turn(bool) override { return busy ? nullptr : std::make_shared<int>(0); } } s;
        FakeDriver f = OneTv(); f.d[G].mode = OutputMode::Hdr10PlusGaming; FakeView v(f, 1); s.Write({ K, G, OutputMode::Hdr10, 55 }); GamingController c(v, s, 1);
        const auto dead = [](uint32_t, uint64_t) { return false; };
        Check(c.Apply("k2", G, 0x1111, true, 0) == Outcome::Held && c.StartupRestoreBy(dead) == 0 && f.log.empty() && s.recs.size() == 1, "turn not had: held, no driver call, no record touched");
        s.busy = false;
        Check(c.StartupRestoreBy(dead) == 1 && c.Apply(K, G, 0x1111, true, 0) == Outcome::Engaged, "turn had again: given back, then taken");
    }
    std::printf("driven by Decide: the gate keeps Gaming off\n");
    {
        FakeDriver f = OneTv(); FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        DisplayState ds; ds.windowsHdr = true; ds.connector = Connector::Hdmi; ds.caps = GamingCaps(); ds.edid.hdr10plus = true;
        Policy p;   // defaults: gates G3-G8 not passed
        for (TitleTier t : { TitleTier::Sdr, TitleTier::Hlg, TitleTier::Hdr10, TitleTier::Hdr10Plus, TitleTier::DolbyVision }) {
            const Route r = Decide(t, c.Annotate(ds, K), p);
            c.Apply(K, G, 0x1111, r.wire == Wire::Hdr10PlusGaming, 0);
        }
        Check(f.sets == 0 && Count(f.log, "set") == 0, "default policy, Gaming-capable TV, every title: 0 switch calls");
        p.gamingGatesPassed = true;
        Check(c.Apply(K, G, 0x1111, Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).wire == Wire::Hdr10PlusGaming, 0) == Outcome::Engaged, "gates passed + HDR10+ title: engaged");
        ds.windowsHdr = false;   // Windows HDR turned off while engaged
        Check(c.Apply(K, G, 0x1111, Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).wire == Wire::Hdr10PlusGaming, 100) == Outcome::Released, "Windows HDR off while engaged: released at once");
    }
    std::printf("gap: a refusal is kept across releases (no retry loop)\n");
    {
        FakeDriver f = OneTv(); f.d[G].owner = 55;   // another app holds an override (in HDR10)
        FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        DisplayState ds; ds.windowsHdr = true; ds.connector = Connector::Hdmi; ds.caps = GamingCaps(); ds.edid.hdr10plus = true;
        Policy p; p.gamingGatesPassed = true;
        for (int64_t t = 0; t <= 10000; t += 1000)
            c.Apply(K, G, 0x1111, Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).wire == Wire::Hdr10PlusGaming, t);
        Check(f.sets == 1, "Decide-driven loop over 10 s: exactly one switch call (the refused one)");
        Check(Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).reason == Reason::GamingRefused && s.recs.empty(), "still refused after 10 s of releases; no record");
        Check(c.Apply(K, G, 0x1111, true, 20000) == Outcome::Refused && f.sets == 1, "direct engage on a refused slot: refused, no call");
        c.NewTitle();
        Check(c.Apply(K, G, 0x1111, true, 25000) == Outcome::Refused && f.sets == 2 && c.Apply(K, G, 0x1111, true, 26000) == Outcome::Refused && f.sets == 2, "next title: a refusal is asked again, once");
        c.Resume();
        Check(Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).reason != Reason::GamingRefused, "resume clears the refusal");
        c.Apply(K, G, 0x1111, true, 30000);
        c.DisplayGone(K);
        Check(Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).reason != Reason::GamingRefused, "display gone clears the refusal");
    }
    std::printf("gap: when the mismatch flag clears\n");
    {
        DisplayState ds; ds.windowsHdr = true; ds.connector = Connector::Hdmi; ds.caps = GamingCaps(); ds.edid.hdr10plus = true;
        Policy p; p.gamingGatesPassed = true;
        FakeDriver f = OneTv(); f.readBackLies = true; FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        for (int64_t t = 0; t <= 10000; t += 1000)
            c.Apply(K, G, 0x1111, Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).wire == Wire::Hdr10PlusGaming, t);
        Check(f.sets == 2 && Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).reason == Reason::CapsDisagree, "mismatch held over 10 s: one engage + one switch back, no retry");
        c.Resume();
        Check(Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).reason != Reason::CapsDisagree, "resume clears the mismatch");
        c.Apply(K, G, 0x1111, true, 20000);
        Check(Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).reason == Reason::CapsDisagree, "mismatch again on the next engage");
        c.DisplayGone(K);
        Check(Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).reason != Reason::CapsDisagree, "display gone clears the mismatch");
        c.Apply(K, G, 0x1111, true, 30000);
        c.Apply(K, G, 0x1111, false, 31000);
        Check(Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).reason == Reason::CapsDisagree, "release with the same parsed EDID keeps the mismatch");
        c.Apply(K, G, 0x3333, false, 32000);
        Check(Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).reason != Reason::CapsDisagree, "a new parsed EDID clears the mismatch");
    }
    std::printf("gap: the display already reads HDR10+ Gaming before our switch\n");
    {
        FakeDriver f = OneTv(); f.d[G].mode = OutputMode::Hdr10PlusGaming;   // set by the user or another app, not by us
        FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        DisplayState ds; ds.windowsHdr = true; ds.connector = Connector::Hdmi; ds.caps = GamingCaps(); ds.edid.hdr10plus = true;
        Policy p; p.gamingGatesPassed = true;
        c.Apply(K, G, 0x1111, true, 0);
        Check(f.sets == 0 && s.recs.empty(), "no switch call, no crash record (Gaming never recorded as a restore target)");
        Check(Decide(TitleTier::Hdr10Plus, c.Annotate(ds, K), p).reason == Reason::GamingRefused, "reported like a refusal (not ours)");
        c.Apply(K, G, 0x1111, false, 100); c.Stop(200);
        Check(f.sets == 0 && f.d[G].mode == OutputMode::Hdr10PlusGaming, "release + stop: no call, the display keeps its mode");
    }
    std::printf("errors\n");
    {
        FakeDriver f = OneTv(); FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        Check(c.Apply(K, "\\\\.\\DISPLAY5", 0x1111, true, 0) == Outcome::Error && f.sets == 0 && s.recs.empty(), "unknown display: error, no call, no record");
    }
}

// R3c: restore-target safety, failed crash record, start time, file store, liveness.
static std::wstring g_root;   // test store root: a temp folder the module creates and removes, never the default root
static void WipeRoot()
{
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((g_root + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileW((g_root + L"\\" + fd.cFileName).c_str()); } while (FindNextFileW(h, &fd));
    FindClose(h);
}
static int CountFiles(const wchar_t* pat)
{
    int n = 0; WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((g_root + L"\\" + pat).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do n += !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY); while (FindNextFileW(h, &fd));
    FindClose(h); return n;
}
static void PutFile(const std::wstring& name, const std::string& body)
{
    HANDLE h = CreateFileW((g_root + L"\\" + name).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD n = 0; if (h != INVALID_HANDLE_VALUE) { WriteFile(h, body.data(), DWORD(body.size()), &n, nullptr); CloseHandle(h); }
}
static void R3c()
{
    std::printf("restore target when the switch call hands back nothing\n");
    {
        FakeDriver f = OneTv(); f.setLeavesValue = true; FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        const bool eng = c.Apply(K, G, 0x1111, true, 0) == Outcome::Engaged;
        Check(eng && s.recs.size() == 1 && s.recs[0].prior == OutputMode::Hdr10 && c.Find(K)->prior == OutputMode::Hdr10, "driver leaves the value: restore target = mode read before (HDR10)");
        c.Apply(K, G, 0x1111, false, 100);
        Check(f.d[G].mode == OutputMode::Hdr10 && s.recs.empty(), "driver leaves the value: release restores HDR10, record cleared");
    }
    {
        FakeDriver f = OneTv(); f.handBack = 7; FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1);
        const bool eng = c.Apply(K, G, 0x1111, true, 0) == Outcome::Engaged;
        Check(eng && s.recs.size() == 1 && s.recs[0].prior == OutputMode::Hdr10 && c.Find(K)->prior == OutputMode::Hdr10, "driver hands back an unknown value: restore target = mode read before");
    }
    std::printf("crash record cannot be stored\n");
    {
        FakeDriver f = OneTv(); FakeView v(f, 1); MemoryCrashStore s; s.failWrites = true; GamingController c(v, s, 1);
        Check(c.Apply(K, G, 0x1111, true, 0) == Outcome::Error && f.sets == 0 && f.d[G].mode == OutputMode::Hdr10, "record write fails: error, no switch call");
    }
    std::printf("owner start time\n");
    {
        FakeDriver f = OneTv(); FakeView v(f, 1); MemoryCrashStore s; GamingController c(v, s, 1, 12345);
        c.Apply(K, G, 0x1111, true, 0);
        Check(s.recs.size() == 1 && s.recs[0].ownerStart == 12345, "engage: the record carries the controller's start time");
    }
    {
        FakeDriver f = OneTv(); f.d[G].mode = OutputMode::Hdr10PlusGaming; FakeView v(f, 1);
        MemoryCrashStore s; s.Write({ K, G, OutputMode::Hdr10, 55, 777 }); GamingController c(v, s, 1, 12345);
        // pid 55 runs, but it is another process (start 888): the record's owner is dead
        Check(c.StartupRestoreBy([](uint32_t p, uint64_t st) { return p == 55 && st == 888; }) == 1 && f.d[G].mode == OutputMode::Hdr10 && s.recs.empty(), "reused pid (other start time): owner dead, restored");
    }
    std::printf("liveness (this process, no spawning)\n");
    {
        const uint32_t me = GetCurrentProcessId(); const uint64_t st = OwnStartTime();
        Check(st != 0 && ProcessAlive(me, st), "own pid + right start time: alive");
        Check(!ProcessAlive(me, st + 1), "own pid + wrong start time: dead (pid reuse)");
        Check(ProcessAlive(me, 0), "own pid, start unknown: alive (pid-only)");
        uint32_t gone = 0;
        for (uint32_t p = 0x3ffffffcu; p > 0x3fff0000u && !gone; p -= 4) {
            HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p);
            if (!h && GetLastError() == ERROR_INVALID_PARAMETER) gone = p; else if (h) CloseHandle(h);
        }
        Check(gone && !ProcessAlive(gone, 0) && !ProcessAlive(gone, st), "nonexistent pid: dead");
        Check(!ProcessAliveFrom(nullptr, 0) && !ProcessAliveFrom(nullptr, st), "process cannot be opened (gone or access denied): dead");
    }
    std::printf("data root (pm_data_root.h): the override first, else the known folder; nothing written\n");
    {
        const std::string e = PM_DATA_DIR_ENV; const std::wstring ev(e.begin(), e.end());
        wchar_t keep[1024] = {}; const DWORD kn = GetEnvironmentVariableW(ev.c_str(), keep, 1024);
        SetEnvironmentVariableW(ev.c_str(), L"Z:\\pm-ovr");
        Check(pm::DataRoot() == L"Z:\\pm-ovr" && DefaultCrashRoot() == L"Z:\\pm-ovr\\hdr", "override is the data root");
        SetEnvironmentVariableW(ev.c_str(), nullptr);
        PWSTR p = nullptr; std::wstring known;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p)) && p) known = p;
        CoTaskMemFree(p);
        Check(!known.empty() && pm::DataRoot() == pm::DataRootWin(known), "no override: the known Local AppData folder");
        SetEnvironmentVariableW(ev.c_str(), kn && kn < 1024 ? keep : nullptr);
    }
    std::printf("install root: the module's own install, the tests' folder, the registered filter's install, the data root\n");
    {
        namespace fs = std::filesystem; std::error_code ec; const std::string e = PM_DATA_DIR_ENV; const std::wstring ev(e.begin(), e.end());
        pm::test::OwnRoot key(L"install-root"); SetEnvironmentVariableW(ev.c_str(), nullptr);   // its folder, no override
        const fs::path t = key.data;
        const fs::path own = t / "own", reg = t / "reg", data = t / "data", ax = fs::path("filter") / pm::names::kFilterAx, none = t / "none" / "a.dll";
        for (const fs::path& d : { own, reg }) { fs::create_directories(d / "filter", ec); std::ofstream(d / "filter" / "manifest.txt") << "version=1\n"; }
        struct Row { fs::path from, over, filter, want; const char* intent; };
        for (const Row& r : { Row{ own / "mpv-native" / "m.dll", data, reg / ax, own, "a module of an install in a folder of its own finds that install" },
                              Row{ none, data, reg / ax, data, "the tests' folder wins over the registered install" },
                              Row{ none, {}, reg / ax, reg, "a module copied into a player's folder finds the registered install" },
                              Row{ none, {}, t / "gone" / ax, data, "a registered filter without its files is not an install" } })
            Check(pm::InstallRoot(r.from, r.over, r.filter, data) == r.want, r.intent);
        // the live one: HKCU is a key of the test root while it runs
        HKEY k = nullptr, c = nullptr;
        const std::wstring v = (reg / ax).wstring(), ck = std::wstring(L"Software\\Classes\\CLSID\\") + pm::names::kFilterClsid + L"\\InprocServer32";
        const bool made = RegCreateKeyExW(HKEY_CURRENT_USER, key.root.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &k, nullptr) == ERROR_SUCCESS
            && RegCreateKeyExW(k, ck.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &c, nullptr) == ERROR_SUCCESS
            && RegSetValueExW(c, nullptr, 0, REG_SZ, (const BYTE*)v.c_str(), DWORD((v.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
        if (c) RegCloseKey(c);
        RegOverridePredefKey(HKEY_CURRENT_USER, k);
        const std::wstring got = pm::InstalledPart(L"core", L"CoreFolder"), helper = pm::UpdaterPath();
        RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
        Check(made && got == (reg / "core").wstring(), "the registration is read where Setup writes it");
        Check(made && helper == (reg / pm::names::kUpdaterExe).wstring(), "the player's helper is the updater of the install");
        if (k) RegCloseKey(k);
    }
    std::printf("file crash store (test root only)\n");
    {
        const std::wstring d = DefaultCrashRoot(), l = d.substr(0, d.find_last_of(L'\\'));   // %LOCALAPPDATA%\PushMPC
        const bool rootOk = !g_root.empty() && l.size() > 3 && _wcsnicmp(g_root.c_str(), l.c_str(), l.size()) != 0;
        Check(rootOk, "test root is not under the player's folder (LOCALAPPDATA\\PushMPC)");
        if (!rootOk) { g_root.clear(); return; }   // never write anywhere near the user's data
        Check(!FileCrashStore(L"").Write({ K, G, OutputMode::Hdr10, 1, 0 }), "empty root: write refused (no record = no switch)");
        CreateDirectoryW(g_root.c_str(), nullptr); WipeRoot();
        FileCrashStore fs(g_root);
        const CrashRecord r0{ K, G, OutputMode::Hdr10, 4242, 77 };
        const bool w = fs.Write(r0);
        auto ld = fs.Load();
        Check(w && ld.size() == 1 && ld[0].key == K && ld[0].gdiName == G && ld[0].prior == OutputMode::Hdr10 && ld[0].ownerPid == 4242 && ld[0].ownerStart == 77, "write + load: every field round-trips");
        const std::wstring nm = fs.NameFor(K, 4242);
        Check(nm.find(L':') == std::wstring::npos && CountFiles(nm.c_str()) == 1 && CountFiles(L"*.tmp") == 0, "file name from key hash + pid (no ':'), no temp file left");
        fs.Write({ K, G, OutputMode::Sdr, 4242, 77 });
        ld = fs.Load();
        Check(ld.size() == 1 && ld[0].prior == OutputMode::Sdr, "rewrite of the same key + owner replaces the record");
        fs.Clear(K, 4242);
        Check(fs.Load().empty() && CountFiles(L"*") == 0, "clear removes the file");
        fs.Write(r0);
        PutFile(L"garbage.rec", "not a record");
        PutFile(fs.NameFor("other:2", 9), "pmhdr1\nother:2\n");                                   // truncated
        PutFile(fs.NameFor("gm:3", 9), "pmhdr1\ngm:3\n\\\\.\\DISPLAY2\n2\n9\n0\n");                // restore target Gaming
        PutFile(L"0000000000000000_9.rec", "pmhdr1\nmis:4\n\\\\.\\DISPLAY2\n1\n9\n0\n");           // name does not match body
        PutFile(nm + L".1.tmp", "pmhdr1\n");                                                       // stray temp file
        ld = fs.Load();
        Check(ld.size() == 1 && ld[0].ownerPid == 4242, "load skips garbage, truncated, Gaming target, wrong name, temp files");
        const std::wstring mine = nm + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
        PutFile(L"newer.rec", "pmhdr2\nx\n");
        const HANDLE writing = CreateFileW((g_root + L"\\" + mine).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        fs.Prune(); CloseHandle(writing);
        Check(fs.Load().size() == 1 && CountFiles(L"*") == 3 && CountFiles(mine.c_str()) == 1 && CountFiles(L"newer.rec") == 1, "garbage and a dead writer's temp file go; a good record, a live writer's and a newer version's file stay");
        WipeRoot();
    }
}

#ifdef PM_NVAPI_SDK
static void SdkLayout()
{
    std::printf("layout mirrors vs the official SDK header\n");
    Check(sizeof(nvm::HdrCapsV3) == sizeof(NV_HDR_CAPABILITIES_V3) && nvm::Ver(sizeof(nvm::HdrCapsV3), 3) == NV_HDR_CAPABILITIES_VER3, "HDR caps V3: size and version word");
    Check(sizeof(nvm::EdidDataV2) == sizeof(NV_EDID_DATA_V2) && nvm::Ver(sizeof(nvm::EdidDataV2), 2) == NV_EDID_DATA_VER2, "EDID data V2: size and version word");
    struct { int bit; const char* name; } bits[] = { { 5, "DV" }, { 6, "HDR10+" }, { 7, "HDR10+ Gaming" } };
    for (auto& b : bits) {
        NV_HDR_CAPABILITIES_V3 sdk = {};
        if (b.bit == 5) sdk.isDolbyVisionSupported = 1; else if (b.bit == 6) sdk.isHdr10PlusSupported = 1; else sdk.isHdr10PlusGamingSupported = 1;
        nvm::HdrCapsV3 m; std::memcpy(&m, &sdk, sizeof(m));
        Check(m.flags == (1u << b.bit), std::string("caps bit known answer: ") + b.name);
    }
    NV_HDR_CAPABILITIES_V3 sdk = {}; sdk.hdr10plus_vsvdb.peak_luminance_index = 5;
    nvm::HdrCapsV3 m; std::memcpy(&m, &sdk, sizeof(m));
    Check(((m.hdr10plusVsvdb >> 4) & 15) == 5, "HDR10+ VSVDB field offset known answer");
    Check(int(OutputMode::Hdr10PlusGaming) == NV_DISPLAY_OUTPUT_MODE_HDR10PLUS_GAMING && int(OutputMode::Hdr10) == NV_DISPLAY_OUTPUT_MODE_HDR10 && nvm::kResourceInUse == NVAPI_RESOURCE_IN_USE, "mode values and RESOURCE_IN_USE match the SDK");
}
#endif

static const char* ConnText(Connector c) { return c == Connector::Hdmi ? "HDMI" : c == Connector::DisplayPort ? "DisplayPort" : c == Connector::Internal ? "internal" : "other"; }

static void DryRun()
{
    std::printf("dry run (read-only; the switch call is not resolved in this build)\n");
    NvapiBackend nv;
    std::printf("  driver interface: %s\n", nv.Available() ? "loaded" : "not available");
    const auto targets = ReadActiveDisplays();
    std::printf("  active displays: %zu\n", targets.size());
    int capsRead = 0, modeRead = 0;
    for (const auto& t : targets) {
        std::printf("  display %s (%s), connector %s\n", t.record.key.c_str(), t.gdi.c_str(), ConnText(ConnectorOf(t.facts.transport)));
        uint32_t id = 0;
        Status s = nv.DisplayIdFor(t.gdi, id);
        std::printf("    display id: %s (raw %d) 0x%08x\n", StatusText(s), nv.lastStatus, id);
        if (s != Status::Ok) continue;
        GpuHdrCaps c;
        s = nv.GetCaps(id, c);
        std::printf("    caps V3: %s (raw %d) flags 0x%02x: HDR10+ %d, HDR10+ Gaming %d, DV %d\n", StatusText(s), nv.lastStatus, nv.rawCapsFlags, c.hdr10plus, c.hdr10plusGaming, c.dolbyVision);
        capsRead += s == Status::Ok;
        OutputMode m = OutputMode::Sdr;
        s = nv.GetOutputMode(id, m);
        std::printf("    output mode: %s (raw %d) %d = %s\n", StatusText(s), nv.lastStatus, int(m), s == Status::Ok ? ModeText(m) : "-");
        modeRead += s == Status::Ok;
        const auto wires = WireReader().Read(); const auto w = wires.find(t.record.key);
        std::printf("    Windows sends: %s\n", w == wires.end() ? "not told" : StateText([&] { TierRecord r = t.record; r.sent = w->second; return r; }()).c_str());
        const uint64_t reg = t.record.edid.hash; const bool haveReg = t.record.edidRead;
        std::printf("    Windows HDR: %s; registry EDID: %s\n", t.record.windowsHdr ? "on" : "off", haveReg ? "read" : "none");
        for (int flag : { 0, 1 }) {
            std::vector<uint8_t> e;
            s = nv.ReadEdid(id, flag, e);
            const uint64_t h = e.empty() ? 0 : Fnv1a64(e.data(), e.size());
            std::printf("    GPU EDID (%s): %s (raw %d) %zu bytes, hash %016llx, equals registry EDID: %s\n", flag ? "raw" : "in use", StatusText(s), nv.lastStatus, e.size(),
                (unsigned long long)h, haveReg && s == Status::Ok ? (h == reg ? "yes" : "no") : "-");
        }
        std::printf("    ids cross-check (raw EDID): %s\n", haveReg && IdsAgree(nv, id, reg) ? "agree" : "disagree");
    }
    std::printf("  summary: caps read %d/%zu, output mode read %d/%zu, switch calls 0 (not resolved)\n", capsRead, targets.size(), modeRead, targets.size());
    Check(nv.Available(), "dry run: driver interface loaded");
    Check(!targets.empty() && capsRead == int(targets.size()) && modeRead == int(targets.size()), "dry run: caps and output mode read for every active display");
    OutputMode probe = OutputMode::Hdr10;
    Check(nv.SetOutputMode(0, probe) == Status::Error, "dry run: the real switch call is unavailable in this build");
}

static void Checks()
{
    Fake();
    {
        wchar_t tmp[MAX_PATH] = {}; const DWORD n = GetTempPathW(MAX_PATH, tmp);
        g_root = std::format(L"{}pm_hdr_store_{}_{}", std::wstring(tmp, n < MAX_PATH ? n : 0), GetCurrentProcessId(), GetTickCount64());
        if (n && n < MAX_PATH) R3c();
        else Check(false, "temp path for the test store root");
        if (!g_root.empty()) { WipeRoot(); RemoveDirectoryW(g_root.c_str()); }
    }
#ifdef PM_NVAPI_SDK
    SdkLayout();
#endif
}
}  // namespace gaming_t

// The whole loop (logic/hdr/tier_host.h) on the fake driver: each row is one evening, run with the gate open (the switch calls written out:
// <screen>+ into Gaming, <screen>- back) and with the gate closed (no switch call at all).
// Screens: T and U two identical TVs on HDMI, D the same TV on DisplayPort, X the same TV on another vendor's card, M a plain monitor, C and E one
// picture on two TVs. live=<letters>: plugged in from here on; win=<letter> the window's screen, win=0 minimised; wait=<ms> passes in the watcher's 250 ms.
namespace host_t {
using namespace gaming_t;
struct Evening { const char* what; const char* steps; const char* calls; };
static const Evening kEvenings[] = {
    { "an HDR10+ title, then close", "live=TM start win=T title=plus wait=3000 close", "T+ T-" },
    { "player started, no title: nothing", "live=TM start win=T wait=5000 close", "" },
    { "HDR10 title", "live=TM start win=T title=hdr10 wait=3000", "T+" },
    { "Dolby Vision title on a screen without Dolby Vision", "live=TM start win=T title=dv wait=3000", "T+" },
    { "SDR and HLG titles: never", "live=T start win=T title=sdr wait=3000 title=hlg wait=3000", "" },
    { "the title ends, the player stays", "live=T start win=T title=plus wait=3000 title=none wait=3000", "T+ T-" },
    { "a seek lets the title go and takes it again: the picture stays", "live=T start win=T title=plus wait=3000 title=none wait=500 title=plus wait=3000", "T+" },
    { "window moved to another screen: the old one first", "live=TU start win=T title=plus wait=3000 win=U wait=3000 close", "T+ T- U+ U-" },
    { "window moved to a plain monitor and back", "live=TM start win=T title=plus wait=3000 win=M wait=2000 win=T wait=6000", "T+ T- T+" },
    { "window dragged past another screen: nothing", "live=TU start win=T title=plus wait=3000 win=U wait=500 win=T wait=3000", "T+" },
    { "window minimised: it stays", "live=TM start win=T title=plus wait=3000 win=0 wait=5000", "T+" },
    { "screen unplugged while on, and back", "live=TM start win=T title=plus wait=3000 live=M win=M wait=3000 live=TM win=T wait=6000", "T+ T- T+" },
    { "unplugged while on, player closed, the next player finds it back", "live=TM start win=T title=plus wait=3000 live=M close start wait=500 live=TM wait=500", "T+ T-" },
    { "sleep and wake", "live=T start win=T title=plus wait=3000 sleep wait=2000 wake wait=3000", "T+ T- T+" },
    { "player killed while on, the next start", "live=T start win=T title=plus wait=3000 kill start wait=3000", "T+ T-" },
    { "Windows HDR off while on", "live=T start win=T title=plus wait=3000 hdr=off wait=500", "T+ T-" },
    { "setting Off", "live=T set=off start win=T title=plus wait=3000", "" },
    { "setting Off between two titles", "live=T start win=T title=plus wait=3000 set=off title=none wait=3000 title=plus wait=3000", "T+ T-" },
    { "no screen at all", "start title=plus wait=3000 close", "" },
    { "three screens, the window on the second TV", "live=TMU start win=U title=plus wait=3000 close", "U+ U-" },
    { "a TV on DisplayPort", "live=D start win=D title=plus wait=3000", "" },
    { "a TV on another vendor's card", "live=X start win=X title=plus wait=3000", "" },
    { "one picture on two TVs", "live=CE start win=C title=plus wait=3000", "" },
    { "handed over: the player before ends while this one waits for its title", "live=T other=on start win=T title=plus wait=1000 other=gone wait=3000 close", "T- T+ T-" },
    { "another program holds it: asked once a title", "live=T own=T start win=T title=plus wait=9000 own=0 title=none wait=3000 title=plus wait=3000", "T+ T+" },
};
static std::string Run(const Evening& e, bool gate, std::string& wrong, int& helpers)
{
    FakeDriver f; std::map<char, TierScreen> all; auto records = std::make_shared<MemoryCrashStore>();
    for (const char c : std::string("TUDXMCE")) {
        const int i = int(all.size()), slot = c == 'E' ? i - 1 : i;   // C and E: one source, two targets
        TierScreen s; s.facts.session = s.record.key = std::string("k") + c; s.gdi = "\\\\.\\DISPLAY" + std::to_string(slot); s.record.windowsHdr = true;
        s.record.edid.valid = true; s.record.edid.hdr10plus = c != 'M'; s.record.edid.hash = c == 'M' ? 0x2222 : 0x1111;
        s.facts.transport = c == 'D' || c == 'M' ? pm::display::Transport::Dp : pm::display::Transport::Hdmi; s.facts.desktop = { slot * 100, 0, slot * 100 + 100, 100 };
        if (c == 'C' || c == 'E') { s.facts.mirrorGroup = "g"; s.facts.syncSource = c == 'C'; }
        if (c != 'X' && c != 'E') f.d[s.gdi] = { uint32_t(c), c == 'M' ? GpuHdrCaps{ true } : GamingCaps(), OutputMode::Hdr10, OutputMode::Hdr10, 0, s.record.edid.hash, false };
        all[c] = s;
    }
    std::string live; std::optional<TitleTier> title; std::optional<pm::display::Rect> win; bool setting = true;
    int64_t ms = 100000; uint32_t pid = 0; std::set<uint32_t> running; std::unique_ptr<TierHost> h; pm::display::Settled<std::optional<TitleTier>> now;   // now: the screen host's
    records->keep = [&] { ++helpers; return true; };
    const auto screens = [&] { std::vector<TierScreen> v; for (const char c : live) v.push_back(all[c]); for (auto& [n, x] : f.d) x.present = false;
                               for (const auto& s : v) if (f.d.count(s.gdi)) f.d[s.gdi].present = true; std::vector<pm::display::DisplayFacts> facts; for (const auto& s : v) facts.push_back(s.facts); now.Screens(std::move(facts)); if (h && h->Screens(v, ms)) now.Again(ms); };
    const auto see = [&] { if (h && now.See(title, win, ms) && h->Now(now.film, now.on.session, ms)) now.Again(ms); int on = 0; for (const auto& [n, x] : f.d) on += x.mode == OutputMode::Hdr10PlusGaming; if (on > 1) wrong = "two screens in Gaming at once"; };
    std::istringstream in(e.steps);
    for (std::string step; in >> step;) {
        const std::string a = step.substr((std::min)(step.size(), step.find('=') + 1));
        const auto is = [&](const char* w) { return step.rfind(w, 0) == 0; };
        if (is("live=")) { live = a; screens(); }
        else if (is("start")) {
            running.insert(++pid); now = {};
            h = std::make_unique<TierHost>(TierHost::Os{ std::make_shared<FakeView>(f, pid), records, pid, pid, [&](uint32_t p, uint64_t) { return running.count(p) != 0; },
                                                         [&, gate] { Policy p; p.gamingSetting = setting; p.gamingGatesPassed = gate; return p; } }, [](const std::string&) {});
            screens();
        }
        else if (is("title=")) title = a == "none" ? std::optional<TitleTier>() : a == "plus" ? TitleTier::Hdr10Plus : a == "dv" ? TitleTier::DolbyVision : a == "hdr10" ? TitleTier::Hdr10 : a == "hlg" ? TitleTier::Hlg : TitleTier::Sdr;
        else if (is("win=")) win = a == "0" ? pm::display::Rect{ -32000, -32000, -31900, -31900 } : all[a[0]].facts.desktop;
        else if (is("wait=")) for (const int64_t end = ms + std::atoi(a.c_str()); ms < end;) { ms += 250; see(); }
        else if (is("hdr=")) { for (auto& [c, s] : all) s.record.windowsHdr = a == "on"; screens(); }
        else if (is("set=")) setting = a == "on";
        else if (is("own=")) f.d[all['T'].gdi].owner = a == "0" ? 0 : 999;
        else if (is("other=")) {   // another player, with the first TV in Gaming
            auto& tv = f.d[all['T'].gdi]; tv.owner = a == "on" ? 900 : 0;
            if (a == "on") { tv.mode = OutputMode::Hdr10PlusGaming; running.insert(900); records->Write({ all['T'].record.key, all['T'].gdi, OutputMode::Hdr10, 900, 900 }); } else running.erase(900);
        }
        else if (is("sleep")) h->Sleep(ms);
        else if (is("wake")) { h->Wake(); now.Again(ms); }
        else if (is("close") || is("kill")) {   // the driver drops a dead process's claim, not the mode
            if (is("close")) h->Close(ms);
            h.reset(); title.reset(); running.erase(pid); for (auto& [n, x] : f.d) if (x.owner == pid) x.owner = 0;
        }
        else wrong = "unknown step " + step;
    }
    std::string calls;
    for (const auto& l : f.log) if (l.rfind("set ", 0) == 0) calls += (calls.empty() ? "" : " ") + std::string(1, char(std::atoi(l.c_str() + 4))) + (l.back() == '2' ? "+" : "-");
    return calls;
}
static void Checks()
{
    for (const Evening& e : kEvenings) for (const bool gate : { true, false }) {
        std::string wrong; int helpers = 0; const std::string got = Run(e, gate, wrong, helpers);
        if (helpers != std::count(got.begin(), got.end(), '+')) wrong += "a helper asked for " + std::to_string(helpers) + " times";
        Check(wrong.empty() && got == (gate ? e.calls : ""), std::string(gate ? "evening: " : "gate closed, no switch call: ") + e.what + (wrong.empty() ? "" : ": " + wrong) + "  [" + got + "]");
    }
}
}  // namespace host_t

namespace side_t {
static void Checks()
{
    auto check = [](bool ok, const char* what, const std::string& detail = {}) { Check(ok, detail.empty() ? std::string(what) : std::string(what) + "  " + detail); };
        check(pm::SideTracePath(nullptr).empty() && pm::SideTracePath("").empty(), "HDV2 trace off by default: no variable / empty value -> no trace file");
        check(pm::SideTracePath("C:/x/side.csv") == "C:/x/side.csv", "HDV2 trace on: the variable's value is the file");
        check(pm::SideTracePath(std::getenv("PUSHMPC_SIDE_TRACE")).empty(), "HDV2 this run's environment has no PUSHMPC_SIDE_TRACE (off)");
        const uint32_t abc = pm::Fnv1a32("abc", 3), empty = pm::Fnv1a32("", 0);
        check(abc == 0x1a47e90bu && empty == 0x811c9dc5u, "HDV2 payload hash: FNV-1a 32 known answers (\"abc\", empty)", std::format("{:08x} {:08x}", abc, empty));
        pm::SideTraceRec g; g.kind = "gen"; g.ptsMs = 1020.854; g.srcPtsMs = 1001.0; g.h10p = true; g.h10pHash = 0x0badf00du; g.h10pMaxscl = 0.00551;
        g.rpu = true; g.rpuHash = 0x1234abcdu; g.l1MaxPq = 2081; g.maxCll = 551; g.maxFall = 120; g.mdlMax = 1000.0;
        const std::string want = "gen,1020.854,1001.000,0badf00d,0.005510,-,1234abcd,2081,551,120,1000.0000";
        check(pm::SideTraceLine(g) == want, "HDV2 trace line format (generated frame, HDR10+ + RPU, no parsed DV metadata)", pm::SideTraceLine(g));
        pm::SideTraceRec n;
        check(pm::SideTraceLine(n) == "in,0.000,-1.000,-,-1.000000,-,-,-1,0,0,0.0000", "HDV2 trace line format (no side data: every field absent)", pm::SideTraceLine(n));
        check(std::string(pm::kSideTraceHeader).find("h10p_maxscl") != std::string::npos && std::count(want.begin(), want.end(), ',') == std::count(pm::kSideTraceHeader, pm::kSideTraceHeader + std::strlen(pm::kSideTraceHeader), ','),
              "HDV2 trace header has as many columns as a line");
        using pm::DvRpu; const auto R = [](unsigned dovi, unsigned prof, bool full, bool hlg, bool rw) {
            const auto o = pm::OutputSideRule(pm::DvOfRpu(dovi, prof, full), hlg, rw); return int(o.dv) * 2 + int(o.rewritten); };
        // {RPU header (pmeng_image.dovi, rpu profile, full-range base), hlgToPq, rewritten} -> dv * 2 + rewritten: 8.1/7 keep,
        // 8.4 HLG->PQ strip, P5 converted whatever the transfer, curved (PASS-2): DV stripped + HDR10+ dropped + static
        // replaced, profile unknown: stripped; sensitivity: each input alone changes the row
        const struct { unsigned dovi, prof; bool full, hlg, rw; int want; const char* what; } rows[] = {
            { 1, 1, false, false, false, int(DvRpu::Keep) * 2,          "HDV2 Dolby Vision 8.1 / 7, HDR10+, static: kept on every sample" },
            { 1, 1, false, true,  false, int(DvRpu::Strip) * 2,         "HDV2 Dolby Vision 8.4 (HLG base, output PQ): RPU removed" },
            { 1, 0, true,  true,  false, int(DvRpu::P5Convert) * 2,     "HDV2 Dolby Vision 5: converted (removed at submit), whatever the transfer flag" },
            { 0, 0, false, false, true,  int(DvRpu::Strip) * 2 + 1,     "PASS-2 curve on: DV + HDR10+ dropped, static metadata replaced by the core's" },
            { 2, 1, false, false, false, int(DvRpu::Strip) * 2,         "PASS-11 Dolby Vision profile unknown (RPU unparsed / older filter): RPU removed" } };
        for (const auto& r : rows) check(R(r.dovi, r.prof, r.full, r.hlg, r.rw) == r.want, r.what);
        const auto plain = pm::OutputSideRule(pm::DvIn::NotP5, false, false), eyes = pm::OutputSideRule(pm::DvIn::NotP5, false, false, true), curved = pm::OutputSideRule(pm::DvIn::NotP5, false, true);
        check(plain.perPicture && !eyes.perPicture && eyes.dv == DvRpu::Strip && !eyes.rewritten && !curved.perPicture, "Colour vision assist: what is told of each picture goes, the film's static light stays");
}
}  // namespace side_t

LOGIC_MODULE(hdr)
{
    g_hdr = &lt_counts_;
    tier_t::Checks();
    watch_t::Synthetic();
    gaming_t::Checks();
    host_t::Checks();
    side_t::Checks();
}

static int ToolEnd(const logic_test::Counts& c) { std::printf("%d checks, %d failed\n", c.checks, c.failed); return c.failed ? 1 : 0; }
LOGIC_TOOL(hdr_edid)
{
    using namespace tier_t;
    for (int i = 0; i < argc; ++i) {
        FILE* f = std::fopen(argv[i], "rb"); if (!f) { std::printf("%s: cannot open\n", argv[i]); continue; }
        std::vector<uint8_t> b(4096); const size_t n = std::fread(b.data(), 1, b.size(), f); std::fclose(f);
        Print(argv[i], ParseEdid(b.data(), n));
    }
    return 0;
}
LOGIC_TOOL(hdr_watch)
{
    int live = 0; const char* dump = nullptr;
    for (int i = 0; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--live") && i + 1 < argc) live = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--dump") && i + 1 < argc) dump = argv[++i];
    }
    logic_test::Counts c; g_hdr = &c;
    if (live > 0) watch_t::Live(live, dump);
    return ToolEnd(c);
}
LOGIC_TOOL(hdr_gaming_dry)
{
    (void)argc; (void)argv;
    logic_test::Counts c; g_hdr = &c;
    gaming_t::DryRun();
    return ToolEnd(c);
}
