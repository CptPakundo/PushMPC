// PushMPC's settings: the values, their words and their parsers. Pure (no OS call, no registry): Auto (Decide), the hosts and
// the checks take a Settings as plain data; the stored copy (HKCU) is filter/src/PushMpcSettings.h LoadSettings / SaveSettings.
//
// Words are case-insensitive, absent = the default; every word list is the generated one (schema/settings.json ->
// settings_table.h), read through FromWord below. What each setting means to the user: docs/user-guide.md (the settings
// table). Developer notes sit on each member.
#pragma once
#include <algorithm>
#include <cmath>
#include <cwchar>
#include <cwctype>
#include <iterator>
#include <limits>
#include <string>
#include <string_view>
#include <vector>
#include "core_wire.h"   // the settings -> core wire (the rows below, Choice.wire, the hosts' Fill), FindWord
#include "../picture/grain.h"   // GrainStrength: its default and range (the one strength rule)

namespace pm {

inline constexpr int kAuto = -1, kOff = 0;
inline constexpr int kNrCustom = 1, kNrAuto = 2;   // Settings.cleanUp: Neural Rendering's own drop-down (never kAuto)
inline constexpr int kMaxSmoother = 16;   // the largest fixed Smoother (NVIDIA VFG 16x; other methods stop lower)

enum class FgQuality { Low = 0, Medium = 1, High = 2, Auto = 3 };   // PushFlow: Low / Medium / High = Fast / Balanced / Quality
// Visuals = RTX VSR level 4, then frame generation High, then the multiplier; Smoothness = the multiplier first, then quality,
// then the upscaler level. A value set by hand wins
enum class AutoPreset { Visuals = 0, Smoothness = 1 };   // what Auto spends the GPU on first (the page's combo order)
// Frame generation method (pushcore PUSHCORE_FG_* + 1; Auto = by GPU family and budget)
enum class FgMethod { Auto = 0, Vfg = 1, Dlssg = 2, PushFlow = 3, Fsr = 4, AmdFrc = 5, Nvof = 6, XeFg = 7, Vpl = 8, HelixFg = 9 };   // index - 1 = PUSHCORE_FG_*
enum class VrrMode { Auto = 0, On = 1, Off = 2 };   // Auto: detected (NVIDIA G-SYNC state); On / Off: assume VRR / fixed refresh
// RTX VSR on NVIDIA RTX; XeSS SR or Intel VSR on Intel when they fit; else FSR; Anime = AnimeModel through pmml. Auto: on
// animation, the best fitting anime upscaler where RTX VSR is not
enum class Upscaler { Auto = 0, Rtx = 1, Fsr = 2, Nis = 3, Xess = 4, IntelVsr = 5, Anime = 7, Dlss = 9 };   // index - 1 = PUSHCORE_SR_METHOD_* (6: ZLUDA VSR, pushcore-side only; 8: plain resize, reported only)
enum class UpscaleTarget { Screen = 0, P1440 = 1, K4 = 2, K5 = 3 };
enum class CleanStrength { Subtle = 0, Balanced = 1, Strong = 2 };
// Neural Rendering Auto's presets (registry NrAutoPreset). W4a: Custom's strength is shown as Light / Medium / Strong
// (StrengthLabel) so no preset name means two looks; the stored / option words stay Subtle / Balanced / Strong (older
// builds read them), and Light / Medium are accepted as input words too (ParseStrength).
enum class NrPreset { Subtle = 0, Balanced = 1, Transformative = 2, Maximum = 3 };
// NRS7 (the user, 12-07): Neural Rendering's own priority (registry NrPriority: Visuals | Performance, default Visuals),
// independent of the general Auto preset. Visuals: Auto never lowers NR's work size (the other Auto settings take the cuts,
// the frame generation multiplier last); Performance: NR's work size is a per-frame-cost step before any multiplier step-down.
enum class NrPriority { Visuals = 0, Performance = 1 };
// NR size policy as the engine numbers it (pipeline::NrSizePolicy): Native = 1. Must equal the engine's value; the
// pushcore wiring checks it at compile time against every engine it builds with.
inline constexpr int kNrSizeNative = 1;
// Every Neural Rendering value a preset sets. residual = the residual total (the engine accepts 0..5); size = an
// NrSizePolicy value; modelB = the performance model (B), else A
struct NrDials {
    float intensity, tone, structure, skin, residual;
    int style, autoMask;
    bool temporal;
    int size;
    bool modelB;
    bool operator==(const NrDials&) const = default;
};
// The presets' values: the ONLY copy. Intensity / tone / structure / skin and the residual total are the approved looks;
// style 0, auto mask on and model B for every preset. Temporal on and size Native are derived from how the approved clips
// were rendered (they ran with NR temporal on at native size), not a separate choice: kept so the shipped look matches.
inline constexpr NrDials kNrPresetDials[] = {   // in NrPreset order
    { 0.5f, 0.55f, 0.7f, 0.3f, 1.0f, 0, 1, true, kNrSizeNative, true },    // Subtle
    { 1.0f, 0.55f, 0.7f, 0.3f, 1.0f, 0, 1, true, kNrSizeNative, true },    // Balanced (any other value too)
    { 1.0f, 0.85f, 1.0f, 0.25f, 1.0f, 0, 1, true, kNrSizeNative, true },   // Transformative
    { 1.0f, 1.0f, 1.0f, 0.5f, 1.3f, 0, 1, true, kNrSizeNative, true },     // Maximum
};
inline constexpr NrDials NrPresetDials(NrPreset p) { return kNrPresetDials[size_t(p) < std::size(kNrPresetDials) ? size_t(p) : size_t(NrPreset::Balanced)]; }
// RTX VSR model family (pushcore PUSHCORE_SR_FAMILY_*): Standard = RTX Video SDK (balanced); High bitrate keeps clean
// detail (no compression clean-up, for Blu-ray-class sources); Streaming cleans hardest (web video; Ampere or newer). Auto: by the source bitrate
enum class VsrStyle { Standard = 0, HighBitrate = 1, Streaming = 2, Auto = 3 };
enum class DebandStrength { Low = 0, Medium = 1, High = 2, Anime = 3 };   // Anime: Auto only (animation), not in the page
// SDR to HDR highlight expansion (PushMPC's curve: the multiplier M of SDR white; RTX Video HDR: its peak); Off = SDR at 203 cd/m2
enum class HdrBoost { Auto = 0, Off = 1, Low = 2, Medium = 3, High = 4 };
enum class HdrMethod { Auto = 0, Rtx = 1 };   // Auto: PushMPC's curve on every GPU; RTX: RTX Video HDR (NVIDIA RTX)
// Player = the renderer, once per shown frame; PushMPC = once per source frame before frame generation; Auto = the cheaper one for the plan
enum class HdrToSdr { Auto = 0, Player = 1, PushMpc = 2 };   // HDR source, Windows HDR off: who tone-maps (registry only)
enum class OsdMode { Off = 0, Brief = 1, Always = 2 };
enum class OsdDetail { Basic = 0, Detailed = 1, Stats = 2 };   // P836: what the box holds (registry OsdDetail: Basic, Detailed, Stats)
enum class OsdCorner { TopLeft = 0, TopRight = 1 };            // P873: where the box sits (registry OsdCorner: TopLeft, TopRight)
inline OsdCorner ParseOsdCorner(const std::wstring& v) { return _wcsicmp(v.c_str(), L"TopRight") == 0 ? OsdCorner::TopRight : OsdCorner::TopLeft; }
inline const wchar_t* OsdCornerStr(OsdCorner c) { return c == OsdCorner::TopRight ? L"TopRight" : L"TopLeft"; }
enum class BatteryMode { Light = 0, Same = 1 };

// osd Brief: about 3 s at start and on changes; onBattery Light: 2x at most, VSR level 2 at most, no Neural Rendering / deband
struct Settings {
    bool enable = true;
    int smoother = kAuto;   // kAuto, kOff, 2..16: the frame generation multiplier
    int autoCap = 0;        // runtime only (never stored): Auto's multiplier cap after frames came late at the higher one
    int sharper = kAuto;    // kAuto, kOff, 1..4: RTX Video Super Resolution quality
    int cleanUp = kOff;     // Neural Rendering (DLSS 5 NR, PushFPS "AI picture enhancement"): kOff, kNrCustom (1, the old On), kNrAuto (its own Auto); never kAuto (a legacy Auto reads as Off)
    float nrTone = -1.0f, nrStructure = -1.0f;   // Custom's exact values 0..1; < 0 = from strength (NrTone / NrStructure)
    NrPreset nrPreset = NrPreset::Balanced;      // Neural Rendering Auto's preset (NrAutoPreset); kept while Off / Custom
    NrPriority nrPriority = NrPriority::Visuals; // NRS7: Neural Rendering's priority (NrPriority); kept while Off / Custom
    int nrHdrProtect = kAuto;                    // HL-1: NrHdrProtect 1 / kOff; kAuto = absent = kNrHdrProtectDefault (NrHdrProtectOn)
    std::string hdrCurve;                        // HDRC-2: HdrCurve = Veyra's HDR output curve preset id; empty = Off (the default)
    int sdrToHdr = kAuto;   // kAuto, kOff, 1 = on
    HdrBoost hdrBoost = HdrBoost::Auto;
    HdrMethod hdrMethod = HdrMethod::Auto;
    bool sdrGamma24 = false;   // decode SDR with 2.4 instead of 2.2 (hidden; a pure power, never piecewise sRGB)
    HdrToSdr hdrToSdr = HdrToSdr::Auto;   // registry only (HdrToSdr), like SdrGamma
    bool hdrLimit = true;      // SDR to HDR: the bright-scene limiter (both methods)
    OsdMode osd = OsdMode::Brief;
    OsdDetail osdDetail = OsdDetail::Basic;
    OsdCorner osdCorner = OsdCorner::TopLeft;   // P873: the user's choice; top-left default
    BatteryMode onBattery = BatteryMode::Light;
    // "HDR calibration per screen" (user 12-08): PushMPC only = the paired profile's numbers in PushMPC's own tone mapping;
    // Everywhere = also made the screen's Windows HDR default on screen appear / player start (pairings: HdrPinStore)
    int hdrPin = 2;            // HdrPin: 0 Off, 1 PushMPC only, 2 Everywhere (= int(pm::hdr::PinMode))
    int displayPeak = 0;       // cd/m2; 0 = Auto (DXGI MaxLuminance). QD-OLED "True Black 400" modes report the same as
                               // their 1000-nit mode: set 400 there
    FgQuality fgQuality = FgQuality::Auto;
    AutoPreset preset = AutoPreset::Visuals;
    FgMethod fgMethod = FgMethod::Auto;
    VrrMode vrr = VrrMode::Auto;
    Upscaler upscaler = Upscaler::Auto;
    std::wstring animeModel;   // AnimeModel: "" = Auto (the best that fits the source and this GPU), else a pmml model id (PushMpcAnimeSr.h)
    UpscaleTarget target = UpscaleTarget::Screen;
    CleanStrength strength = CleanStrength::Strong;   // Neural Rendering strength (CleanUpStrength): PushFPS's presets, Strong its default
    VsrStyle vsrStyle = VsrStyle::Auto;
    int deband = kAuto;     // kAuto, kOff, 1 = on: PushMPC's own deband pass (8-bit SDR sources)
    DebandStrength debandStrength = DebandStrength::Medium;
    int grainRemoval = kAuto;  // kAuto, kOff, 1 = on: film-grain removal (pushcore grainRemoval 2 / 0 / 1); Auto = on while the grain meter has evidence, both Auto presets
    double grainStrength = pm::grain::kStrengthDefault; // GrainStrength: factor on the measured grain level (pushcore grainStrength)
    int subtitleHold = kAuto;  // kAuto, kOff, 1 = on (PushFPS 4.5's Subtitle Hold, only while frame generation runs)
    int hudLock = kAuto;       // kAuto, kOff, 1 = on: Live HUD Lock ("Steady logos", pushcore hudLock; only while frame generation runs)
    int animation = kAuto;     // kAuto, kOff, 1 = on: held-frame re-timing (pushcore heldFrames) and Auto's animation tuning; Auto = when the picture is found to be animation
    int animMode = kAuto;      // kAuto, or PUSHCORE_ANIM_*: 0 Full, 1 Camera only, 2 Off (AnimationMode); Auto = the show's own choice (HKCU\Software\PushMPC\Shows), else by its class
    int holdTransients = kAuto;   // kAuto, kOff, 1 = on ("Flash protection"; Auto = off; On: flashes and impact frames shown as drawn, on live action only on still shots)
    int holdUnexplained = kAuto;  // kAuto, kOff, 1 = on ("Pop-in protection", P55; Auto = on; before P55 Flash protection carried it)
    int lineArt = kAuto;          // kAuto, kOff, 1 = on: line contrast of generated frames kept at the drawing's (animation); Auto = off since P27; dropped first when the GPU is short
    bool frameLog = false;   // the per-frame CSVs (about 150 kB a minute): for troubleshooting, off unless asked for
    // the engine switches the settings -> core wire carries (schema/settings.json `core` column; logic/settings/core_wire.h):
    // kAuto = nothing sent (the engine's own default), else the word's value as the core reads it
    int fgBorderGuard = kAuto, fgAntiFlicker = kAuto, vsrStrength = kAuto, upscalerSharpness = kAuto, smartSr = kAuto, deblur = kAuto,
        videoDenoise = kAuto, hudProtect = kAuto, vfgFlowRes = kAuto, vfgHighFlowRes = kAuto, vfgMixedTiers = kAuto,
        vfgFastFallback = kAuto, flowQuality = kAuto, nvidiaFlowGrid = kAuto, amdFlowHalfRes = kAuto, implHud = kAuto, implSubtitle = kAuto, implRife = kAuto, implNis = kAuto;
    bool operator==(const Settings&) const = default;
};
// CAD-13: equal apart from Auto's runtime delivery cap (autoCap is Auto's own, never the user's setting)
inline bool SameExceptCap(Settings a, const Settings& b) { a.autoCap = b.autoCap; return a == b; }

// PushFPS's look presets (qml/Veyra/PushQuickSetup.qml): tone / structure, in CleanStrength order
struct NrStrengthLook { float tone, structure; };
inline constexpr NrStrengthLook kStrengthLook[] = { { 0.4f, 0.5f }, { 0.7f, 0.8f }, { 1.0f, 1.0f } };
// HL-1b default Off (user 12-08: follow Veyra 2.2.5's developer, whose engine default is off). Its home is the Auto policy
// data once that has a runtime reader and a default key (logic/auto/policy.h P2): ONE constant until then.
inline constexpr bool kNrHdrProtectDefault = false;
inline bool NrHdrProtectOn(int v) { return v == kAuto ? kNrHdrProtectDefault : v == 1; }
inline bool NrUnit(float v) { return std::isfinite(v) && v >= 0.0f && v <= 1.0f; }
// What Neural Rendering runs with (Custom; its own Auto runs as Off until it passes its gate): the strength preset,
// then the exact tone / structure where set
inline void NrLook(const Settings& s, float& tone, float& structure)
{
    const NrStrengthLook& l = kStrengthLook[std::min(size_t(s.strength), size_t(CleanStrength::Strong))];
    tone = NrUnit(s.nrTone) ? s.nrTone : l.tone;
    structure = NrUnit(s.nrStructure) ? s.nrStructure : l.structure;
}
inline CleanStrength NearestStrength(float tone, float structure)
{
    float d[std::size(kStrengthLook)];
    for (size_t i = 0; i < std::size(d); ++i) d[i] = std::fabs(tone - kStrengthLook[i].tone) + std::fabs(structure - kStrengthLook[i].structure);
    return d[0] < d[1] && d[0] < d[2] ? CleanStrength::Subtle : d[1] < d[2] ? CleanStrength::Balanced : CleanStrength::Strong;
}

// PushFPS Subtitle Hold (pushcore PushCoreSettings.subtitleHold) under Auto: OFF. Measured 2026-11-25 on an RTX 5090 (release tests,
// PushFPS 4.5.3): it masks only thin contrasting strokes that stood still for several moving frames, never
// the whole band, and on video without burned-in text it held 0 pixels (output identical); but it costs about 0.5 ms GPU per
// source frame at 4K (4x and 8x), above the 0.3 ms bar, and on burned-in anime subtitles VFG's frames looked the same with it
// (a fast pan left a text ghost either way). Soft subtitles are drawn by the player after the filter and never need it.
// T5b (2026-11-25): Auto = content-gated where pushcore can gate it (PUSHCORE_FEATURE_SUBTITLE_HOLD_AUTO): the pass detects
// on every frame and holds only while burned-in text is found. Study on the RTX 5090 (GPU harness, VFG 4x Medium, 720
// source frames per segment): four shows, eight natural segments without burned-in text: the detector alone marked up to
// 6.4 k pixels in three segments (a full hold would have masked them), the gate held in none; a hardsubbed anime pan
// (two lines) marked 78-91 k pixels and the gate held after ~1.5 s. Detection costs about 0.5 ms GPU per source frame at 4K.
// Off switch: PUSHMPC_DISABLE_SUBTITLEHOLDAUTO=1 / HKCU\Software\PushMPC\Unlocks SubtitleHoldAuto = 0 (Auto = off again).
inline constexpr bool kSubtitleHoldAuto = false;   // Auto without the gate (an older pushcore): off, as before
inline bool SubtitleHoldWanted(const Settings& s) { return s.subtitleHold == kAuto ? kSubtitleHoldAuto : s.subtitleHold != kOff; }
// PushCoreSettings.subtitleHold: 0 off, 1 on, 2 Auto (gated); gateSupported = pushcore has the gate, autoAllowed = the
// SubtitleHoldAuto unlock is not switched off
inline int SubtitleHoldValue(const Settings& s, bool gateSupported, bool autoAllowed)
{
    if (s.subtitleHold == kAuto) return gateSupported && autoAllowed ? 2 : (kSubtitleHoldAuto ? 1 : 0);
    return s.subtitleHold != kOff ? 1 : 0;
}

// Live HUD Lock (PushCoreSettings.hudLock: 0 off, 1 on, 2 Auto). Auto is the gated lock: it learns and counts on every
// frame and composes only while a still overlay over a moving picture is found, so a picture with nothing to lock comes
// out bit-identical to the lock off (intel-video 46170111855, WARP + PushFlow, the pre-registered rules: logo overlay
// +32.28 dB, halo / background / whole 0.00, null 28/28 bit-identical, slow pan and start-move 0.00, Auto = On on the same
// frames). Without the gate (a pushcore without PUSHCORE_FEATURE_HUD_LOCK) there is no lock at all.
inline int HudLockValue(const Settings& s, bool supported)
{
    if (!supported || s.hudLock == kOff) return 0;
    return s.hudLock == kAuto ? 2 : 1;
}

// ---- string forms (registry and the page)
inline std::wstring ChoiceStr(int v) { return v == kAuto ? L"Auto" : v == kOff ? L"Off" : std::to_wstring(v); }
inline std::wstring OnOffStr(int v) { return v == kAuto ? L"Auto" : v == kOff ? L"Off" : L"On"; }
inline const wchar_t* NrPriorityStr(NrPriority p) { return p == NrPriority::Performance ? L"Performance" : L"Visuals"; }
inline NrPriority ParseNrPriority(const std::wstring& v, NrPriority def)
{
    if (_wcsicmp(v.c_str(), L"Visuals") == 0 || _wcsicmp(v.c_str(), L"PreferVisuals") == 0) return NrPriority::Visuals;
    if (_wcsicmp(v.c_str(), L"Performance") == 0 || _wcsicmp(v.c_str(), L"PreferPerformance") == 0) return NrPriority::Performance;
    return def;
}
inline const wchar_t* AutoPresetStr(AutoPreset p) { return p == AutoPreset::Smoothness ? L"Smoothness" : L"Visuals"; }
inline const wchar_t* AutoPresetLabel(AutoPreset p) { return p == AutoPreset::Smoothness ? L"Prefer smoothness" : L"Prefer visuals"; }
// Balanced (a third preset until 2026-12-03) reads as Visuals; Performance / PreferPerformance (the old name) as Smoothness
inline AutoPreset ParseAutoPreset(const std::wstring& v, AutoPreset def)
{
    auto is = [&](const wchar_t* w) { return _wcsicmp(v.c_str(), w) == 0; };
    if (is(L"Visuals") || is(L"PreferVisuals") || is(L"Balanced")) return AutoPreset::Visuals;
    if (is(L"Smoothness") || is(L"PreferSmoothness") || is(L"Performance") || is(L"PreferPerformance")) return AutoPreset::Smoothness;
    return def;
}
inline const wchar_t* FgQualityStr(FgQuality q) { return q == FgQuality::High ? L"High" : q == FgQuality::Low ? L"Low" : q == FgQuality::Medium ? L"Medium" : L"Auto"; }
inline const wchar_t* FgMethodStr(FgMethod m) { switch (m) { case FgMethod::Vfg: return L"VFG"; case FgMethod::Dlssg: return L"DLSSG"; case FgMethod::PushFlow: return L"PushFlow"; case FgMethod::Fsr: return L"FSR"; case FgMethod::AmdFrc: return L"AMDFRC"; case FgMethod::Nvof: return L"NVOF"; case FgMethod::XeFg: return L"XeFG"; case FgMethod::Vpl: return L"VPL"; case FgMethod::HelixFg: return L"HELIXFG"; default: return L"Auto"; } }
inline const wchar_t* FgMethodLabel(FgMethod m) { switch (m) { case FgMethod::Vfg: return L"NVIDIA VFG"; case FgMethod::Dlssg: return L"DLSS-G"; case FgMethod::PushFlow: return L"PushFlow"; case FgMethod::Fsr: return L"FSR FG"; case FgMethod::AmdFrc: return L"AMD FRC"; case FgMethod::Nvof: return L"NVOF FG"; case FgMethod::XeFg: return L"XeSS FG"; case FgMethod::Vpl: return L"Intel VPL FI"; case FgMethod::HelixFg: return L"HelixSR FG"; default: return L"Auto"; } }
inline const wchar_t* VrrStr(VrrMode v) { return v == VrrMode::On ? L"On" : v == VrrMode::Off ? L"Off" : L"Auto"; }
inline Upscaler ParseUpscaler(std::wstring_view v) { const settings::Word* w = wire::FindWord(settings::kWords_upscaler, int(std::size(settings::kWords_upscaler)), v); return w ? Upscaler(int(w->v)) : Upscaler::Auto; }   // a stored / typed word (schema/settings.json, aliases too, any case)
inline const wchar_t* UpscalerStr(Upscaler u) { return u == Upscaler::Rtx ? L"RTX" : u == Upscaler::Fsr ? L"FSR" : u == Upscaler::Nis ? L"NIS" : u == Upscaler::Xess ? L"XeSS" : u == Upscaler::IntelVsr ? L"IntelVSR" : u == Upscaler::Anime ? L"Anime" : u == Upscaler::Dlss ? L"DLSS" : L"Auto"; }
inline const wchar_t* TargetStr(UpscaleTarget t) { return t == UpscaleTarget::P1440 ? L"1440p" : t == UpscaleTarget::K4 ? L"4K" : t == UpscaleTarget::K5 ? L"5K" : L"Screen"; }
inline const wchar_t* StrengthStr(CleanStrength s) { return s == CleanStrength::Subtle ? L"Subtle" : s == CleanStrength::Balanced ? L"Balanced" : L"Strong"; }   // stored / option word
// W4a: what the page and the logs show for Custom's strength (no preset name reused: Subtle / Balanced are NR Auto presets)
inline const wchar_t* StrengthLabel(CleanStrength s) { return s == CleanStrength::Subtle ? L"Light" : s == CleanStrength::Balanced ? L"Medium" : L"Strong"; }
// Custom's strength from a stored or option word: Subtle / Light, Balanced / Medium, anything else Strong (as before)
inline CleanStrength ParseStrength(const std::wstring& w)
{
    auto is = [&](const wchar_t* x) { return _wcsicmp(w.c_str(), x) == 0; };
    return is(L"Subtle") || is(L"Light") ? CleanStrength::Subtle : is(L"Balanced") || is(L"Medium") ? CleanStrength::Balanced : CleanStrength::Strong;
}
inline const wchar_t* VsrStyleStr(VsrStyle v) { return v == VsrStyle::HighBitrate ? L"HighBitrate" : v == VsrStyle::Streaming ? L"Streaming" : v == VsrStyle::Standard ? L"Standard" : L"Auto"; }
inline const wchar_t* VsrStyleLabel(VsrStyle v) { return v == VsrStyle::HighBitrate ? L"high bitrate (keeps detail)" : v == VsrStyle::Streaming ? L"streaming (cleans hardest)" : L"standard"; }
inline const wchar_t* HdrBoostStr(HdrBoost b) { switch (b) { case HdrBoost::Off: return L"Off"; case HdrBoost::Low: return L"Low"; case HdrBoost::Medium: return L"Medium"; case HdrBoost::High: return L"High"; default: return L"Auto"; } }
inline const wchar_t* HdrMethodStr(HdrMethod m) { return m == HdrMethod::Rtx ? L"RTX" : L"Auto"; }
inline const wchar_t* HdrToSdrStr(HdrToSdr m) { return m == HdrToSdr::Player ? L"Player" : m == HdrToSdr::PushMpc ? L"PushMPC" : L"Auto"; }
inline const wchar_t* DebandStrengthStr(DebandStrength d) { return d == DebandStrength::Low ? L"Low" : d == DebandStrength::High ? L"High" : d == DebandStrength::Anime ? L"Anime" : L"Medium"; }

inline int ParseChoice(const std::wstring& s, int lo, int hi, int def)
{
    if (s.empty()) return def;
    if (_wcsicmp(s.c_str(), L"Auto") == 0) return kAuto;
    if (_wcsicmp(s.c_str(), L"Off") == 0) return kOff;
    const int n = _wtoi(s.c_str());
    return n >= lo && n <= hi ? n : def;
}
// GrainStrength: a decimal factor, 0.05..2.0; empty, unparsable or out of range = the default (logic/picture/grain.h)
inline double ParseGrainStrength(const std::wstring& s)
{
    wchar_t* end = nullptr; const double v = s.empty() ? 0.0 : std::wcstod(s.c_str(), &end);
    return end != s.c_str() ? pm::grain::StrengthOf(v) : pm::grain::kStrengthDefault;
}
// The one writer of the decimal settings: two decimals when they read back exactly (as a hand-edited value looks),
// else the fewest significant digits that read back as the same float / double, so Load(Save(v)) == v
template <class T> std::wstring DecimalStr(T v)
{
    constexpr int kRoom = 40, kDigits = std::numeric_limits<double>::max_digits10;
    wchar_t b[kRoom]; std::swprintf(b, kRoom, L"%.2f", double(v));
    for (int p = 1; p <= kDigits && T(std::wcstod(b, nullptr)) != v; ++p) std::swprintf(b, kRoom, L"%.*g", p, double(v));
    return b;
}
inline std::wstring GrainStrengthStr(double v) { return DecimalStr(v); }
inline int ParseOnOff(const std::wstring& s, int def)
{
    if (s.empty()) return def;
    if (_wcsicmp(s.c_str(), L"Auto") == 0) return kAuto;
    if (_wcsicmp(s.c_str(), L"Off") == 0 || s == L"0") return kOff;
    if (_wcsicmp(s.c_str(), L"On") == 0 || s == L"1") return 1;
    return def;
}
// Neural Rendering, legacy names (registry CleanUp, option cleanup): Off or On (= Custom). Auto was a choice in older
// versions; it is still accepted (old settings, scripts) and means Off: the general Auto never turns Neural Rendering on.
// Anything else keeps def.
inline int ParseNeuralRendering(const std::wstring& s, int def)
{
    if (_wcsicmp(s.c_str(), L"Custom") == 0) return kNrCustom;
    constexpr int kUnknown = 99;
    const int v = ParseOnOff(s, kUnknown);
    return v == kUnknown ? def : v == 1 ? kNrCustom : kOff;
}
// Neural Rendering's own drop-down (registry NeuralRendering, option neural_rendering): Off | Auto | Custom; On / 1 =
// Custom, 0 = Off. Auto here is Neural Rendering's own Auto (kNrAuto). Anything else keeps def.
inline int ParseNrMode(const std::wstring& s, int def)
{
    if (s.empty()) return def;
    if (_wcsicmp(s.c_str(), L"Auto") == 0) return kNrAuto;
    if (_wcsicmp(s.c_str(), L"Custom") == 0 || _wcsicmp(s.c_str(), L"On") == 0 || s == L"1") return kNrCustom;
    if (_wcsicmp(s.c_str(), L"Off") == 0 || s == L"0") return kOff;
    return def;
}
inline const wchar_t* NrModeStr(int v) { return v == kNrAuto ? L"Auto" : v == kNrCustom ? L"Custom" : L"Off"; }
// The legacy mirror written next to NeuralRendering: Custom = On, NR's Auto = Auto (an older build and a Mac read that as
// Off), Off = Off. On a Mac the same CleanUp key is the noise filter's switch
inline const wchar_t* NrLegacyStr(int v) { return v == kNrCustom ? L"On" : v == kNrAuto ? L"Auto" : L"Off"; }
// The stored setting: NeuralRendering (the drop-down) when present, else the legacy CleanUp (On = Custom, Auto = Off).
// When CleanUp no longer matches NeuralRendering's mirror, something wrote CleanUp later (an older build, a script): it wins.
inline int NrFromStored(const std::wstring& neuralRendering, const std::wstring& cleanUp)
{
    if (neuralRendering.empty()) return ParseNeuralRendering(cleanUp, kOff);
    const int m = ParseNrMode(neuralRendering, kOff);
    constexpr int kUnknown = 99;
    const int legacy = ParseOnOff(cleanUp, kUnknown);   // 1 On, kAuto, kOff; kUnknown = absent or another word: ignored
    const bool matches = legacy == kUnknown || (legacy == 1 && m == kNrCustom) || (legacy == kAuto && m == kNrAuto) || (legacy == kOff && m == kOff);
    return matches ? m : ParseNeuralRendering(cleanUp, kOff);
}
// Neural Rendering Auto's preset words (registry NrAutoPreset, option neural_rendering_preset); anything else keeps def
inline NrPreset ParseNrPreset(const std::wstring& s, NrPreset def)
{
    auto is = [&](const wchar_t* w) { return _wcsicmp(s.c_str(), w) == 0; };
    return is(L"Subtle") ? NrPreset::Subtle : is(L"Balanced") ? NrPreset::Balanced : is(L"Transformative") ? NrPreset::Transformative
         : is(L"Maximum") ? NrPreset::Maximum : def;
}
inline const wchar_t* NrPresetStr(NrPreset p)
{
    return p == NrPreset::Subtle ? L"Subtle" : p == NrPreset::Transformative ? L"Transformative" : p == NrPreset::Maximum ? L"Maximum" : L"Balanced";
}
// The whole menu in one word (option neural_rendering): off | auto | custom | on (= custom), or a preset word, bare or as
// auto-<preset> (= Auto with that preset). Plain auto keeps the preset; anything else keeps both.
inline void ParseNrMenu(const std::wstring& s, int& mode, NrPreset& preset)
{
    constexpr NrPreset kNone = NrPreset(-1);
    const std::wstring w = s.size() > 5 && _wcsnicmp(s.c_str(), L"auto-", 5) == 0 ? s.substr(5) : s;
    const NrPreset p = ParseNrPreset(w, kNone);
    if (p != kNone) { mode = kNrAuto; preset = p; return; }
    if (w.size() == s.size()) mode = ParseNrMode(s, mode);   // auto-<unknown> keeps both
}
// The stored menu: NeuralRendering / CleanUp (NrFromStored) and NrAutoPreset (absent or unknown = Balanced, so a stored Auto from
// before the presets reads as Balanced)
inline void NrMenuFromStored(const std::wstring& neuralRendering, const std::wstring& cleanUp, const std::wstring& autoPreset, int& mode, NrPreset& preset)
{
    mode = NrFromStored(neuralRendering, cleanUp);
    preset = ParseNrPreset(autoPreset, NrPreset::Balanced);
}
// W4a: the page's Neural Rendering combo: 0 Off, 1..4 the presets Subtle / Balanced / Transformative / Maximum (each runs
// NR's own Auto), 5 Custom
inline constexpr int kNrPageCustom = 5;
// W4d (user's words): what the combo shows, in NrPageIndex order; no "Auto - " prefix. Stored / option words are unchanged
inline const wchar_t* NrPageLabel(int idx) { return idx >= 1 && idx <= 4 ? NrPresetStr(NrPreset(idx - 1)) : idx == kNrPageCustom ? L"Custom" : L"Off"; }
inline int NrPageIndex(int mode, NrPreset preset) { return mode == kNrAuto ? 1 + int(preset) : mode == kNrCustom ? kNrPageCustom : 0; }
// The combo back to the settings. Off and Custom keep the stored preset (storedPreset), so an Apply never resets it
inline void NrFromPageIndex(int idx, NrPreset storedPreset, int& mode, NrPreset& preset)
{
    if (idx >= 1 && idx <= 4) { mode = kNrAuto; preset = NrPreset(idx - 1); return; }
    mode = idx == kNrPageCustom ? kNrCustom : kOff;
    preset = storedPreset;
}
// HDRC-2e: the NR rows under the combo: strength for Custom only, highlight protection whenever Neural Rendering is on
struct NrRows { bool strength, hdrProtect; };
inline NrRows NrRowsOn(int idx) { return { idx == kNrPageCustom, idx > 0 }; }
// An Off / On row over an Auto-default value (kAuto = absent = def): the default's item stays unpinned, so an untouched Apply writes nothing
inline int PinIdx(int v, bool def) { return (v == kAuto ? def : v == 1) ? 1 : 0; }
inline int PinVal(int idx, bool def) { return (idx == 1) == def ? kAuto : idx == 1 ? 1 : kOff; }
// HDRC-2e: the HDR curve combo's ids: Off ("") first, then the core's list (pushcore_hdrCurvePresets, Veyra's table); a stored
// id the list lacks (core not loaded yet, or another core) stays as its own item, so Apply never drops it
inline std::vector<std::string> HdrCurveItems(const std::string& coreList, const std::string& stored)
{
    std::vector<std::string> ids{ "" };
    for (size_t a = 0, b; a < coreList.size(); a = b + 1) { b = std::min(coreList.find(',', a), coreList.size()); if (b > a) ids.push_back(coreList.substr(a, b - a)); }
    if (std::find(ids.begin(), ids.end(), stored) == ids.end()) ids.push_back(stored);
    return ids;
}
// Veyra's id in plain words ("darkAndBright" -> "Dark and bright"; "" -> "Off"): no label table to keep in step
inline std::wstring HdrCurveLabel(const std::string& id)
{
    if (id.empty()) return L"Off";
    std::wstring w;
    for (char c : id) { if (c >= 'A' && c <= 'Z') { w += L' '; c = char(c - 'A' + 'a'); } w += wchar_t(c); }
    w[0] = wchar_t(std::towupper(w[0]));
    return w;
}
// Neural Rendering Auto's ONE per-content rule (called from the plan only; keyed on the measured content, never on the
// Animation setting, which a user can force). Hand-drawn animation (class 1, not 3D CG): on only for Maximum (its dials as
// they are); Subtle / Balanced / Transformative skip it. Every other class runs the preset: 2 3D CG animation, 3 live action,
// 4 game, drawn-but-CG, and 0 (still measuring: the user picked Neural Rendering, so it runs; live action is the common
// case). When measuring later finds hand-drawn animation for a preset that skips it, the switch-off is to be applied at the
// next scene cut (filter wiring), so the change hides in the cut rather than showing mid-shot.
struct NrAutoChoice { bool on; NrDials d; const wchar_t* why; };
inline NrAutoChoice NrAutoPick(NrPreset p, int contentClass, bool contentCg)
{
    const NrDials d = NrPresetDials(p);
    if (contentClass == 1 && !contentCg && p != NrPreset::Maximum) return { false, d, L"hand-drawn animation (only Maximum runs on it)" };
    return { true, d, contentClass == 0 ? L"content still measuring" : contentClass == 1 && !contentCg ? L"hand-drawn animation, Maximum" : L"the preset" };
}
// The page has no controls for Custom's exact values: it keeps the stored ones while its strength is the stored strength,
// and drops them (back to the preset's values) when the user picks another strength
inline void KeepNrExact(Settings& page, const Settings& stored)
{
    const bool same = page.strength == stored.strength;
    page.nrTone = same ? stored.nrTone : -1.0f;
    page.nrStructure = same ? stored.nrStructure : -1.0f;
}
// After an import from PushFPS: its exact tone / structure win (call after KeepNrExact) while the page's strength is still
// the strength the import mapped to; another strength drops them like KeepNrExact does
struct NrImported { bool valid = false; CleanStrength strength = CleanStrength::Strong; float tone = -1.0f, structure = -1.0f; };
inline void KeepNrImported(Settings& page, const NrImported& in)
{
    if (!in.valid || page.strength != in.strength) return;
    page.nrTone = NrUnit(in.tone) ? in.tone : -1.0f;
    page.nrStructure = NrUnit(in.structure) ? in.structure : -1.0f;
}
// After a successful Apply: the import's exact values are saved now (KeepNrExact keeps them), so the import is used up;
// a later strength change and back no longer restores PushFPS's values
inline void NrImportApplied(NrImported& in) { in = {}; }
// Custom's exact tone / structure: 0..1; empty, unparsable or out of range = -1 (from the strength preset)
inline float ParseNrUnit(const std::wstring& s)
{
    if (s.empty()) return -1.0f;
    wchar_t* end = nullptr; const double v = std::wcstod(s.c_str(), &end);
    return end != s.c_str() && NrUnit(float(v)) ? float(v) : -1.0f;
}
inline std::wstring NrUnitStr(float v) { return NrUnit(v) ? DecimalStr(v) : std::wstring(); }
inline constexpr size_t kHdrCurveIdMax = 15;   // the core's id field holds 15 chars + NUL (pushcore_abi.h PushCoreSettings::hdrCurve[16])

}  // namespace pm
