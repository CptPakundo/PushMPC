// pushmpc.Enhance: Auto for the VapourSynth route. The rules are the filter's own (filter\src\PushMpcAuto.h, reused
// header-only, read-only); this file only supplies what differs outside MPC-HC:
//  - the display: the monitor of mpv's window when this process has one (class "mpv"), else the primary monitor;
//    mpv's display_fps (passed by pushmpc.vpy) is the refresh rate when it is known;
//  - VRR: the NVIDIA scope logic needs the player's window; without one (SMPlayer embeds mpv, MPC-QT is libmpv, vspipe)
//    a fixed refresh is assumed, and said so;
//  - plugin arguments override the HKCU\Software\PushMPC values;
//  - full screen (the renderer's share per shown frame, PushMpcAuto.h ShowCost): mpv's window covering its monitor, or
//    mpv started with --fs, or display_fs from pushmpc-display.lua (mpv's own fullscreen property); else a window;
//  - who tone-maps, and the mapping onto PushCoreSettings: route data + the one translation (logic/settings/to_core.h).
#pragma once
#include <windows.h>
#include <format>
#include <string>
#include <vector>
#include "PushMpcAuto.h"
#include "vs_options.h"     // the one settings-option list (ApplyOptions below)
#include "PushMpcNrWire.h"    // NrFillCore: an Auto preset's dials to pushcore
#include "../../logic/settings/to_core.h"   // the one settings -> pushcore translation
#include "PushMpcLearned.h"   // the Learned key's model (pm::learned::kModel) and its rules
#include "pushmpc/pushcore_abi.h"
#include "pushmpc/unlocks.h"

namespace pmvs {

// ------------------------------------------------------------------------------------------------ overrides
// key = value from the plugin arguments (the same words as the registry values; see PushMpcSettings.h)
inline bool ApplyOverride(pm::Settings& s, const std::wstring& key, const std::wstring& v)
{
    auto is = [&](const wchar_t* w) { return _wcsicmp(v.c_str(), w) == 0; };
    if (key == L"enable") { s.enable = !(is(L"0") || is(L"off") || is(L"false")); return true; }
    if (key == L"smoother") { s.smoother = pm::ParseChoice(v, 2, pm::kMaxSmoother, s.smoother); if (is(L"1")) s.smoother = pm::kOff; return true; }
    if (key == L"sharper") { s.sharper = pm::ParseChoice(v, 1, 4, s.sharper); return true; }
    // Neural Rendering's drop-down: neural_rendering = off | auto | custom (on = custom; auto = Neural Rendering's own Auto,
    // its preset unchanged) | subtle | balanced | transformative | maximum (also auto-<preset>: Auto with that preset);
    // neural_rendering_preset = the preset alone (the mode unchanged). Unknown words keep the values.
    // The legacy cleanup keeps its meaning: off / on (= custom), a legacy auto is off (the general Auto never turns it on)
    if (key == L"neural_rendering") { pm::ParseNrMenu(v, s.cleanUp, s.nrPreset); return true; }
    if (key == L"neural_rendering_preset") { s.nrPreset = pm::ParseNrPreset(v, s.nrPreset); return true; }
    if (key == L"cleanup") { s.cleanUp = pm::ParseNeuralRendering(v, s.cleanUp); return true; }
    // Custom's exact values 0..1 (anything else = from the strength preset)
    if (key == L"neural_rendering_tone") { s.nrTone = pm::ParseNrUnit(v); return true; }
    if (key == L"neural_rendering_structure") { s.nrStructure = pm::ParseNrUnit(v); return true; }
    if (key == L"sdr_to_hdr") { s.sdrToHdr = pm::ParseOnOff(v, s.sdrToHdr); return true; }
    if (key == L"deband") { s.deband = pm::ParseOnOff(v, s.deband); return true; }
    // what Auto spends the GPU on first: visuals | smoothness (performance = smoothness, balanced = visuals; unknown words
    // keep the setting)
    if (key == L"auto_preset") { s.preset = pm::ParseAutoPreset(v, s.preset); return true; }
    if (key == L"fg_quality") { s.fgQuality = is(L"High") ? pm::FgQuality::High : is(L"Low") ? pm::FgQuality::Low : is(L"Medium") ? pm::FgQuality::Medium : pm::FgQuality::Auto; return true; }
    if (key == L"fg_method") {
        s.fgMethod = is(L"VFG") ? pm::FgMethod::Vfg : (is(L"DLSSG") || is(L"DLSS-G")) ? pm::FgMethod::Dlssg : is(L"PushFlow") ? pm::FgMethod::PushFlow
                   : is(L"FSR") ? pm::FgMethod::Fsr : (is(L"AMDFRC") || is(L"FRC")) ? pm::FgMethod::AmdFrc : is(L"NVOF") ? pm::FgMethod::Nvof
                   : (is(L"XeFG") || is(L"XeSSFG")) ? pm::FgMethod::XeFg : is(L"VPL") ? pm::FgMethod::Vpl : pm::FgMethod::Auto;
        return true;
    }
    if (key == L"vrr") { s.vrr = is(L"On") ? pm::VrrMode::On : is(L"Off") ? pm::VrrMode::Off : pm::VrrMode::Auto; return true; }
    if (key == L"upscaler") { s.upscaler = is(L"RTX") ? pm::Upscaler::Rtx : is(L"FSR") ? pm::Upscaler::Fsr : is(L"NIS") ? pm::Upscaler::Nis
                                             : is(L"XeSS") ? pm::Upscaler::Xess : (is(L"IntelVSR") || is(L"IVSR")) ? pm::Upscaler::IntelVsr : is(L"Anime") ? pm::Upscaler::Anime : pm::Upscaler::Auto; return true; }
    if (key == L"target") { s.target = is(L"1440p") ? pm::UpscaleTarget::P1440 : is(L"4K") ? pm::UpscaleTarget::K4 : is(L"5K") ? pm::UpscaleTarget::K5 : pm::UpscaleTarget::Screen; return true; }
    if (key == L"vsr_style") { s.vsrStyle = is(L"HighBitrate") ? pm::VsrStyle::HighBitrate : is(L"Streaming") ? pm::VsrStyle::Streaming : is(L"Standard") ? pm::VsrStyle::Standard : pm::VsrStyle::Auto; return true; }
    if (key == L"cleanup_strength" || key == L"neural_rendering_strength") { s.strength = pm::ParseStrength(v); return true; }   // Subtle / Light, Balanced / Medium, else Strong (W4a)
    if (key == L"on_battery") { s.onBattery = is(L"Same") ? pm::BatteryMode::Same : pm::BatteryMode::Light; return true; }
    if (key == L"subtitle_hold") { s.subtitleHold = pm::ParseOnOff(v, s.subtitleHold); return true; }   // PushFPS 4.5 Subtitle Hold (Auto = off)
    if (key == L"hud_lock") { s.hudLock = pm::ParseOnOff(v, s.hudLock); return true; }   // Live HUD Lock, "Steady logos" (Auto = gated)
    if (key == L"flash_protection") { s.holdTransients = pm::ParseOnOff(v, s.holdTransients); return true; }   // HoldTransients, "Flash protection" (Auto = off, P51)
    if (key == L"popin_protection") { s.holdUnexplained = pm::ParseOnOff(v, s.holdUnexplained); return true; }   // HoldUnexplained, "Pop-in protection" (Auto = on, P55)
    for (int i = 0; i < pm::wire::kRowCount; ++i)   // the wire rows: key = the registry name (any case), the row's words (an unknown word keeps the value)
        if (_wcsicmp(key.c_str(), pm::wire::Key(pm::wire::kRows[i]).c_str()) == 0) { pm::wire::Parse(pm::wire::kRows[i], std::wstring_view(v), s.*pm::wire::kMembers<pm::Settings>[i]); return true; }
    return false;
}
// the options every Windows host reads (VapourSynth Enhance, mpv's D3D11 engine), in order (neural_rendering_preset after
// neural_rendering, so an explicit preset wins over auto-<preset>): the named ones, then every wire row by its registry name.
// get(key) = the option's text ("" = not given; mpv's options have lower-case keys); returns " key=value" per option applied
template <class Get> std::wstring ApplyOptions(pm::Settings& s, Get&& get)
{
    static const std::vector<std::wstring> keys = [] { std::vector<std::wstring> k; ForEachOption([&](const char* n) { k.emplace_back(n, n + std::strlen(n)); }); return k; }();
    std::wstring applied;
    for (const std::wstring& k : keys)
        if (const std::wstring v = get(k); !v.empty() && ApplyOverride(s, k, v)) applied += std::format(L" {}={}", k, v);
    return applied;
}

// ------------------------------------------------------------------------------------------------ the display
// mpv's own top-level window in this process (mpv's Win32 backend registers the class "mpv"); nullptr when embedded
inline HWND MpvWindow()
{
    struct Ctx { HWND found; DWORD pid; } ctx = { nullptr, GetCurrentProcessId() };
    EnumWindows([](HWND h, LPARAM l) -> BOOL {
        auto* c = reinterpret_cast<Ctx*>(l);
        DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
        wchar_t cls[64] = {};
        if (pid == c->pid && GetClassNameW(h, cls, 64) && wcscmp(cls, L"mpv") == 0) { c->found = h; return FALSE; }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}
// mpv was started full screen (--fs, --fullscreen, --fs=yes on its command line). The filter starts before mpv's window
// goes full screen, so the window alone says "windowed" for a player that is about to fill the screen.
inline bool MpvStartsFullscreen(const std::wstring& cmdline)
{
    std::wstring c = L" " + cmdline + L" ";
    for (auto& ch : c) ch = wchar_t(towlower(ch));
    bool on = false;
    for (const wchar_t* k : { L" --fs", L" --fullscreen" }) {
        for (size_t p = c.find(k); p != std::wstring::npos; p = c.find(k, p + 1)) {
            const size_t e = p + wcslen(k);
            if (c[e] == L' ' || c[e] == L'"') on = true;
            else if (c.compare(e, 4, L"=yes") == 0) on = true;
            else if (c.compare(e, 3, L"=no") == 0) on = false;
        }
    }
    return on;
}
// displayFps: mpv's display_fps (<= 0 = unknown); haveWindow: the player's window is known (else VRR Auto = fixed);
// startsFullscreen: -1 = from this process's command line (mpv --fs)
inline pm::Display ResolveDisplay(const pm::Display& queried, bool haveWindow, pm::VrrMode vrr, double displayFps, int displayHdr, int startsFullscreen = -1)
{
    pm::Display d = queried;
    if (displayFps > 1) d.refreshHz = displayFps;
    if (displayHdr >= 0) d.hdr = displayHdr != 0;
    // full screen: the window covers its monitor (QueryDisplay), or mpv is told / was started full screen
    if (haveWindow && !d.fullscreen) d.fullscreen = startsFullscreen >= 0 ? startsFullscreen != 0 : MpvStartsFullscreen(GetCommandLineW());
    else if (!haveWindow && startsFullscreen >= 0) d.fullscreen = startsFullscreen != 0;
    if (!haveWindow && vrr == pm::VrrMode::Auto) {
        d.vrr = false; d.vrrKnown = false;
        d.vrrHow = L"the player's window is not known to the plugin (embedded or headless): fixed refresh assumed";
    } else if (vrr == pm::VrrMode::Auto && !d.vrr && d.vrrHow.find(L"the player is windowed") != std::wstring::npos) {
        const bool fs = startsFullscreen >= 0 ? startsFullscreen != 0 : MpvStartsFullscreen(GetCommandLineW());
        const bool amd = d.vrrHow.find(L"FreeSync") != std::wstring::npos;
        if (fs && (d.vrrCapable || amd)) {
            // the profile's scope covers full screen and mpv was asked for it: VRR from the first frame
            d.vrr = true;
            d.vrrHow = amd ? L"FreeSync for mpv's window (AMD driver: on; mpv started full screen)"
                           : L"G-SYNC for mpv's window (fullscreen only; mpv started full screen)";
        } else {
            const size_t p = d.vrrHow.find(L"the player is windowed");
            d.vrrHow.replace(p, wcslen(L"the player is windowed"), L"mpv's window was not full screen when PushMPC started");
        }
    }
    return d;
}

// ------------------------------------------------------------------------------------------------ PushCoreSettings
// the one translation (logic/settings/to_core.h) with this route's facts: srcW/srcH the visible source size; srcHdr a PQ/HLG source;
// displayHdr what the output is presented as. The core is not open yet: all features, FitCore takes out what it lacks
inline PushCoreSettings ToCore(const pm::Settings& s, const pm::Choice& c, const pm::Display& d, UINT srcW, UINT srcH, bool srcHdr, bool displayHdr, std::wstring* note,
                               pm::CoreRouteId route = pm::kRoutePcHost, uint32_t features = ~0u, uint32_t features2 = ~0u)
{
    pm::CoreIn in; in.route = route; in.features = features; in.features2 = features2; in.display = &d; in.visW = srcW; in.visH = srcH;
    in.hdrOut = displayHdr; in.srcHdr = srcHdr;   // no display peak reading on these routes (DISP-1)
    in.subtitleAutoUnlock = pmu::ReadUnlockMode(pmu::Unlock::SubtitleHoldAuto) != pmu::UnlockMode::Off;
    if (note && s.enable && c.hdr && c.hdrItm) *note = L"SDR to HDR: PushMPC's own curve is part of the MPC-HC filter, not of the VapourSynth route: off here (RTX Video HDR works)";
    return pm::ToCore<PushCoreSettings>(s, c, in);
}
// what the loaded core cannot take, taken out (features: its pushcore_features())
inline void FitCore(PushCoreSettings& p, uint32_t features)
{
    if (p.heldFrames == PUSHCORE_HELD_FLASH_ONLY && !(features & PUSHCORE_FEATURE_FLASH_ONLY)) { p.heldFrames = 0; p.animationMode = 0; p.holdFlags = 0; }
}

// the learned costs the filter stores (HKCU\Software\PushMPC\Learned, model pm::learned::kModel: the saved values of
// filter/src/PushMpcLearned.h, kept safe from foreign GPU load) for this GPU, read-only here
inline void LoadLearned(pm::Costs& c, const std::wstring& gpuName)
{
    HKEY k = nullptr;
    if (gpuName.empty() || RegOpenKeyExW(HKEY_CURRENT_USER, pm::RegKey(pm::names::kRegSubLearned).c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return;
    if (pm::RegReadStr(k, L"Gpu") == gpuName && pm::RegReadStr(k, L"Model") == pm::learned::kModel) {
        auto num = [&](const std::wstring& n, double& v, bool* flag, double lo, double hi) {
            const std::wstring s = pm::RegReadStr(k, n.c_str());
            const double x = s.empty() ? -1 : _wtof(s.c_str());
            if (x >= lo && x <= hi) { v = x; if (flag) *flag = true; return true; }
            return false;
        };
        for (int i = 0; i < pm::kFgKeys; ++i) num(std::format(L"FgScale{}", i), c.fgScale[i], &c.fgLearned[i], 0.05, 20);
        num(L"VsrScale", c.vsrScale, &c.learnedVsr, 0.1, 10);
        num(L"NrMs", c.nrMs, &c.learnedNr, 0.05, 200);
        // W4c: NR per processed megapixel by work-size class and temporal flag (pm::NrPlanMs; the filter's slots)
        for (int i = 0; i < pm::kNrCostClasses; ++i)
            for (int t = 0; t < 2; ++t) {
                num(pm::NrCostSlotName(i, t != 0), c.nrPerMpx[i][t], &c.nrLearnedAt[i][t], 0.005, 100);
                num(pm::NrAtSlotName(i, t != 0), c.nrAtMpx[i][t], nullptr, pm::kNrAtMpxLo, pm::kNrAtMpxHi);   // W4e: its measured size (absent: the class)
            }
        num(L"Hdr4kMs", c.hdr4k, &c.learnedHdr, 0.05, 30);
        num(L"Deband1080Ms", c.deband1080, &c.learnedDeband, 0.001, 20);
        // round 12b: the sign hold's measured cost (the filter learns it, pm::LearnRest; absent in an older key: the prior)
        num(L"Signs4kMs", c.signs4k, &c.learnedSigns, pm::kSigns4kMin, 20);
        bool bench = true;
        for (int t = 0; t < 3; ++t) {
            bench = num(std::format(L"PfFirst{}", t), c.pfFirst[t], nullptr, 0.1, 500) && bench;
            bench = num(std::format(L"PfNext{}", t), c.pfNext[t], nullptr, 0.1, 500) && bench;
        }
        c.pfBenched = bench;
        pm::ApplyMeasuredCard(c);
    }
    RegCloseKey(k);
}

} // namespace pmvs
