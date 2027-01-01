// PushMPC's settings: the values, their words and their parsers. Pure (no OS call, no registry): Auto (Decide), the hosts and
// the checks take a Settings as plain data; what is stored is read and written by stored.h over the same table.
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
#include <mutex>
#include <string>
#include <string_view>
#include <vector>
#include "core_wire.h"   // the settings -> core wire (the rows below, Choice.wire, the hosts' Fill), FindWord
#include "../number.h"          // the one way a decimal number is read and written
#include "../picture/grain.h"   // GrainStrength: its default and range (the one strength rule)

namespace pm {

// a stored / typed word (any case, aliases too) by the setting's generated list; an unknown or empty word = def: the ONE word -> value rule
template <class E, size_t N> E FromWord(const settings::Word (&list)[N], std::wstring_view v, E def)
{
    const settings::Word* w = wire::FindWord(list, int(N), v);
    return w ? E(int(w->v)) : def;
}
// what a person reads for a value: the row's say, else its canonical word (schema/settings.json); "" = the list has no such value
inline std::wstring ShownWord(const settings::Word* list, int n, double v)
{
    const settings::Word* w = std::find_if(list, list + n, [&](const settings::Word& o) { return !o.means && o.v == v; });
    const std::string_view t = w == list + n ? "" : w->say ? w->say : w->word;
    return { t.begin(), t.end() };   // ASCII words
}
template <size_t N> std::wstring ShownWord(const settings::Word (&list)[N], double v) { return ShownWord(list, int(N), v); }
// a list in one string (the core's curve ids by ',', a descriptor's autoSay / suggest by '|'), its pieces as S
template <class S = std::wstring> std::vector<S> Split(std::string_view l, char sep)
{ std::vector<S> v; for (size_t a = 0, b; a < l.size(); a = b + 1) { b = std::min(l.find(sep, a), l.size()); if (b > a) v.emplace_back(l.begin() + a, l.begin() + b); } return v; }

inline constexpr int kAuto = -1, kOff = 0, kDisplayPeakMin = 100, kDisplayPeakMax = 10000;
inline constexpr int kNrCustom = 1, kNrAuto = 2;   // Settings.cleanUp: Neural Rendering's own drop-down (never kAuto)
inline constexpr int kMaxSmoother = int(settings::kTable[settings::kRow_smoother].hi);   // the largest fixed Smoother: fg.multiplier's top level (types.json)

// a descriptor row's items, the one home of their order (b07, B07-4: both pages): its pageItems words in that order, else its words
inline std::vector<const settings::Word*> ItemList(const settings::Desc& d)
{
    std::vector<const settings::Word*> o; const std::string_view p = d.pageItems;
    const auto take = [&](std::string_view w, bool any) { for (int i = 0; i < d.nWords; ++i) if (!d.words[i].means && (any || w == d.words[i].word)) o.push_back(&d.words[i]); };
    if (p.empty()) take({}, true);
    for (size_t a = 0, b = 0; !p.empty() && b != p.size(); a = b + 1) { b = std::min(p.find('|', a), p.size()); take(p.substr(a, b - a), false); }
    return o;
}
// the drop-down's values: the items', then a ranged row's figures lo..hi no word names
inline std::vector<double> ItemValues(const settings::Desc& d)
{
    std::vector<double> v; for (const settings::Word* w : ItemList(d)) v.push_back(w->v);
    for (int x = int(d.lo); d.ranged && !*d.pageItems && x <= int(d.hi); ++x) if (std::find(v.begin(), v.end(), double(x)) == v.end()) v.push_back(x);
    return v;
}
// the item showing v: a word of the row its pageItems leave out shows as the first item; any other value selects nothing (-1)
inline int ItemIdx(const settings::Desc& d, double v)
{
    const std::vector<double> l = ItemValues(d);
    const auto i = std::find(l.begin(), l.end(), v) - l.begin();
    const bool word = std::any_of(d.words, d.words + d.nWords, [&](const settings::Word& w) { return !w.means && w.v == v; });
    return i < std::ssize(l) ? int(i) : *d.pageItems && word ? 0 : -1;
}
inline double ItemVal(const settings::Desc& d, int i) { return ItemValues(d).at(size_t(i)); }
// the items' words: the row's say, else its word; a ranged figure reads value + unit; the Auto item of a row with run-time Auto
// words names Auto by its state (autoSay[autoState])
inline std::vector<std::wstring> ItemWords(const settings::Desc& d, int autoState = 0)
{
    std::vector<std::wstring> items;
    for (double v : ItemValues(d)) {
        std::wstring t = v == kAuto && *d.autoSay && autoState >= 0 ? Split(d.autoSay, '|').at(size_t(autoState)) : ShownWord(d.words, d.nWords, v);
        if (t.empty() && d.ranged) { t = std::to_wstring(int(v)); for (const char* u = d.unit; *u; ++u) t += wchar_t(*u); }
        items.push_back(std::move(t));
    }
    return items;
}
// a row whose one drop-down also serves another (settings.json pageJoin): its items with the item joinAt replaced by the joined
// row's items; in = the item sets the joined row too (joined = its value), else the joined row keeps what it has
struct JoinItem { double v, joined; bool in; };
inline std::vector<JoinItem> JoinItems(const settings::Desc& d)
{
    std::vector<JoinItem> o;
    for (double v : ItemValues(d))
        if (d.joinRow >= 0 && v == d.joinAt) for (double j : ItemValues(settings::kTable[d.joinRow])) o.push_back({ v, j, true });
        else o.push_back({ v, 0, false });
    return o;
}
inline int JoinIdx(const settings::Desc& d, double v, double joined)   // the item showing the two values (-1 none)
{
    const std::vector<JoinItem> o = JoinItems(d);
    for (size_t i = 0; i < o.size(); ++i) if (o[i].v == v && (!o[i].in || o[i].joined == joined)) return int(i);
    return -1;
}
inline std::vector<std::wstring> JoinWords(const settings::Desc& d)   // the joined row's word, else the row's own
{
    std::vector<std::wstring> w;
    for (const JoinItem& x : JoinItems(d)) { const settings::Desc& r = x.in ? settings::kTable[d.joinRow] : d; w.push_back(ShownWord(r.words, r.nWords, x.in ? x.joined : x.v)); }
    return w;
}

enum class FgQuality { Low = 0, Medium = 1, High = 2, Auto = 3 };   // PushFlow: Low / Medium / High = Fast / Balanced / Quality
// Frame generation method (pushcore PUSHCORE_FG_* + 1; Auto = by GPU family and budget)
enum class FgMethod { VfgEma = -1, Auto = 0, Vfg = 1, Dlssg = 2, PushFlow = 3, Fsr = 4, AmdFrc = 5, Nvof = 6, XeFg = 7, Vpl = 8, HelixFg = 9 };   // index - 1 = PUSHCORE_FG_*. VfgEma: only a store typed by hand says it, for the pmml engines
enum class VrrMode { Auto = 0, On = 1, Off = 2 };   // Auto: detected (NVIDIA G-SYNC state); On / Off: assume VRR / fixed refresh
// RTX VSR on NVIDIA RTX; XeSS SR or Intel VSR on Intel when they fit; else FSR; Anime = AnimeModel through pmml. Auto: on
// animation, the best fitting anime upscaler where RTX VSR is not
enum class Upscaler { Off = -1, Auto = 0, Rtx = 1, Fsr = 2, Nis = 3, Xess = 4, IntelVsr = 5, Anime = 7, Dlss = 9 };   // index - 1 = PUSHCORE_SR_METHOD_* (6: ZLUDA VSR, pushcore-side only; 8: plain resize, reported only). Off: only settings.ini says it, for the portable engines
#include "provider_names.h"   // the providers' short labels by type value and GPU family (schema/auto/needs.json "names", generated)
enum class PortableMotion { Auto = 0, Blocks = 1, Nvof = 2, Hybrid = 3 };   // Auto: hybrid where NVIDIA optical flow is there, else the block matcher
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
    int hdr10PlusGaming = 1;   // Hdr10PlusGaming: 1 Auto, 0 Off (platform/display/hdr_host.h)
    int displayPeak = 0;       // cd/m2; 0 = Auto (DXGI MaxLuminance). QD-OLED "True Black 400" modes report the same as
                               // their 1000-nit mode: set 400 there
    FgQuality fgQuality = FgQuality::Auto;
    std::string preset = settings::kTable[settings::kRow_preset].def;   // S12: Auto's policy by id (policy_set.h); "" = no pick, never stored: At resolves it to types.json defaultPolicy
    FgMethod fgMethod = FgMethod::Auto;
    VrrMode vrr = VrrMode::Auto;
    int vrrSwitch = 0;         // VrrSwitch: 0 Off, 1 On, 2 Experimental (= int(pm::vrr::SwitchMode))
    Upscaler upscaler = Upscaler::Auto;
    std::wstring animeModel;   // AnimeModel: "" = Auto (the best that fits the source and this GPU), else a pmml model id (anime_sr.h)
    UpscaleTarget target = UpscaleTarget::Screen;
    CleanStrength strength = CleanStrength::Strong;   // Neural Rendering strength (CleanUpStrength): PushFPS's presets, Strong its default
    VsrStyle vsrStyle = VsrStyle::Auto;
    int deband = kAuto;     // kAuto, kOff, 1 = on: PushMPC's own deband pass (8-bit SDR sources)
    DebandStrength debandStrength = DebandStrength::Medium;
    int grainRemoval = kAuto;  // kAuto, kOff, 1 = on: film-grain removal (pushcore grainRemoval 2 / 0 / 1); Auto = on while the grain meter has evidence, both Auto presets
    double grainStrength = pm::grain::kStrengthDefault; // GrainStrength: factor on the measured grain level (pushcore grainStrength)
    bool grainRestore = false; // GrainRestore: what removal took goes back over the finished picture (pushcore EXT_GRAIN_BACK); Auto never turns it on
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
        vfgFastFallback = kAuto, flowQuality = kAuto, nvidiaFlowGrid = kAuto, amdFlowHalfRes = kAuto, implHud = kAuto, implSubtitle = kAuto, implRife = kAuto, implNis = kAuto,
        implMotion = kAuto, colorBrightness = kAuto, colorContrast = kAuto, colorSaturation = kAuto, colorWarmth = kAuto,
        twoSteps = kAuto, supersampling = kAuto;   // the two optional ways to enlarge (sizes.h SrWayOf): kAuto = Off, 1 = on; Auto never turns one on
    int areas = 0;               // Areas: boxes added frames leave alone (areas.h Pick: 0 Off, 1..4 a corner, 5 areaList)
    std::string areaList;        // AreaList: the user's own boxes as areas.h Read takes them
    int colourVision = 0;        // ColourVision: colour_vision.h Kind (0 Off, the colour the viewer sees weakly); a person's eyes, so Auto and the presets leave it alone
    int colourVisionStrength = 100;   // its strength in percent, 25..100
    // settings.ini alone has these (store ini), for the portable engines
    int dedup = kAuto;           // kAuto (on), kOff, 1 = on: a repeated frame is recognised
    int portableQuality = kAuto; // kAuto (balanced), 0 fast, 1 balanced, 2 high (8 px vectors at full size)
    std::wstring portableDevice; // "" = Auto (the best Vulkan GPU), cpu (the CPU engine), a number or a part of a name; the file's bytes, one a character
    PortableMotion portableMotion = PortableMotion::Auto;
    int portableThreads = kAuto; // Auto = all hardware threads (at most 16)
    int transitionRules = kAuto; // kAuto (on), kOff, 1 = on: fades and dissolves get their own rules (mpv's Vulkan engine)
    bool noiseFilter = false;    // the Mac's temporal noise filter (VideoToolbox, macOS 26): an optional extra, off unless asked
    float noiseStrength = 0.5f;  // its strength on Apple's 0..1 scale: Subtle 0.25, Balanced 0.5, Strong 0.75
    // the ML engines' own switches, options only (store none): one pass of the flow network for all timesteps (kAuto = the engine's choice),
    // line-art protection, VFG-EMA's measured rows alone
    int mlFlowOnce = kAuto; bool mlLineArt = false, mlVfgOnly = false;
    // the folders Setup writes (read only, not on the page): pmml's runtime, PushFlow's models; every character, "" = none
    std::wstring mlRuntime, mlModels;
    bool operator==(const Settings&) const = default;
};
// CAD-13: equal apart from Auto's runtime delivery cap (autoCap is Auto's own, never the user's setting)
inline bool SameExceptCap(Settings a, const Settings& b) { a.autoCap = b.autoCap; return a == b; }
// S36: the settings in play, ONE owner per player instance: the create read, then every fresh read (an open's, the Auto tick's) replaces
// it; planners and per-frame readers take the latest whole Settings (Read hands it to f under the owner's lock), never a create-time copy.
// S37: Take hands back what it stored, so an open plans from that one snapshot and its readers of the owner see the same values
class InPlay {
public:
    Settings Take(const Settings& fresh) { std::lock_guard<std::mutex> lk(m_lock); m_s = fresh; return m_s; }
    template <class F> auto Read(F&& f) const { std::lock_guard<std::mutex> lk(m_lock); return f(m_s); }
    Settings Now() const { return Read([](const Settings& s) { return s; }); }   // after Read: GCC and clang deduce Read's type at its definition
private:
    mutable std::mutex m_lock; Settings m_s;
};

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
// T5b (2026-11-25): Auto = content-gated where pushcore can gate it: the pass detects
// on every frame and holds only while burned-in text is found. Study on the RTX 5090 (GPU harness, VFG 4x Medium, 720
// source frames per segment): four shows, eight natural segments without burned-in text: the detector alone marked up to
// 6.4 k pixels in three segments (a full hold would have masked them), the gate held in none; a hardsubbed anime pan
// (two lines) marked 78-91 k pixels and the gate held after ~1.5 s. Detection costs about 0.5 ms GPU per source frame at 4K.
// Off switch: PUSHMPC_DISABLE_SUBTITLEHOLDAUTO=1 / HKCU\Software\PushMPC\Unlocks SubtitleHoldAuto = 0 (Auto = off again).
// Live HUD Lock's Auto is the gated lock: it learns and counts on every frame and composes only while a still overlay over a
// moving picture is found, so a picture with nothing to lock comes out bit-identical to the lock off (intel-video 46170111855,
// WARP + PushFlow, the pre-registered rules: logo overlay +32.28 dB, halo / background / whole 0.00, null 28/28 bit-identical,
// slow pan and start-move 0.00, Auto = On on the same frames).
// A switch row's state (PushCoreSettings.subtitleHold / hudLock, the hold flags, the page's Auto word): 0 off, 1 on, 2 Auto held
// only while the core finds it (gated: the row has one in the core, settings.json autoGate); Auto without a gate: the preset's
// autoOn (policy data)
inline int AutoSwitch(int stored, bool autoOn, bool gated) { return stored == kOff ? 0 : stored != kAuto ? 1 : gated ? 2 : int(autoOn); }
// a row's Auto has a gate in the core (wire::kAutoGate); the SubtitleHoldAuto unlock Off (above) takes the subtitle row's away
inline bool AutoGated(int row, bool subtitleAutoUnlock) { return wire::kAutoGate[row] && (subtitleAutoUnlock || row != settings::kRow_subtitleHold); }

// ---- string forms (registry and the page)
inline std::wstring ChoiceStr(int v) { return v == kAuto ? L"Auto" : v == kOff ? L"Off" : std::to_wstring(v); }
inline std::wstring OnOffStr(int v) { return v == kAuto ? L"Auto" : v == kOff ? L"Off" : L"On"; }
inline const wchar_t* FgQualityStr(FgQuality q) { return q == FgQuality::High ? L"High" : q == FgQuality::Low ? L"Low" : q == FgQuality::Medium ? L"Medium" : L"Auto"; }
inline const wchar_t* FgMethodStr(FgMethod m) { switch (m) { case FgMethod::Vfg: return L"VFG"; case FgMethod::Dlssg: return L"DLSSG"; case FgMethod::PushFlow: return L"PushFlow"; case FgMethod::Fsr: return L"FSR"; case FgMethod::AmdFrc: return L"AMDFRC"; case FgMethod::Nvof: return L"NVOF"; case FgMethod::XeFg: return L"XeFG"; case FgMethod::Vpl: return L"VPL"; case FgMethod::HelixFg: return L"HELIXFG"; default: return L"Auto"; } }
// a method's short label (notes, logs): its provider's default (needs.json "names"); family: the GPU's gpu.json id (methods.h); no provider = Auto
inline const wchar_t* FgMethodLabel(FgMethod m, std::string_view family = "") { const wchar_t* n = ProviderName("fg.method", int(m), family, true); return n ? n : L"Auto"; }
inline const wchar_t* VrrStr(VrrMode v) { return v == VrrMode::On ? L"On" : v == VrrMode::Off ? L"Off" : L"Auto"; }
inline const wchar_t* UpscalerStr(Upscaler u) { return u == Upscaler::Rtx ? L"RTX" : u == Upscaler::Fsr ? L"FSR" : u == Upscaler::Nis ? L"NIS" : u == Upscaler::Xess ? L"XeSS" : u == Upscaler::IntelVsr ? L"IntelVSR" : u == Upscaler::Anime ? L"Anime" : u == Upscaler::Dlss ? L"DLSS" : L"Auto"; }
inline const wchar_t* TargetStr(UpscaleTarget t) { return t == UpscaleTarget::P1440 ? L"1440p" : t == UpscaleTarget::K4 ? L"4K" : t == UpscaleTarget::K5 ? L"5K" : L"Screen"; }
// W4a: what the page and the logs show for Custom's strength: the row's say (no preset name reused: Subtle / Balanced are NR Auto presets)
inline std::wstring StrengthLabel(CleanStrength s) { return ShownWord(settings::kWords_strength, int(s)); }
// Custom's strength from a stored or option word: Subtle / Light, Balanced / Medium, anything else Strong (as before)
inline CleanStrength ParseStrength(std::wstring_view v) { return FromWord(settings::kWords_strength, v, CleanStrength::Strong); }
inline const wchar_t* VsrStyleStr(VsrStyle v) { return v == VsrStyle::HighBitrate ? L"HighBitrate" : v == VsrStyle::Streaming ? L"Streaming" : v == VsrStyle::Standard ? L"Standard" : L"Auto"; }
inline const wchar_t* VsrStyleLabel(VsrStyle v) { return v == VsrStyle::HighBitrate ? L"high bitrate (keeps detail)" : v == VsrStyle::Streaming ? L"streaming (cleans hardest)" : L"standard"; }
// HDR boost's highlights against paper white (SDR to HDR's curve; Off and an unresolved Auto: none)
inline float BoostTimes(HdrBoost b) { constexpr float kTimes[] = { 1, 1, 2, 3.2f, 5 }; return kTimes[int(b)]; }   // Auto, Off, Low, Medium, High
inline const wchar_t* HdrBoostStr(HdrBoost b) { switch (b) { case HdrBoost::Off: return L"Off"; case HdrBoost::Low: return L"Low"; case HdrBoost::Medium: return L"Medium"; case HdrBoost::High: return L"High"; default: return L"Auto"; } }
inline const wchar_t* HdrToSdrStr(HdrToSdr m) { return m == HdrToSdr::Player ? L"Player" : m == HdrToSdr::PushMpc ? L"PushMPC" : L"Auto"; }
inline const wchar_t* DebandStrengthStr(DebandStrength d) { return d == DebandStrength::Low ? L"Low" : d == DebandStrength::High ? L"High" : d == DebandStrength::Anime ? L"Anime" : L"Medium"; }

template <size_t N> int ParseChoice(const settings::Word (&list)[N], const std::wstring& s, int lo, int hi, int def)
{
    if (s.empty()) return def;
    const long n = std::wcstol(s.c_str(), nullptr, 10);
    return FromWord(list, s, n >= lo && n <= hi ? int(n) : def);   // the row's words, else the leading number
}
// The one writer of the decimal settings: two decimals when they read back exactly (as a hand-edited value looks),
// else the fewest significant digits that read back as the same float / double, so Load(Save(v)) == v
template <class T> std::wstring DecimalStr(T v)
{
    constexpr int kRoom = 40, kDigits = std::numeric_limits<double>::max_digits10;
    char b[kRoom]; std::snprintf(b, kRoom, "%.2f", double(v));
    for (int p = 1; p <= kDigits && T(std::strtod(b, nullptr)) != v; ++p) std::snprintf(b, kRoom, "%.*g", p, double(v));
    const std::string t = Pointed(b);
    return std::wstring(t.begin(), t.end());
}
inline int ParseOnOff(std::wstring_view v, int def) { return FromWord(settings::kWords_deband, v, def); }   // Auto / Off / On, 0 / 1: the same list for every such row
// Neural Rendering, legacy names (registry CleanUp, option cleanup): Off or On (= Custom). Auto was a choice in older
// versions; it is still accepted (old settings, scripts) and means Off: the general Auto never turns Neural Rendering on.
// Anything else keeps def.
inline int ParseNeuralRendering(std::wstring_view v, int def)
{
    constexpr int kUnknown = 99;
    const int m = FromWord(settings::kWords_cleanUp, v, kUnknown);
    return m == kUnknown ? def : m == kNrAuto ? kOff : m;
}
// Neural Rendering's own drop-down (registry NeuralRendering, option neural_rendering): Off | Auto | Custom; On / 1 =
// Custom, 0 = Off. Auto here is Neural Rendering's own Auto (kNrAuto). Anything else keeps def.
inline int ParseNrMode(std::wstring_view v, int def) { return FromWord(settings::kWords_cleanUp, v, def); }
// Neural Rendering Auto's preset words (registry NrAutoPreset, option neural_rendering_preset); anything else keeps def
inline NrPreset ParseNrPreset(std::wstring_view v, NrPreset def) { return FromWord(settings::kWords_nrPreset, v, def); }
inline const wchar_t* NrPresetStr(NrPreset p)
{
    return p == NrPreset::Subtle ? L"Subtle" : p == NrPreset::Transformative ? L"Transformative" : p == NrPreset::Maximum ? L"Maximum" : L"Balanced";
}
// The whole menu in one word (option neural_rendering): off | auto | custom | on (= custom), or a preset word, bare or as
// auto-<preset> (= Auto with that preset). Plain auto keeps the preset; anything else keeps both.
inline void ParseNrMenu(const std::wstring& s, int& mode, NrPreset& preset)
{
    constexpr NrPreset kNone = NrPreset(-1);
    constexpr settings::Word kPrefix[] = { { "auto-", 0, nullptr } };
    constexpr size_t kLen = 5;   // of "auto-"
    const std::wstring w = s.size() > kLen && wire::FindWord(kPrefix, 1, std::wstring_view(s).substr(0, kLen)) ? s.substr(kLen) : s;
    const NrPreset p = ParseNrPreset(w, kNone);
    if (p != kNone) { mode = kNrAuto; preset = p; return; }
    if (w.size() == s.size()) mode = ParseNrMode(s, mode);   // auto-<unknown> keeps both
}
// W4a: the page's Neural Rendering combo = the cleanUp row's joined items (JoinItems: Off, the Look presets (each runs NR's own
// Auto), Custom); an unknown pair shows as Off
inline int NrPageIndex(int mode, NrPreset preset) { return std::max(0, JoinIdx(settings::kTable[settings::kRow_cleanUp], mode, int(preset))); }
inline const int kNrPageCustom = NrPageIndex(kNrCustom, NrPreset{});
// W4d (user's words): what the combo shows, in NrPageIndex order: the preset's word, else Neural Rendering's (Off / Custom); no "Auto - " prefix
inline std::wstring NrPageLabel(int idx)
{
    const std::vector<std::wstring> w = JoinWords(settings::kTable[settings::kRow_cleanUp]);
    return idx >= 0 && idx < std::ssize(w) ? w[size_t(idx)] : ShownWord(settings::kWords_cleanUp, kOff);
}
// HDRC-2e: the NR rows under the combo: strength for Custom only, highlight protection whenever Neural Rendering is on
struct NrRows { bool strength, hdrProtect; };
inline NrRows NrRowsOn(int idx) { return { idx == kNrPageCustom, idx > 0 }; }
// An Off / On row over an Auto-default value (kAuto = absent = def): the default's item stays unpinned, so an untouched Apply writes nothing
inline int PinIdx(int v, bool def) { return (v == kAuto ? def : v == 1) ? 1 : 0; }
inline int PinVal(int idx, bool def) { return (idx == 1) == def ? kAuto : idx == 1 ? 1 : kOff; }
// HDRC-2e: the HDR curve combo's ids: Off ("") first, then the core's list (PushCoreApi.hdrCurvePresets, Veyra's table); a stored
// id the list lacks (core not loaded yet, or another core) stays as its own item, so Apply never drops it
inline std::vector<std::string> HdrCurveItems(const std::string& coreList, const std::string& stored)
{
    std::vector<std::string> ids = Split<std::string>(coreList, ',');
    ids.insert(ids.begin(), "");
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
    size_t used = 0; const double v = ReadNumber(std::wstring_view(s), &used);
    return used && NrUnit(float(v)) ? float(v) : -1.0f;
}

}  // namespace pm
