#pragma once
// The settings page's rows: the ONE walk that says which control holds which setting, used in both directions. PageShow
// writes a Settings to the controls; PageRead starts from the Settings the page SHOWED and takes over only the rows whose
// control no longer shows that value; ReadPage puts just those rows onto what is stored now. So a row without a control, a
// control without a row for the value (a combo with nothing selected), a value the control can only show rounded (an explicit
// Off shown as the default Off) and a row another writer changed while the page was open all keep what is stored
// (tests/contract/settings_corpus.cpp, app_bridge.cpp).
// Dlg = the controls: sel / set (combo index, -1 = nothing selected), checked / check, text / setText, curve / setCurve (the
// HDR curve's id). The filter's is the dialog, the contract's a plain map.
#include "../../../logic/auto/provider_caps.h"   // ValueCap: a capped row's capability per item (schema/auto/needs.json)
#include "resource.h"
#include "page_table.h"   // page::kRows: the page's rows in order (generated from schema/layout.json)
#include "../../../logic/settings/settings_table.h"
#include "../../../logic/auto/policy_set.h"   // PolicyRow: the loaded policy set
#include "../../../platform/os/writer_lock.h"   // StoreSave
#include "../../../base/utf8.h"   // stored::Wide: a preset's label as the combo shows it
#include <format>
#include <string_view>
#include <type_traits>
#include <vector>

namespace pm {
struct PolicyRow {   // S12: the Auto preset combo lists the loaded policy set (S13: its listed entries); a stored id it does not list selects nothing (kept on Apply)
    static int idx(const std::string& v) { const auto e = policy::Listed(); for (size_t i = 0; i < e.size(); ++i) if (policy::SameId(e[i]->id, v)) return int(i); return -1; }
    static std::string val(int i) { return policy::Listed()[size_t(i)]->id; }
    static std::vector<std::wstring> items() { std::vector<std::wstring> w; for (const policy::MenuItem& m : policy::Menu()) w.push_back(stored::Wide(m.label)); return w; }   // S23: Menu = Listed, idx order
};
// a capped row's item capability (its descriptor's capType, needs.json); an item without a needs row throws (the corpus fills them all)
inline uint32_t ItemCap(const settings::Desc& d, double v) { return ValueCap(d.capType, int(v)).value(); }
// a capped row's item word (w: its say word) on this GPU: the name the GPU's family gives the provider (needs.json "names"), else w
inline std::wstring ItemName(const settings::Desc& d, double v, const Gpu& g, std::wstring w)
{ const wchar_t* n = ProviderName(d.capType, int(v), FamilyRow(g.family).id, false); return n ? n : w; }
// a capped row's words once the GPU is known (g): a choice this GPU cannot run says why in its word, a GPU limit apart from
// missing files (pushcore's hardware bit); Auto as is. The page shows these words; the fit check measures them.
inline std::vector<std::wstring> CapWords(const settings::Desc& d, const Gpu* g)
{
    std::vector<std::wstring> w = ItemWords(d); const std::vector<double> v = ItemValues(d);
    for (size_t i = 1; g && i < w.size(); ++i) {
        const uint32_t c = ItemCap(d, v[i]);
        w[i] = ItemName(d, v[i], *g, w[i]) +(g->has(c) ? L"" : g->hw(c) ? L" (files missing)" : L" (not on this GPU)");
    }
    return w;
}
// every combo's items (Dlg::autoState(row): the Auto state a row's Auto word names); capsOnly: only the capped rows again, with the
// GPU's facts (g), once the GPU is known; a capped row is a choice (enabled) while two or more of its items run (with one, Auto runs it)
template <class Dlg> struct PageFill {
    Dlg& d; const Gpu* g = nullptr; bool capsOnly = false;
    template <class T> void combo(int id, const T&, int row)
    {
        const settings::Desc& r = settings::kTable[row];
        if (*r.capType) {
            const std::vector<std::wstring> w = CapWords(r, g); d.fill(id, w);
            const std::vector<double> v = ItemValues(r); int runs = 0;
            for (size_t i = 1; g && i < w.size(); ++i) runs += g->has(ItemCap(r, v[i]));
            d.enable(id, !g || runs >= 2);
        } else if (!capsOnly) d.fill(id, ItemWords(r, d.autoState(row)));
    }
    void policy(int id, const std::string&) { if (!capsOnly) d.fill(id, PolicyRow::items()); }
    void check(int, bool) {}
    template <class A, class B> void joined(int id, int row, const A&, const B&) { if (!capsOnly) d.fill(id, JoinWords(settings::kTable[row])); }
    void peak(int id, int, int row)   // Auto, then the row's suggested figures (a typed row takes any figure in range)
    {
        const settings::Desc& r = settings::kTable[row]; std::vector<std::wstring> w = Split(r.suggest, '|'); w.insert(w.begin(), ShownWord(r.words, r.nWords, 0));
        if (!capsOnly) d.fill(id, w);
    }
    void curve(const std::string&) {}
};
template <class Dlg> struct PageShow {
    Dlg& d;
    template <class T> void combo(int id, const T& v, int row) { d.set(id, ItemIdx(settings::kTable[row], double(int(v)))); }
    void policy(int id, const std::string& v) { d.set(id, PolicyRow::idx(v)); }
    void check(int id, bool v) { d.check(id, v); }
    template <class A, class B> void joined(int id, int row, const A& a, const B& b) { d.set(id, JoinIdx(settings::kTable[row], double(int(a)), double(int(b)))); }
    void peak(int id, int nits, int) { d.setText(id, nits ? std::to_wstring(nits) : L"Auto"); }
    void curve(const std::string& v) { d.setCurve(v); }
};
template <class Dlg> struct PageRead {
    const Dlg& d;
    template <class T> void combo(int id, T& v, int row)
    {
        const settings::Desc& r = settings::kTable[row]; const int i = d.sel(id);
        if (i >= 0 && i != ItemIdx(r, double(int(v)))) v = T(int(ItemVal(r, i)));
    }
    void policy(int id, std::string& v) { const int i = d.sel(id); if (i >= 0 && i != PolicyRow::idx(v)) v = PolicyRow::val(i); }
    void check(int id, bool& v) { v = d.checked(id); }
    template <class A, class B> void joined(int id, int row, A& a, B& b)   // an item outside the joined ones keeps the joined row's value
    {
        const settings::Desc& r = settings::kTable[row]; const int i = d.sel(id);
        if (i < 0 || i == JoinIdx(r, double(int(a)), double(int(b)))) return;
        const JoinItem x = JoinItems(r)[size_t(i)]; a = A(int(x.v)); if (x.in) b = B(int(x.joined));
    }
    void peak(int id, int& nits, int) { const int p = _wtoi(d.text(id).c_str()); nits = p >= kDisplayPeakMin && p <= kDisplayPeakMax ? p : 0; }
    void curve(std::string& v) { v = d.curve(); }
};
// the page's rows in page::kRows' order (schema/layout.json), each by its kind (page_table.h, worked out from its descriptor in
// schema/settings.json): a check box, a list's text (the loaded presets, Veyra's HDR curve), a typed figure, a drop-down of the
// descriptor's items, or one drop-down for two rows (pageJoin). show: a show plays, so its own rows (perShow) are the caller's.
// Returns the rows it handled (the corpus checks every row of the table is).
template <class Rows, class S> int PageRows(Rows r, S& s, bool show = false)
{
    int n = 0;
    for (const page::Row& p : page::kRows) {
        const settings::Desc& d = settings::kTable[p.row];
        if (show && d.perShow) continue;
        settings::Visit(s, p.row, [&](auto& v) {
            using T = std::remove_cvref_t<decltype(v)>;
            if constexpr (std::is_same_v<T, bool>) { if (p.kind == page::Kind::Check) { r.check(p.ctl, v); ++n; } }
            else if constexpr (std::is_same_v<T, std::string>) {
                if (p.kind != page::Kind::Text) return;
                if (d.list == settings::List::Policy) { r.policy(p.ctl, v); ++n; } else if (d.list == settings::List::HdrCurve) { r.curve(v); ++n; }
            } else if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T>) {
                if (p.kind == page::Kind::Figure) { if constexpr (std::is_same_v<T, int>) { r.peak(p.ctl, v, p.row); ++n; } }
                else if (p.kind == page::Kind::Choice) { r.combo(p.ctl, v, p.row); ++n; }
                else if (p.kind == page::Kind::Joined) settings::Visit(s, d.joinRow, [&](auto& j) {
                    if constexpr (std::is_arithmetic_v<std::remove_cvref_t<decltype(j)>> || std::is_enum_v<std::remove_cvref_t<decltype(j)>>) { r.joined(p.ctl, p.row, v, j); ++n; } });
            }
        });
    }
    return n;
}
// the rows the user changed since the page showed `shown`, onto s (what is stored now); show: as PageRows
template <class Dlg> void ReadPage(const Dlg& d, const Settings& shown, Settings& s, bool show = false)
{
    const Settings stored = s;
    Settings page = shown;
    PageRows(PageRead<Dlg>{ d }, page, show);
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
