// The settings requests of the bridge (bridge.h): read the page's rows, write one of them. Names, words, ranges and labels come from the
// generated settings table (logic/settings/settings_table.h); the values go through the platform's existing store only:
// Store = { Settings type; Load(); Update(fn) -> StoreSave; Follow(now, was); Gpu() -> AppGpu } (store.h). A write changes one member of what
// is stored at that moment; a value the store does not give back as asked is undone by it and refused here.
#pragma once
#include <format>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>
#include "../../logic/auto/anime_sr.h"   // the anime models: the one list, plain data
#include "../../logic/auto/policy_set.h"   // S12: the Auto policies (the preset row's list)
#include "../../logic/picture/areas.h"
#include "../../logic/settings/stored.h"
#include "../../platform/core/loader.h"   // InstalledHdrCurves
#include "../../platform/os/writer_lock.h"   // StoreSave
#include "bridge.h"

namespace pm { namespace app {

inline constexpr const char* kUnknownSetting = "unknownSetting";
inline constexpr const char* kBadValue = "badValue";       // no word of the row and no number in its range
inline constexpr const char* kBusy = "busy";               // another writer holds the store
inline constexpr const char* kNotSaved = "notSaved";       // the store refused the write, or did not keep the value

using settings::Desc; using stored::Stored;
// the engines that run on this system (schema/settings.json routes: pushcore's are all Windows, NVIDIA Video Effects' are Linux and Windows)
#if defined(_WIN32)
inline constexpr unsigned kEnginesHere = ~0u;
#elif defined(__APPLE__)
inline constexpr unsigned kEnginesHere = settings::kEngine_portable;
#else
inline constexpr unsigned kEnginesHere = settings::kEngine_portable | settings::kEngine_nvidia_vfx;
#endif
// the rows the app reads and writes (gen.js: a row the store only reads is not on the page): those an engine of this system takes; a row of
// no engine is the Windows hosts' own (HdrPin)
inline bool OnPage(const Desc& d, unsigned here = kEnginesHere) { return Stored(d) && d.page && (here == ~0u || (d.engines & here)); }
// ... and why a row the page draws does nothing ("": it works): not yet (shut), or not on this system, whose engines do not take it (elsewhere). Such a row without that sentence is not drawn
inline const char* Still(const Desc& d, unsigned here = kEnginesHere) { return OnPage(d, here) ? d.shut : d.elsewhere; }
inline bool Drawn(const Desc& d, unsigned here = kEnginesHere) { return OnPage(d, here) || (Stored(d) && d.page && *d.elsewhere); }

// the member as the table's word (a number in a range as a number; a text row holds its own text, empty = the default word)
template <class T> std::string WordOf(const Desc& d, const T& m)
{
    if constexpr (requires { m.empty(); }) { std::string t; for (auto c : m) t += char(c); return t.empty() ? d.def : t; }   // ASCII ids
    else {
        for (int i = 0; i < d.nWords; ++i) if (!d.words[i].means && d.words[i].v == double(m)) return d.words[i].word;
        if constexpr (std::is_floating_point_v<T>) return std::format("{}", m); else return std::to_string(int(m));
    }
}
// a word of the row, or a number its range allows; nothing = not a value of this row
inline std::optional<double> ValueOf(const Desc& d, const std::string& w)
{
    for (int i = 0; i < d.nWords; ++i) if (w == d.words[i].word) return d.words[i].v;
    const std::optional<double> v = stored::PlainNumber(w);
    const bool real = std::string_view(d.ctype) == "float" || std::string_view(d.ctype) == "double";
    if (!d.ranged || !v || !(d.lo <= *v && *v <= d.hi) || (!real && *v != double(int(*v)))) return {};
    return v;
}

// the words a text row takes beside the table's own, from the list its users read: the stored id and the text to show; *tip = the
// list's one sentence the row's tooltip adds ("" = none; S22: the preset list's is the menu's own, policy_set.h MenuTip)
struct Listed { std::string id, text; };
inline std::vector<Listed> ListOf(const Desc& d, std::string* tip = nullptr)
{
    const auto ascii = [](std::wstring_view w) { std::string s; for (wchar_t c : w) s += char(c); return s; };
    std::vector<Listed> l;
    switch (d.list) {
    case settings::List::AnimeModel: for (int i = 0; i < kAnimeSrModels; ++i) l.push_back({ ascii(AnimeSrModel(i).id), ascii(AnimeSrModel(i).label) }); break;
    case settings::List::Policy: {   // S12: the loaded Auto policy set's listed entries (policy_set.h); the app's own list and files are P6
        const std::vector<policy::MenuItem> menu = policy::Menu(); if (tip) *tip = policy::MenuTip(menu);
        for (const policy::MenuItem& m : menu) if (!wire::FindWord(d.words, d.nWords, std::string_view(m.id))) l.push_back({ m.id, m.label }); break; }
    case settings::List::HdrCurve: for (const std::string& id : Split<std::string>(InstalledHdrCurves(), ',')) l.push_back({ id, ascii(HdrCurveLabel(id)) }); break;   // the installed core's own
    case settings::List::Areas: for (int c = areas::TopLeft; c < areas::Mine; ++c) l.push_back({ std::string(areas::kCorners[c - 1]), areas::Text(areas::Corner(c)) }); break;   // a corner's word and its box
    case settings::List::None: break;
    }
    return l;
}

// a text the row takes: one of its list, or, where the list's words are parts of a text, what the text's own reader takes
inline bool Takes(const Desc& d, const std::string& text)
{
    if (d.list == settings::List::Areas) return areas::Read(text).has_value();
    for (const Listed& l : ListOf(d)) if (l.id == text) return true;
    return false;
}

// the GPU the page's words may depend on: measured = the player's answer (ruling D12-1 (b)), else the adapter read's seed;
// available = its capability bits (caps.h Gpu), known only when measured
struct AppGpu { std::wstring name; uint32_t family = 0; bool measured = false; uint32_t available = 0; };

template <class Store> Reply SettingsRead(const JValue&)
{
    typename Store::Settings s = Store::Load();
    std::string o = "{\"settings\":[";
    for (int i = 0; i < settings::kCount; ++i) {
        const Desc& d = settings::kTable[i];
        if (!Drawn(d)) continue;
        std::string words, texts, tip = d.tip, more;
        for (const settings::Word* w : ItemList(d)) words += (words.empty() ? "" : ",") + Text(w->word);   // the page's item order (B07-4)
        for (const Listed& l : ListOf(d, &more)) { words += "," + Text(l.id); texts += (texts.empty() ? "" : ",") + Text(l.id) + ":" + Text(l.text); }
        if (!more.empty()) tip += " " + more;
        settings::Visit(s, i, [&](auto& m) {
            o += std::string(o.back() == '[' ? "" : ",") + "{\"key\":" + Text(d.key) + ",\"label\":" + Text(d.label) + ",\"tip\":" + Text(tip)
               + ",\"value\":" + Text(WordOf(d, m)) + ",\"default\":" + Text(d.def) + ",\"words\":[" + words + "]" + (texts.empty() ? "" : ",\"texts\":{" + texts + "}")
               + (d.ranged ? std::format(",\"range\":[{},{}]", d.lo, d.hi) : "") + (*Still(d) ? ",\"shut\":" + Text(Still(d)) : "") + "}";
        });
    }
    const AppGpu g = Store::Gpu();
    return { o + "],\"gpu\":{\"name\":" + Text(stored::Bytes(g.name)) + std::format(",\"family\":{},\"measured\":{}}}}}", g.family, g.measured) };
}

// the one write of a row (the page's, the calibration mode's): value = a word or number, as text -> {"key","value" as stored now,"changed"}
template <class Store> Reply WriteRow(int row, const std::string& value)
{
    const Desc& d = settings::kTable[row];
    Store::Load();   // a preset saved a moment ago is listed
    const std::optional<double> v = ValueOf(d, value);
    if (!v && !Takes(d, value)) return { {}, kBadValue };
    std::string word;
    const StoreSave saved = Store::Update([&](typename Store::Settings& now) {
        const typename Store::Settings was = now;
        settings::Visit(now, row, [&](auto& m) {
            using M = std::remove_reference_t<decltype(m)>;
            if constexpr (requires { m.empty(); }) { m.clear(); stored::ReadValue(d, stored::Value{ stored::Wide(value) }, m, stored::kIni); }   // S12: the one text reader (a word = none or itself)
            else if constexpr (std::is_enum_v<M>) m = M(int(*v));
            else if constexpr (std::is_same_v<M, bool>) m = *v != 0;
            else m = M(*v);
            word = WordOf(d, m);
        });
        Store::Follow(now, was);
    });
    if (saved == StoreSave::Busy || saved == StoreSave::Failed) return { {}, saved == StoreSave::Busy ? kBusy : kNotSaved };
    return { "{\"key\":" + Text(d.key) + ",\"value\":" + Text(word) + ",\"changed\":" + (saved == StoreSave::Ok ? "true" : "false") + "}" };
}
struct NoActs { static std::string After(int, const Settings&) { return {}; } };   // no row acts outside the settings
// args {"key":"<registry name of a page row>","value":"<word or number, as text>"} -> WriteRow; Acts::After(row, stored now) = what a saved row
// switches outside the settings, as more members of the reply
template <class Store, class Acts = NoActs> Reply SettingsWrite(const JValue& args)
{
    const JValue *key = args.get("key"), *value = args.get("value");
    if (!key || key->type != JValue::String || !value || value->type != JValue::String) return { {}, kBadArgs };
    int row = 0;
    while (row < settings::kCount && !(OnPage(settings::kTable[row]) && key->s == settings::kTable[row].key)) ++row;
    if (row == settings::kCount) return { {}, kUnknownSetting };
    Reply r = WriteRow<Store>(row, value->s);
    if (!r.error) r.data.insert(r.data.size() - 1, Acts::After(row, Store::Load()));
    return r;
}

} }  // namespace pm::app
