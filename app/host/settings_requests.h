// The settings requests of the bridge (bridge.h): read all, write one. Names, words, ranges and labels come from the
// generated settings table (logic/settings/settings_table.h); the values go through the platform's existing store only:
// Store = { Settings type; Load(); Save(s); Follow(now, was); Lock } (store_win.h). A write is load, change one member, save
// the whole set (the store's own form), read back; a value the store does not give back as asked is undone and refused.
#pragma once
#include <charconv>
#include <format>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>
#include "../../filter/src/PushMpcAnimeSr.h"   // the anime models: the one list, plain data
#include "../../logic/settings/settings_table.h"
#include "bridge.h"

namespace pm { namespace app {

inline constexpr const char* kUnknownSetting = "unknownSetting";
inline constexpr const char* kReadOnly = "readOnly";       // the store reads it and never writes it
inline constexpr const char* kBadValue = "badValue";       // no word of the row and no number in its range
inline constexpr const char* kBusy = "busy";               // another writer holds the store
inline constexpr const char* kNotSaved = "notSaved";       // the store refused the write, or did not keep the value

using settings::Desc;
inline bool Stored(const Desc& d) { return std::string_view(d.store) != "none"; }
inline bool Writable(const Desc& d) { return Stored(d) && std::string_view(d.store) != "read"; }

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
    double v = 0; const char* end = w.data() + w.size();
    const auto r = std::from_chars(w.data(), end, v);
    const bool real = std::string_view(d.ctype) == "float" || std::string_view(d.ctype) == "double";
    if (!d.ranged || w.empty() || r.ec != std::errc{} || r.ptr != end || !(d.lo <= v && v <= d.hi) || (!real && v != double(int(v)))) return {};
    return v;
}

// the words a text row takes beside the table's own, from the list its users read: the stored id and the text to show
struct Listed { std::string id, text; };
struct TextRow { const char* key; int n; Listed (*at)(int); };
inline constexpr TextRow kTextRows[] = {
    { "AnimeModel", kAnimeSrModels, [](int i) { const auto ascii = [](std::wstring_view w) { std::string s; for (wchar_t c : w) s += char(c); return s; };
        const AnimeSrModelInfo& m = AnimeSrModel(i); return Listed{ ascii(m.id), ascii(m.label) }; } },
};
inline std::vector<Listed> ListOf(const Desc& d)
{
    std::vector<Listed> l;
    for (const TextRow& t : kTextRows) if (std::string_view(t.key) == d.key) for (int i = 0; i < t.n; ++i) l.push_back(t.at(i));
    return l;
}

template <class Store> Reply SettingsRead(const JValue&)
{
    typename Store::Settings s = Store::Load();
    std::string o = "{\"settings\":[";
    for (int i = 0; i < settings::kCount; ++i) {
        const Desc& d = settings::kTable[i];
        if (!Stored(d)) continue;
        std::string words, texts;
        for (int w = 0; w < d.nWords; ++w) if (!d.words[w].means) words += (words.empty() ? "" : ",") + Text(d.words[w].word);
        for (const Listed& l : ListOf(d)) { words += "," + Text(l.id); texts += (texts.empty() ? "" : ",") + Text(l.id) + ":" + Text(l.text); }
        settings::Visit(s, i, [&](auto& m) {
            o += std::string(o.back() == '[' ? "" : ",") + "{\"key\":" + Text(d.key) + ",\"label\":" + Text(d.label) + ",\"tip\":" + Text(d.tip)
               + ",\"value\":" + Text(WordOf(d, m)) + ",\"default\":" + Text(d.def) + ",\"words\":[" + words + "]" + (texts.empty() ? "" : ",\"texts\":{" + texts + "}")
               + (d.ranged ? std::format(",\"range\":[{},{}]", d.lo, d.hi) : "") + ",\"writable\":" + (Writable(d) ? "true" : "false") + "}";
        });
    }
    return { o + "]}" };
}

// args {"key":"<registry name>","value":"<word or number, as text>"} -> {"key","value" as stored now,"changed"}
template <class Store> Reply SettingsWrite(const JValue& args)
{
    const JValue *key = args.get("key"), *value = args.get("value");
    if (!key || key->type != JValue::String || !value || value->type != JValue::String) return { {}, kBadArgs };
    int row = 0;
    while (row < settings::kCount && !(Stored(settings::kTable[row]) && key->s == settings::kTable[row].key)) ++row;
    if (row == settings::kCount) return { {}, kUnknownSetting };
    const Desc& d = settings::kTable[row];
    if (!Writable(d)) return { {}, kReadOnly };
    const std::optional<double> v = ValueOf(d, value->s);
    bool listed = false;
    for (const Listed& l : ListOf(d)) listed |= l.id == value->s;
    if (!v && !listed) return { {}, kBadValue };
    const typename Store::Lock lock;
    if (!lock.held()) return { {}, kBusy };
    const typename Store::Settings was = Store::Load();
    typename Store::Settings now = was;
    settings::Visit(now, row, [&](auto& m) {
        using M = std::remove_reference_t<decltype(m)>;
        if constexpr (requires { m.empty(); }) { m.clear(); if (listed) m.assign(value->s.begin(), value->s.end()); }   // the table's words all mean "none"
        else if constexpr (std::is_enum_v<M>) m = M(int(*v));
        else if constexpr (std::is_same_v<M, bool>) m = *v != 0;
        else m = M(*v);
    });
    Store::Follow(now, was);
    if (!(now == was)) {
        const bool saved = Store::Save(now);
        if (!saved || !(Store::Load() == now)) { if (saved) Store::Save(was); return { {}, kNotSaved }; }
    }
    std::string word;
    settings::Visit(now, row, [&](auto& m) { word = WordOf(d, m); });
    return { "{\"key\":" + Text(d.key) + ",\"value\":" + Text(word) + ",\"changed\":" + (now == was ? "false" : "true") + "}" };
}

} }  // namespace pm::app
