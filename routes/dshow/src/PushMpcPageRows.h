#pragma once
// The settings page's rows: the ONE list that says which control holds which setting, used in both directions. PageShow
// writes a Settings to the controls; PageRead starts from the Settings the page SHOWED and takes over only the rows whose
// control no longer shows that value; ReadPage puts just those rows onto what is stored now. So a row without a control, a
// control without a row for the value (a combo with nothing selected), a value the control can only show rounded (an explicit
// Off shown as the default Off) and a row another writer changed while the page was open all keep what is stored
// (tests/contract/settings_corpus.cpp, app_bridge.cpp).
// Dlg = the controls: sel / set (combo index, -1 = nothing selected), checked / check, text / setText, curve / setCurve (the
// HDR curve's id). The filter's is the dialog, the contract's a plain map.
#include "PushMpcAuto.h"   // kUpRows: the upscaler combo's rows
#include "resource.h"
#include "../../../logic/settings/settings_table.h"
#include "../../../logic/auto/policy_set.h"   // PolicyRow: the loaded policy set
#include "../../../platform/os/writer_lock.h"   // StoreSave
#include "../../../base/utf8.h"   // stored::Wide: a preset's label as the combo shows it
#include <format>
#include <string_view>
#include <vector>

namespace pm {
// combo index <-> value. Level: Auto 0, Off 1, then the levels from `First` on (Smoother 2 = 2x, Sharper and on/off 1)
template <int First> struct Level {
    static int idx(int v) { return v == kAuto ? 0 : v == kOff ? 1 : v + 2 - First; }
    static int val(int i) { return i == 0 ? kAuto : i == 1 ? kOff : i - 2 + First; }
};
template <class E> struct Plain { static int idx(E v) { return int(v); } static E val(int i) { return E(i); } };                            // the enum's own order
template <class E> struct AutoFirst { static int idx(E v) { return v == E::Auto ? 0 : int(v) + 1; } static E val(int i) { return i == 0 ? E::Auto : E(i - 1); } };   // Auto is the enum's last value
struct NrHdrPin { static int idx(int v) { return PinIdx(v, kNrHdrProtectDefault); } static int val(int i) { return PinVal(i, kNrHdrProtectDefault); } };
struct DrawnMotion { static int idx(int v) { return v < 0 ? 0 : v + 1; } static int val(int i) { return i == 0 ? kAuto : i - 1; } };
struct PolicyRow {   // S12: the Auto preset combo lists the loaded policy set (S13: its listed entries); a stored id it does not list selects nothing (kept on Apply)
    static int idx(const std::string& v) { const auto e = policy::Listed(); for (size_t i = 0; i < e.size(); ++i) if (policy::SameId(e[i]->id, v)) return int(i); return -1; }
    static std::string val(int i) { return policy::Listed()[size_t(i)]->id; }
    static std::vector<std::wstring> items() { std::vector<std::wstring> w; for (const policy::MenuItem& m : policy::Menu()) w.push_back(stored::Wide(m.label)); return w; }   // S23: Menu = Listed, idx order
};
struct UpscalerRow {
    static int idx(Upscaler v) { return int(std::find_if(std::begin(kUpRows), std::end(kUpRows), [&](const UpRow& r) { return r.v == v; }) - kUpRows); }
    static Upscaler val(int i) { return size_t(i) < std::size(kUpRows) ? kUpRows[i].v : Upscaler::Off; }   // past the rows: Off, which no item shows
};

// a combo row's items: the descriptor's shown words (the row's say, else its word; schema/settings.json), in the order the
// row's own map gives the combo, so the items cannot drift from what PageShow selects and PageRead stores. A row passed
// without its words takes its map's own items (PolicyRow) or keeps the list the page fills itself (numbers, GPU names, runtime Auto words).
template <class Map, size_t N> std::vector<std::wstring> ComboWords(const settings::Word (&w)[N])
{
    std::vector<std::wstring> items;
    for (int i = 0; Map::idx(Map::val(i)) == i; ++i) {
        std::wstring t = ShownWord(w, int(Map::val(i)));
        if (t.empty()) break;
        items.push_back(std::move(t));
    }
    return items;
}
template <class Dlg> struct PageFill {
    Dlg& d;
    template <class Map, class V, size_t N> void combo(int id, const V&, const settings::Word (&w)[N]) { d.fill(id, ComboWords<Map>(w)); }
    template <class Map, class V> void combo(int id, const V&) { if constexpr (requires { Map::items(); }) d.fill(id, Map::items()); }   // S23: a row map with its own items (PolicyRow)
    template <class... A> void check(A&&...) {}
    template <class... A> void nrMenu(int id, A&&...) { std::vector<std::wstring> items; for (int i = 0; i <= kNrPageCustom; ++i) items.push_back(NrPageLabel(i)); d.fill(id, items); }   // NrPageIndex order
    template <class... A> void peak(A&&...) {}
    template <class... A> void curve(A&&...) {}
};
template <class Dlg> struct PageShow {
    Dlg& d;
    template <class Map, class V, class... W> void combo(int id, const V& v, const W&...) { d.set(id, Map::idx(v)); }
    void check(int id, bool v) { d.check(id, v); }
    void nrMenu(int id, int mode, NrPreset preset) { d.set(id, NrPageIndex(mode, preset)); }
    void peak(int id, int nits) { d.setText(id, nits ? std::to_wstring(nits) : L"Auto"); }
    void curve(const std::string& v) { d.setCurve(v); }
};
template <class Dlg> struct PageRead {
    const Dlg& d;
    template <class Map, class V, class... W> void combo(int id, V& v, const W&...) { const int i = d.sel(id); if (i >= 0 && i != Map::idx(v)) v = Map::val(i); }
    void check(int id, bool& v) { v = d.checked(id); }
    void nrMenu(int id, int& mode, NrPreset& preset) { const int i = d.sel(id); if (i >= 0 && i != NrPageIndex(mode, preset)) NrFromPageIndex(i, preset, mode, preset); }   // Off and Custom keep the stored preset
    void peak(int id, int& nits) { const int p = _wtoi(d.text(id).c_str()); nits = p >= kDisplayPeakMin && p <= kDisplayPeakMax ? p : 0; }
    void curve(std::string& v) { v = d.curve(); }
};
// showPlaying: the "Drawn motion" row is that show's own choice then, not a setting of this list
template <class Rows, class S> void PageRows(Rows r, S& s, bool showPlaying)
{
    using OnOff = Level<1>;
    r.check(IDC_PM_ENABLE, s.enable);
    r.template combo<Level<2>>(IDC_PM_SMOOTH, s.smoother);
    r.template combo<Level<1>>(IDC_PM_SHARP, s.sharper);
    r.nrMenu(IDC_PM_CLEAN, s.cleanUp, s.nrPreset);
    r.template combo<NrHdrPin>(IDC_PM_NRHDR, s.nrHdrProtect);
    r.curve(s.hdrCurve);
    r.template combo<OnOff>(IDC_PM_HDR, s.sdrToHdr, settings::kWords_sdrToHdr);
    r.template combo<Plain<HdrBoost>>(IDC_PM_HDRBOOST, s.hdrBoost, settings::kWords_hdrBoost);
    r.template combo<Plain<HdrMethod>>(IDC_PM_HDRMETHOD, s.hdrMethod, settings::kWords_hdrMethod);
    r.peak(IDC_PM_DISPPEAK, s.displayPeak);
    r.template combo<Plain<OsdMode>>(IDC_PM_OSD, s.osd, settings::kWords_osd);
    r.template combo<Plain<OsdDetail>>(IDC_PM_OSDDETAIL, s.osdDetail, settings::kWords_osdDetail);
    r.template combo<Plain<BatteryMode>>(IDC_PM_BATTERY, s.onBattery, settings::kWords_onBattery);
    r.template combo<Plain<OsdCorner>>(IDC_PM_OSDCORNER, s.osdCorner, settings::kWords_osdCorner);
    r.template combo<PolicyRow>(IDC_PM_PRESET, s.preset);   // the loaded policy set's names (PolicyRow::items)
    r.template combo<AutoFirst<FgQuality>>(IDC_PM_FGQ, s.fgQuality, settings::kWords_fgQuality);
    r.template combo<Plain<FgMethod>>(IDC_PM_FGMETHOD, s.fgMethod);
    r.template combo<Plain<VrrMode>>(IDC_PM_VRR, s.vrr, settings::kWords_vrr);
    r.template combo<UpscalerRow>(IDC_PM_UPSCALER, s.upscaler, settings::kWords_upscaler);
    r.template combo<Plain<UpscaleTarget>>(IDC_PM_TARGET, s.target, settings::kWords_target);
    r.template combo<Plain<CleanStrength>>(IDC_PM_STRENGTH, s.strength, settings::kWords_strength);
    r.template combo<AutoFirst<VsrStyle>>(IDC_PM_STYLE, s.vsrStyle, settings::kWords_vsrStyle);
    r.template combo<OnOff>(IDC_PM_DEBAND, s.deband, settings::kWords_deband);
    r.template combo<OnOff>(IDC_PM_GRAIN, s.grainRemoval, settings::kWords_grainRemoval);
    r.template combo<Plain<DebandStrength>>(IDC_PM_DBSTR, s.debandStrength, settings::kWords_debandStrength);
    r.template combo<OnOff>(IDC_PM_SUBHOLD, s.subtitleHold);
    r.template combo<OnOff>(IDC_PM_HUDLOCK, s.hudLock);
    r.template combo<OnOff>(IDC_PM_ANIM, s.animation, settings::kWords_animation);
    r.template combo<OnOff>(IDC_PM_FLASH, s.holdTransients);
    r.template combo<OnOff>(IDC_PM_POPIN, s.holdUnexplained);
    if (!showPlaying) r.template combo<DrawnMotion>(IDC_PM_ANIMMODE, s.animMode, settings::kWords_animMode);
    r.check(IDC_PM_FRAMELOG, s.frameLog);
    r.check(IDC_PM_HDRLIMIT, s.hdrLimit);
}
// the rows the user changed since the page showed `shown`, onto s (what is stored now)
template <class Dlg> void ReadPage(const Dlg& d, const Settings& shown, Settings& s, bool showPlaying)
{
    const Settings stored = s;
    Settings page = shown;
    PageRows(PageRead<Dlg>{ d }, page, showPlaying);
    for (int i = 0; i < settings::kCount; ++i) settings::Visit(s, i, [](auto& to, const auto& was, const auto& is) { if (!(is == was)) to = is; }, shown, page);
    KeepNrExact(s, stored);   // registry only: Custom's exact NrTone / NrStructure, while the strength is unchanged
}
// the log's line for an Apply
inline std::string SavedLine(StoreSave saved, const Settings& s)
{
    if (saved == StoreSave::Busy) return "settings NOT saved: another program is changing them";
    if (saved == StoreSave::Failed) return "settings NOT saved: Windows did not keep them";
    const auto n = [](const std::wstring& w) { std::string t; for (wchar_t c : w) t += char(c); return t; };   // ASCII labels
    return std::format("settings saved (enable {}, Auto preset {}, smoother {}, sharper {}, Neural Rendering {}, SDR to HDR {}, FG quality {}, upscale to {}, Neural Rendering Custom strength {}, "
        "upscale style {}, deband {} ({}), frame log {}, FG method {}, VRR {}, upscaler {}, Veyra's HDR curve {}, Neural Rendering highlight protection {})",
        s.enable, s.preset,n(ChoiceStr(s.smoother)), n(ChoiceStr(s.sharper)), n(NrPageLabel(NrPageIndex(s.cleanUp, s.nrPreset))), n(OnOffStr(s.sdrToHdr)),
        n(FgQualityStr(s.fgQuality)), n(TargetStr(s.target)), n(StrengthLabel(s.strength)), n(VsrStyleStr(s.vsrStyle)), n(OnOffStr(s.deband)), n(DebandStrengthStr(s.debandStrength)), s.frameLog,
        n(FgMethodStr(s.fgMethod)), n(VrrStr(s.vrr)), n(UpscalerStr(s.upscaler)), s.hdrCurve.empty() ? "Off" : s.hdrCurve, NrHdrProtectOn(s.nrHdrProtect) ? "on" : "off");
}
}  // namespace pm
