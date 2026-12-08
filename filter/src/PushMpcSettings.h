// PushMPC's own settings (HKCU\Software\PushMPC). No PushFPS install is needed: the values map onto the settings
// PushFPS's simple video page sets (pushcore builds the EnhancementSettings).
//
// Values (REG_SZ, absent = the default; case-insensitive):
//   Enable           DWORD 1/0                       default 1
//   Smoother         Auto | Off | 2..16              default Auto   (NVIDIA VFG frame generation multiplier)
//   Sharper          Auto | Off | 1..4               default Auto   (RTX Video Super Resolution quality)
//   NeuralRendering  Off | Auto | Custom             default Off    (DLSS 5 Neural Rendering, PushFPS "AI picture enhancement", NR; its own
//                                                                    drop-down: Custom = the user's values below; Auto = Neural Rendering's own
//                                                                    Auto with the preset in NrAutoPreset (NrPresetDials; per measured content:
//                                                                    NrAutoPick). The general Auto never turns it on.
//                                                                    Absent = read the legacy CleanUp)
//   NrAutoPreset     Subtle | Balanced | Transformative | Maximum   default Balanced (Neural Rendering Auto's preset; absent or unknown =
//                                                                    Balanced, so a stored Auto from before the presets reads as Balanced.
//                                                                    Always written, so the preset survives Off and Custom)
//   NrPriority       Visuals | Performance           default Visuals (NRS7: Neural Rendering's own priority; Performance lets Auto lower
//                                                                    NR's work size before a frame generation step; Visuals never does)
//   NrHdrProtect     On | Off                        default absent = kNrHdrProtectDefault = Off (HL-1b, user 12-08: as Veyra 2.2.5).
//                                                                    NVIDIA Neural Rendering's HDR highlight protection, both Auto presets
//                                                                    and Custom; ignored by AMD NR. Written only when pinned. Tooltip:
//                                                                    "On: bright HDR areas (above about 150 nits) and strongly saturated
//                                                                    colours keep their original look; Neural Rendering fades out there.
//                                                                    Off (default): Neural Rendering works on bright areas too, as it does
//                                                                    in SDR. NVIDIA Neural Rendering in HDR only."
//   CleanUp          Off | On                        legacy name, still written (Custom = On, Auto = Auto, Off = Off) so an older build
//                                                                    never starts NR from an Auto it does not know (it reads Auto as Off). Read
//                                                                    alone when NeuralRendering is absent: On = Custom, a stored Auto = Off; when
//                                                                    it no longer matches NeuralRendering (written later by an older build or a
//                                                                    script) it wins. On a Mac the same key is the noise filter's switch
//   SdrToHdr         Auto | Off | On                 default Auto   (SDR video as HDR10 when Windows HDR is on)
//   HdrBoost         Auto | Off | Low | Medium | High   default Auto (highlight expansion of SDR to HDR; Off = SDR at 203 cd/m2)
//   HdrMethod        Auto | RTX                      default Auto   (Auto: PushMPC's curve on every GPU; RTX: RTX Video HDR, NVIDIA RTX)
//   SdrGamma         2.2 | 2.4                       default 2.2    (SDR to HDR decode power; never piecewise sRGB)
//   HdrToSdr         Auto | Player | PushMPC         default Auto   (HDR video with Windows HDR off: who tone-maps it to SDR. Player =
//                                                                    the renderer, once per shown frame; PushMPC = once per source frame
//                                                                    before frame generation; Auto = the cheaper one for the plan)
//   HdrLimit         DWORD 1/0                       default 1      (SDR to HDR: limit brightness on bright scenes)
//   DisplayPeak      Auto | 100..10000 (cd/m2)       default Auto   (the display's peak: Auto = what Windows reports)
//   HdrPin           Off | PushMPC | Everywhere      default Everywhere ("HDR calibration per screen", user 12-08: Off; Use for PushMPC
//                                                                    only = the paired profile's numbers in PushMPC's own tone mapping;
//                                                                    Use everywhere = also made the screen's Windows HDR default on screen
//                                                                    appear / player start. Values = pm::hdr::PinMode; pairings: HdrPinStore)
//   Osd              Off | Brief | Always            default Brief  (on-screen status: about 3 s at start and on changes)
//   OnBattery        Light | Same                    default Light  (on battery: 2x at most, VSR level 2 at most, no Neural Rendering / deband)
//   AutoPreset       Visuals | Smoothness            default Visuals (what Auto spends the GPU on first: Visuals = RTX VSR level 4,
//                    then frame generation High, then the multiplier; Smoothness = the multiplier first, then quality, then the
//                    upscaler level. Read too: Balanced as Visuals, Performance / PreferPerformance as Smoothness. A value set by hand wins)
//   FgQuality        Auto | High | Medium | Low      default Auto   (Auto: Medium, High only where it fits at the same multiplier; PushFlow: Low/Medium/High = Fast/Balanced/Quality)
//   FgMethod         Auto | VFG | DLSSG | PushFlow | FSR | AMDFRC | NVOF | XeFG | VPL   default Auto (frame generation method; Auto by GPU family and budget)
//   Vrr              Auto | On | Off                 default Auto   (Auto: detected (NVIDIA G-SYNC state); On/Off: assume VRR / fixed refresh)
//   Upscaler         Auto | RTX | FSR | NIS | XeSS | IntelVSR | Anime   default Auto   (RTX VSR on NVIDIA RTX; XeSS SR or Intel VSR on
//                                                                   Intel when they fit; else FSR; Anime = AnimeModel through pmml;
//                                                                   Auto: on animation, the best fitting anime upscaler where RTX VSR is not)
//   AnimeModel       Auto | artcnn-c4f16 | artcnn-c4f32 | artcnn-r8f64 | cunny-fast | cunny-4x16 | cunny-8x32 | animesr-v2 (+ -ds / -dn ArtCNN C)
//                                                   default Auto   (the anime upscaler: Auto = the best that fits the source and this GPU)
//   UpscaleTarget    Screen | 1440p | 4K | 5K        default Screen
//   CleanUpStrength  Subtle | Balanced | Strong      default Strong (Neural Rendering strength: PushFPS's presets; Strong is its default)
//   NrTone           0..1                            default absent (Custom only: Neural Rendering tone; absent = from CleanUpStrength)
//   NrStructure      0..1                            default absent (Custom only: Neural Rendering structure; absent = from CleanUpStrength)
//   VsrStyle         Auto | Standard | HighBitrate | Streaming   default Auto (RTX VSR model family; Auto picks it by the source bitrate)
//   Deband           Auto | Off | On                 default Auto   (PushMPC's own deband pass, 8-bit SDR sources)
//   DebandStrength   Low | Medium | High             default Medium
//   GrainRemoval     Auto | Off | On                 default Auto   (film-grain removal on the source; Auto = on while the grain meter has evidence,
//                                                                   both Auto presets; settings plumbing only until the pass lands)
//   GrainStrength    0.05 .. 2.0                     default 0.8    (factor on the measured grain level)
//   SubtitleHold     Auto | Off | On                 default Auto   (PushFPS's Subtitle Hold: burned-in subtitles kept out of frame generation; Auto = kSubtitleHoldAuto)
//   HudLock          Auto | Off | On                 default Auto   ("Steady logos", PushFPS's Live HUD Lock: still overlays such as channel logos, scores and tickers taken from
//                                                                   the real frame in generated frames; Auto = composes only while a still overlay over a moving picture is found)
//   Animation        Auto | Off | On                 default Auto   (cartoons and anime: held drawings re-timed, the animation tuning; Auto = when the picture is found to be animation)
//   AnimationMode    Auto | Full | CameraOnly | Off  default Auto   (how drawn animation moves: Full = every part smooth at its own cadence; Camera only = pans and slides smooth, drawings
//                                                                   pop as drawn; Off = plain frame generation. Auto = the show's own choice (HKCU\Software\PushMPC\Shows), else by its class)
//   HoldTransients   Auto | Off | On                 default Auto = off ("Flash protection" on the page; On: flashes and impact frames shown as drawn, every video and every Animation setting, on live action only on still shots)
//   HoldUnexplained  Auto | Off | On                 default Auto = on ("Pop-in protection" on the page, P55: on animation, smears and objects that appear
//                                                   from nowhere are shown as drawn instead of morphed; before P55 Flash protection carried it)
//   LineArt          Auto | Off | On                 default Auto   (line contrast of generated frames kept at the drawing's on animation; Auto = off since P27, On turns it on; dropped first when the GPU is short)
//   FrameLog         DWORD 1/0                       default 0 (troubleshooting only; the filter log is always written)
// Debug and test values stay in HKCU\Software\PushMPC\Filter (see ReadConfig in PushMpcFilter.cpp).
#pragma once
#include <windows.h>
#include <string>
#include <cwchar>
#include <cmath>
#include "../../pushmpc/include/pushmpc/pm_root.h"

namespace pm {

// the settings key is the root itself (pm::Root(), names table kRegRoot)
inline std::wstring SettingsKey() { return Root(); }
inline constexpr int kAuto = -1, kOff = 0;
inline constexpr int kNrCustom = 1, kNrAuto = 2;   // Settings.cleanUp: Neural Rendering's own drop-down (never kAuto)
inline constexpr int kMaxSmoother = 16;   // the largest fixed Smoother (NVIDIA VFG 16x; other methods stop lower)

enum class FgQuality { Low = 0, Medium = 1, High = 2, Auto = 3 };
enum class AutoPreset { Visuals = 0, Smoothness = 1 };   // what Auto spends the GPU on first (the page's combo order)
// Frame generation method (pushcore PUSHCORE_FG_* + 1; Auto = by GPU family and budget)
enum class FgMethod { Auto = 0, Vfg = 1, Dlssg = 2, PushFlow = 3, Fsr = 4, AmdFrc = 5, Nvof = 6, XeFg = 7, Vpl = 8, HelixFg = 9 };   // index - 1 = PUSHCORE_FG_*
enum class VrrMode { Auto = 0, On = 1, Off = 2 };
enum class Upscaler { Auto = 0, Rtx = 1, Fsr = 2, Nis = 3, Xess = 4, IntelVsr = 5, Anime = 7 };   // index - 1 = PUSHCORE_SR_METHOD_* (6: ZLUDA VSR, pushcore-side only)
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
inline constexpr NrDials NrPresetDials(NrPreset p)
{
    switch (p) {
    case NrPreset::Subtle:         return { 0.5f, 0.55f, 0.7f, 0.3f, 1.0f, 0, 1, true, kNrSizeNative, true };
    case NrPreset::Transformative: return { 1.0f, 0.85f, 1.0f, 0.25f, 1.0f, 0, 1, true, kNrSizeNative, true };
    case NrPreset::Maximum:        return { 1.0f, 1.0f, 1.0f, 0.5f, 1.3f, 0, 1, true, kNrSizeNative, true };
    default:                       return { 1.0f, 0.55f, 0.7f, 0.3f, 1.0f, 0, 1, true, kNrSizeNative, true };   // Balanced
    }
}
// RTX VSR model family (pushcore PUSHCORE_SR_FAMILY_*): Standard = RTX Video SDK (balanced); High bitrate keeps clean
// detail (no compression clean-up, for Blu-ray-class sources); Streaming cleans hardest (web video; Ampere or newer).
enum class VsrStyle { Standard = 0, HighBitrate = 1, Streaming = 2, Auto = 3 };
enum class DebandStrength { Low = 0, Medium = 1, High = 2, Anime = 3 };   // Anime: Auto only (animation), not in the page
// SDR to HDR highlight expansion (PushMPC's curve: the multiplier M of SDR white; RTX Video HDR: its peak)
enum class HdrBoost { Auto = 0, Off = 1, Low = 2, Medium = 3, High = 4 };
enum class HdrMethod { Auto = 0, Rtx = 1 };
enum class HdrToSdr { Auto = 0, Player = 1, PushMpc = 2 };   // HDR source, Windows HDR off: who tone-maps (registry only)
enum class OsdMode { Off = 0, Brief = 1, Always = 2 };
enum class BatteryMode { Light = 0, Same = 1 };

struct Settings {
    bool enable = true;
    int smoother = kAuto;   // kAuto, kOff, 2..16
    int autoCap = 0;        // runtime only (never stored): Auto's multiplier cap after frames came late at the higher one
    int sharper = kAuto;    // kAuto, kOff, 1..4
    int cleanUp = kOff;     // Neural Rendering: kOff, kNrCustom (1, the old On), kNrAuto (its own Auto); never kAuto (a legacy Auto reads as Off)
    float nrTone = -1.0f, nrStructure = -1.0f;   // Custom's exact values 0..1; < 0 = from strength (NrTone / NrStructure)
    NrPreset nrPreset = NrPreset::Balanced;      // Neural Rendering Auto's preset (NrAutoPreset); kept while Off / Custom
    NrPriority nrPriority = NrPriority::Visuals; // NRS7: Neural Rendering's priority (NrPriority); kept while Off / Custom
    int nrHdrProtect = kAuto;                    // HL-1: NrHdrProtect 1 / kOff; kAuto = absent = kNrHdrProtectDefault (NrHdrProtectOn)
    int sdrToHdr = kAuto;   // kAuto, kOff, 1 = on
    HdrBoost hdrBoost = HdrBoost::Auto;
    HdrMethod hdrMethod = HdrMethod::Auto;
    bool sdrGamma24 = false;   // decode SDR with 2.4 instead of 2.2 (hidden)
    HdrToSdr hdrToSdr = HdrToSdr::Auto;   // registry only (HdrToSdr), like SdrGamma
    bool hdrLimit = true;      // SDR to HDR: the bright-scene limiter (both methods)
    OsdMode osd = OsdMode::Brief;
    BatteryMode onBattery = BatteryMode::Light;
    int hdrPin = 2;            // HdrPin: 0 Off, 1 PushMPC only, 2 Everywhere (= int(pm::hdr::PinMode))
    int displayPeak = 0;       // cd/m2; 0 = Auto (DXGI MaxLuminance). QD-OLED "True Black 400" modes report the same as
                               // their 1000-nit mode: set 400 there
    FgQuality fgQuality = FgQuality::Auto;
    AutoPreset preset = AutoPreset::Visuals;
    FgMethod fgMethod = FgMethod::Auto;
    VrrMode vrr = VrrMode::Auto;
    Upscaler upscaler = Upscaler::Auto;
    std::wstring animeModel;   // AnimeModel: "" = Auto, else a pmml model id (PushMpcAnimeSr.h)
    UpscaleTarget target = UpscaleTarget::Screen;
    CleanStrength strength = CleanStrength::Strong;
    VsrStyle vsrStyle = VsrStyle::Auto;
    int deband = kAuto;     // kAuto, kOff, 1 = on
    DebandStrength debandStrength = DebandStrength::Medium;
    int grainRemoval = kAuto;  // kAuto, kOff, 1 = on: film-grain removal (pushcore grainRemoval 2 / 0 / 1)
    double grainStrength = 0.8; // GrainStrength: factor on the measured grain level (pushcore grainStrength)
    int subtitleHold = kAuto;  // kAuto, kOff, 1 = on (PushFPS 4.5's Subtitle Hold, only while frame generation runs)
    int hudLock = kAuto;       // kAuto, kOff, 1 = on: Live HUD Lock ("Steady logos", pushcore hudLock; only while frame generation runs)
    int animation = kAuto;     // kAuto, kOff, 1 = on: held-frame re-timing (pushcore heldFrames) and Auto's animation tuning
    int animMode = kAuto;      // kAuto, or PUSHCORE_ANIM_*: 0 Full, 1 Camera only, 2 Off (AnimationMode)
    int holdTransients = kAuto;   // kAuto, kOff, 1 = on
    int holdUnexplained = kAuto;  // kAuto, kOff, 1 = on ("Pop-in protection", P55; Auto = on)
    int lineArt = kAuto;          // kAuto, kOff, 1 = on
    bool frameLog = false;   // the per-frame CSVs (about 150 kB a minute): for troubleshooting, off unless asked for
    bool operator==(const Settings&) const = default;
};

// PushFPS's look presets (qml/Veyra/PushQuickSetup.qml): tone / structure
inline void StrengthValues(CleanStrength s, float& tone, float& structure)
{
    switch (s) {
    case CleanStrength::Subtle: tone = 0.4f; structure = 0.5f; break;
    case CleanStrength::Balanced: tone = 0.7f; structure = 0.8f; break;
    default: tone = 1.0f; structure = 1.0f; break;
    }
}
// HL-1b default Off (user 12-08: follow Veyra 2.2.5's developer, whose engine default is off). Its home is the Auto policy
// data once that has a runtime reader and a default key (logic/auto/policy.h P2): ONE constant until then.
inline constexpr bool kNrHdrProtectDefault = false;
inline bool NrHdrProtectOn(int v) { return v == kAuto ? kNrHdrProtectDefault : v == 1; }
inline bool NrUnit(float v) { return std::isfinite(v) && v >= 0.0f && v <= 1.0f; }
// What Neural Rendering runs with (Custom; its own Auto runs as Off until it passes its gate): the strength preset,
// then the exact tone / structure where set
inline void NrLook(const Settings& s, float& tone, float& structure)
{
    StrengthValues(s.strength, tone, structure);
    if (NrUnit(s.nrTone)) tone = s.nrTone;
    if (NrUnit(s.nrStructure)) structure = s.nrStructure;
}
inline CleanStrength NearestStrength(float tone, float structure)
{
    const float d[3] = { std::fabs(tone - 0.4f) + std::fabs(structure - 0.5f), std::fabs(tone - 0.7f) + std::fabs(structure - 0.8f),
                         std::fabs(tone - 1.0f) + std::fabs(structure - 1.0f) };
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
inline const wchar_t* UpscalerStr(Upscaler u) { return u == Upscaler::Rtx ? L"RTX" : u == Upscaler::Fsr ? L"FSR" : u == Upscaler::Nis ? L"NIS" : u == Upscaler::Xess ? L"XeSS" : u == Upscaler::IntelVsr ? L"IntelVSR" : u == Upscaler::Anime ? L"Anime" : L"Auto"; }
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
// GrainStrength: a decimal factor, 0.05..2.0; empty, unparsable or out of range = 0.8
inline double ParseGrainStrength(const std::wstring& s)
{
    if (s.empty()) return 0.8;
    wchar_t* end = nullptr; const double v = std::wcstod(s.c_str(), &end);
    return end != s.c_str() && v >= 0.05 && v <= 2.0 ? v : 0.8;
}
// The one writer of the decimal settings: two decimals when they read back exactly (as a hand-edited value looks),
// else the fewest significant digits that read back as the same float / double, so Load(Save(v)) == v
template <class T> std::wstring DecimalStr(T v)
{
    wchar_t b[40]; std::swprintf(b, 40, L"%.2f", double(v));
    for (int p = 1; p <= 17 && T(std::wcstod(b, nullptr)) != v; ++p) std::swprintf(b, 40, L"%.*g", p, double(v));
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
// Off), Off = Off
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
// The stored menu: NeuralRendering / CleanUp (NrFromStored) and NrAutoPreset (absent or unknown = Balanced)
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

inline std::wstring RegReadStr(HKEY k, const wchar_t* name)
{
    wchar_t buf[256] = {};
    DWORD sz = sizeof(buf) - 2, type = 0;
    if (k && RegQueryValueExW(k, name, nullptr, &type, (BYTE*)buf, &sz) == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ)) return buf;
    if (k && RegQueryValueExW(k, name, nullptr, &type, nullptr, nullptr) == ERROR_SUCCESS && type == REG_DWORD) {
        DWORD d = 0; sz = sizeof(d);
        if (RegQueryValueExW(k, name, nullptr, &type, (BYTE*)&d, &sz) == ERROR_SUCCESS) return std::to_wstring(d);
    }
    return {};
}
inline bool RegReadBool(HKEY k, const wchar_t* name, bool def)
{
    DWORD d = 0, sz = sizeof(d), type = 0;
    if (k && RegQueryValueExW(k, name, nullptr, &type, (BYTE*)&d, &sz) == ERROR_SUCCESS && type == REG_DWORD) return d != 0;
    const std::wstring s = RegReadStr(k, name);
    return s.empty() ? def : ParseOnOff(s, def ? 1 : 0) == 1;
}

inline Settings LoadSettings()
{
    Settings s;
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, SettingsKey().c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return s;
    s.enable = RegReadBool(k, L"Enable", true);
    s.smoother = ParseChoice(RegReadStr(k, L"Smoother"), 2, kMaxSmoother, kAuto);
    s.sharper = ParseChoice(RegReadStr(k, L"Sharper"), 1, 4, kAuto);
    NrMenuFromStored(RegReadStr(k, L"NeuralRendering"), RegReadStr(k, L"CleanUp"), RegReadStr(k, L"NrAutoPreset"), s.cleanUp, s.nrPreset);
    s.nrPriority = ParseNrPriority(RegReadStr(k, L"NrPriority"), NrPriority::Visuals);
    s.nrHdrProtect = ParseOnOff(RegReadStr(k, L"NrHdrProtect"), kAuto);
    s.nrTone = ParseNrUnit(RegReadStr(k, L"NrTone"));
    s.nrStructure = ParseNrUnit(RegReadStr(k, L"NrStructure"));
    s.sdrToHdr = ParseOnOff(RegReadStr(k, L"SdrToHdr"), kAuto);
    s.preset = ParseAutoPreset(RegReadStr(k, L"AutoPreset"), AutoPreset::Visuals);
    const std::wstring q = RegReadStr(k, L"FgQuality");
    s.fgQuality = _wcsicmp(q.c_str(), L"High") == 0 ? FgQuality::High : _wcsicmp(q.c_str(), L"Low") == 0 ? FgQuality::Low
                : _wcsicmp(q.c_str(), L"Medium") == 0 ? FgQuality::Medium : FgQuality::Auto;
    // settings saved before version 2 wrote "Medium" as the default: that is Auto now (Medium, High where it fits)
    const int version = _wtoi(RegReadStr(k, L"SettingsVersion").c_str());
    if (version < 2 && s.fgQuality == FgQuality::Medium) s.fgQuality = FgQuality::Auto;
    const std::wstring fm = RegReadStr(k, L"FgMethod");
    s.fgMethod = _wcsicmp(fm.c_str(), L"VFG") == 0 ? FgMethod::Vfg : (_wcsicmp(fm.c_str(), L"DLSSG") == 0 || _wcsicmp(fm.c_str(), L"DLSS-G") == 0) ? FgMethod::Dlssg
               : _wcsicmp(fm.c_str(), L"PushFlow") == 0 ? FgMethod::PushFlow : _wcsicmp(fm.c_str(), L"FSR") == 0 ? FgMethod::Fsr
               : (_wcsicmp(fm.c_str(), L"AMDFRC") == 0 || _wcsicmp(fm.c_str(), L"FRC") == 0) ? FgMethod::AmdFrc : _wcsicmp(fm.c_str(), L"NVOF") == 0 ? FgMethod::Nvof
               : (_wcsicmp(fm.c_str(), L"XeFG") == 0 || _wcsicmp(fm.c_str(), L"XeSSFG") == 0) ? FgMethod::XeFg : _wcsicmp(fm.c_str(), L"VPL") == 0 ? FgMethod::Vpl
               : _wcsicmp(fm.c_str(), L"HELIXFG") == 0 ? FgMethod::HelixFg : FgMethod::Auto;
    const std::wstring vr = RegReadStr(k, L"Vrr");
    s.vrr = _wcsicmp(vr.c_str(), L"On") == 0 ? VrrMode::On : _wcsicmp(vr.c_str(), L"Off") == 0 ? VrrMode::Off : VrrMode::Auto;
    const std::wstring up = RegReadStr(k, L"Upscaler");
    s.upscaler = _wcsicmp(up.c_str(), L"RTX") == 0 ? Upscaler::Rtx : _wcsicmp(up.c_str(), L"FSR") == 0 ? Upscaler::Fsr : _wcsicmp(up.c_str(), L"NIS") == 0 ? Upscaler::Nis
               : _wcsicmp(up.c_str(), L"XeSS") == 0 ? Upscaler::Xess : (_wcsicmp(up.c_str(), L"IntelVSR") == 0 || _wcsicmp(up.c_str(), L"IVSR") == 0) ? Upscaler::IntelVsr : _wcsicmp(up.c_str(), L"Anime") == 0 ? Upscaler::Anime : Upscaler::Auto;
    s.animeModel = RegReadStr(k, L"AnimeModel");
    if (_wcsicmp(s.animeModel.c_str(), L"Auto") == 0) s.animeModel.clear();
    const std::wstring t = RegReadStr(k, L"UpscaleTarget");
    s.target = _wcsicmp(t.c_str(), L"1440p") == 0 ? UpscaleTarget::P1440 : _wcsicmp(t.c_str(), L"4K") == 0 ? UpscaleTarget::K4
             : _wcsicmp(t.c_str(), L"5K") == 0 ? UpscaleTarget::K5 : UpscaleTarget::Screen;
    const std::wstring c = RegReadStr(k, L"CleanUpStrength");
    s.strength = ParseStrength(c);
    const std::wstring v = RegReadStr(k, L"VsrStyle");
    s.vsrStyle = (_wcsicmp(v.c_str(), L"HighBitrate") == 0 || _wcsicmp(v.c_str(), L"High bitrate") == 0) ? VsrStyle::HighBitrate
               : _wcsicmp(v.c_str(), L"Streaming") == 0 ? VsrStyle::Streaming : _wcsicmp(v.c_str(), L"Standard") == 0 && version >= 2 ? VsrStyle::Standard : VsrStyle::Auto;
    s.deband = ParseOnOff(RegReadStr(k, L"Deband"), kAuto);
    s.grainRemoval = ParseOnOff(RegReadStr(k, L"GrainRemoval"), kAuto);
    s.grainStrength = ParseGrainStrength(RegReadStr(k, L"GrainStrength"));
    const std::wstring ds = RegReadStr(k, L"DebandStrength");
    s.subtitleHold = ParseOnOff(RegReadStr(k, L"SubtitleHold"), kAuto);
    s.hudLock = ParseOnOff(RegReadStr(k, L"HudLock"), kAuto);
    s.animation = ParseOnOff(RegReadStr(k, L"Animation"), kAuto);
    { const std::wstring am = RegReadStr(k, L"AnimationMode");
      s.animMode = _wcsicmp(am.c_str(), L"Full") == 0 ? 0 : (_wcsicmp(am.c_str(), L"CameraOnly") == 0 || _wcsicmp(am.c_str(), L"Camera only") == 0) ? 1 : _wcsicmp(am.c_str(), L"Off") == 0 ? 2 : kAuto; }
    s.holdTransients = ParseOnOff(RegReadStr(k, L"HoldTransients"), kAuto);
    s.holdUnexplained = ParseOnOff(RegReadStr(k, L"HoldUnexplained"), kAuto);
    s.lineArt = ParseOnOff(RegReadStr(k, L"LineArt"), kAuto);
    s.debandStrength = _wcsicmp(ds.c_str(), L"Low") == 0 ? DebandStrength::Low : _wcsicmp(ds.c_str(), L"High") == 0 ? DebandStrength::High : DebandStrength::Medium;
    const std::wstring hb = RegReadStr(k, L"HdrBoost");
    s.hdrBoost = _wcsicmp(hb.c_str(), L"Off") == 0 ? HdrBoost::Off : _wcsicmp(hb.c_str(), L"Low") == 0 ? HdrBoost::Low
               : _wcsicmp(hb.c_str(), L"Medium") == 0 ? HdrBoost::Medium : _wcsicmp(hb.c_str(), L"High") == 0 ? HdrBoost::High : HdrBoost::Auto;
    const std::wstring hm = RegReadStr(k, L"HdrMethod");
    s.hdrMethod = (_wcsicmp(hm.c_str(), L"RTX") == 0 || _wcsicmp(hm.c_str(), L"RTX Video HDR") == 0) ? HdrMethod::Rtx : HdrMethod::Auto;
    s.sdrGamma24 = RegReadStr(k, L"SdrGamma") == L"2.4";
    { const std::wstring h = RegReadStr(k, L"HdrToSdr");
      s.hdrToSdr = (_wcsicmp(h.c_str(), L"Player") == 0 || _wcsicmp(h.c_str(), L"Renderer") == 0) ? HdrToSdr::Player
                 : _wcsicmp(h.c_str(), L"PushMPC") == 0 ? HdrToSdr::PushMpc : HdrToSdr::Auto; }
    s.hdrLimit = RegReadBool(k, L"HdrLimit", true);
    { const std::wstring h = RegReadStr(k, L"HdrPin"); s.hdrPin = _wcsicmp(h.c_str(), L"Off") == 0 ? 0 : _wcsicmp(h.c_str(), L"PushMPC") == 0 ? 1 : 2; }
    { const int p = _wtoi(RegReadStr(k, L"DisplayPeak").c_str()); s.displayPeak = p >= 100 && p <= 10000 ? p : 0; }
    { const std::wstring o = RegReadStr(k, L"Osd"); s.osd = _wcsicmp(o.c_str(), L"Off") == 0 ? OsdMode::Off : _wcsicmp(o.c_str(), L"Always") == 0 ? OsdMode::Always : OsdMode::Brief; }
    s.onBattery = _wcsicmp(RegReadStr(k, L"OnBattery").c_str(), L"Same") == 0 ? BatteryMode::Same : BatteryMode::Light;
    s.frameLog = RegReadBool(k, L"FrameLog", false);
    RegCloseKey(k);
    return s;
}

inline bool SaveSettings(const Settings& s)
{
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, SettingsKey().c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return false;
    auto str = [&](const wchar_t* n, const std::wstring& v) { RegSetValueExW(k, n, 0, REG_SZ, (const BYTE*)v.c_str(), DWORD((v.size() + 1) * sizeof(wchar_t))); };
    auto dw = [&](const wchar_t* n, bool v) { const DWORD d = v ? 1 : 0; RegSetValueExW(k, n, 0, REG_DWORD, (const BYTE*)&d, sizeof(d)); };
    dw(L"Enable", s.enable);
    str(L"Smoother", ChoiceStr(s.smoother));
    str(L"Sharper", ChoiceStr(s.sharper));
    str(L"NeuralRendering", NrModeStr(s.cleanUp));
    str(L"CleanUp", NrLegacyStr(s.cleanUp));   // legacy mirror: an older build reads only this (Auto there = Off), every preset
    str(L"NrAutoPreset", NrPresetStr(s.nrPreset));   // always written: the preset survives Off and Custom
    str(L"NrPriority", NrPriorityStr(s.nrPriority));   // NRS7: always written, like the preset
    if (s.nrHdrProtect != kAuto) str(L"NrHdrProtect", s.nrHdrProtect == 1 ? L"On" : L"Off"); else RegDeleteValueW(k, L"NrHdrProtect");   // pinned only
    str(L"SdrToHdr", OnOffStr(s.sdrToHdr));
    str(L"AutoPreset", AutoPresetStr(s.preset));
    str(L"FgQuality", FgQualityStr(s.fgQuality));
    str(L"FgMethod", FgMethodStr(s.fgMethod));
    str(L"Vrr", VrrStr(s.vrr));
    str(L"Upscaler", UpscalerStr(s.upscaler));
    str(L"AnimeModel", s.animeModel.empty() ? std::wstring(L"Auto") : s.animeModel);
    str(L"SettingsVersion", L"2");
    str(L"UpscaleTarget", TargetStr(s.target));
    str(L"CleanUpStrength", StrengthStr(s.strength));
    if (NrUnit(s.nrTone)) str(L"NrTone", NrUnitStr(s.nrTone)); else RegDeleteValueW(k, L"NrTone");
    if (NrUnit(s.nrStructure)) str(L"NrStructure", NrUnitStr(s.nrStructure)); else RegDeleteValueW(k, L"NrStructure");
    str(L"VsrStyle", VsrStyleStr(s.vsrStyle));
    str(L"Deband", OnOffStr(s.deband));
    str(L"DebandStrength", DebandStrengthStr(s.debandStrength));
    str(L"GrainRemoval", OnOffStr(s.grainRemoval));
    str(L"GrainStrength", GrainStrengthStr(s.grainStrength));
    str(L"SubtitleHold", OnOffStr(s.subtitleHold));
    str(L"HudLock", OnOffStr(s.hudLock));
    str(L"Animation", OnOffStr(s.animation));
    str(L"AnimationMode", s.animMode == 0 ? L"Full" : s.animMode == 1 ? L"CameraOnly" : s.animMode == 2 ? L"Off" : L"Auto");
    str(L"HoldTransients", OnOffStr(s.holdTransients));
    str(L"HoldUnexplained", OnOffStr(s.holdUnexplained));
    str(L"LineArt", OnOffStr(s.lineArt));
    str(L"HdrBoost", HdrBoostStr(s.hdrBoost));
    str(L"HdrMethod", HdrMethodStr(s.hdrMethod));
    dw(L"HdrLimit", s.hdrLimit);
    str(L"HdrPin", s.hdrPin == 0 ? L"Off" : s.hdrPin == 1 ? L"PushMPC" : L"Everywhere");
    str(L"DisplayPeak", s.displayPeak ? std::to_wstring(s.displayPeak) : std::wstring(L"Auto"));
    str(L"Osd", s.osd == OsdMode::Off ? L"Off" : s.osd == OsdMode::Always ? L"Always" : L"Brief");
    str(L"OnBattery", s.onBattery == BatteryMode::Same ? L"Same" : L"Light");
    // SdrGamma and HdrToSdr are registry-only (never written here, so the page keeps them)
    dw(L"FrameLog", s.frameLog);
    RegCloseKey(k);
    return true;
}

} // namespace pm
