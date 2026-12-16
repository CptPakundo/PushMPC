// The ONE reader and writer of stored settings, over the generated rows (schema/settings.json -> settings_table.h): what a
// stored value means, what a value is stored as. Pure: a store hands in get / put / del by value name and says what it is like
// (Store). Every other rule is a column of the row (words, reads, range, pin, maxLen, before, mirror); a row is never named here.
#pragma once
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include "../../base/utf8.h"   // the stored text's one conversion (Wide, Bytes) and the path it names
#include "settings.h"   // its neighbour: engines without the root on their include path read through this file too

namespace pm { namespace stored {

using settings::Desc;
// What a store is like. versioned: it keeps SettingsVersion, so none means an older build wrote it. typed: a person types it:
// spaces around a value, "x4" for 4, the spellings of kTyped, the rows' own `reads` words, and the rows only such a store has
struct Store { bool versioned, typed; };
// (kRegistryTyped: the registry as the engines of the other systems read it, which also ask it for the rows only a typed store has)
inline constexpr Store kRegistry{ true, false }, kIni{ false, true }, kRegistryTyped{ true, true };

struct Value { std::wstring text; bool number = false; };   // as text, "" = absent or of no readable type; number: stored as a number

inline bool Typed(const Desc& d) { return std::string_view(d.store) == "ini"; }
inline bool Stored(const Desc& d) { return std::string_view(d.store) != "none" && !Typed(d); }
inline bool Writable(const Desc& d) { return Stored(d) && std::string_view(d.store) != "read"; }
inline bool AsNumber(const Desc& d) { return std::string_view(d.store) == "dword"; }
template <class T> inline constexpr bool kText = requires(T& t) { t.empty(); };
template <class T> T Of(double word) { if constexpr (std::is_floating_point_v<T>) return T(word); else return T(int(word)); }   // a word's value in the member's kind

// a text that is one number, written plainly: no blank, plus sign or hexadecimal (strtod: Apple's library has no std::from_chars for a point)
inline std::optional<double> PlainNumber(const std::string& s)
{
    char* end = nullptr; const double v = std::strtod(s.c_str(), &end);
    return !s.empty() && s.find_first_not_of("0123456789.-eE") == s.npos && end == s.c_str() + s.size() ? std::optional(v) : std::nullopt;
}
// the stored value into its member; one the row does not take leaves the member as it is
template <class T> void ReadValue(const Desc& d, const Value& v, T& out, Store store = kRegistry)
{
    const std::wstring& s = v.text;
    const std::wstring_view w = s;
    if constexpr (kText<T>) {   // a narrow member takes a printable ASCII id; a row's word stands for "none" (v 0) or for itself (v 1)
        constexpr bool kNarrow = sizeof(typename T::value_type) == 1;
        if (s.empty()) return;   // absent: the member keeps its value (its default word), as every other kind of row
        T t;
        for (const wchar_t c : s)
            if ((!kNarrow || (c > L' ' && c <= L'~')) && (!d.maxLen || t.size() < size_t(d.maxLen))) t += typename T::value_type(c);
        if (const settings::Word* k = wire::FindWord(d.words, d.nWords, std::basic_string_view<typename T::value_type>(t))) {
            const char* w = k->means ? k->means : k->word;   // an alias by the word it stands for, in the row's own spelling
            t = k->v ? T(w, w + std::strlen(w)) : T();
        }
        out = t;
    } else if (v.number && AsNumber(d)) out = T(s != L"0");
    else if (const settings::Word* k = wire::FindWord(d.words, d.nWords, w)) out = Of<T>(k->v);
    else if (const settings::Word* t = wire::FindWord(d.typed, store.typed ? d.nTyped : 0, w)) out = Of<T>(t->v);
    else if (int n = 0; d.pin) { if (wire::Parse(d, w, n)) out = T(n); }
    else if (d.ranged) {   // the number the text starts with
        wchar_t* end = nullptr;
        const auto n = [&] { if constexpr (std::is_floating_point_v<T>) return T(std::wcstod(s.c_str(), &end)); else return std::wcstol(s.c_str(), &end, 10); }();
        if (end != s.c_str() && d.lo <= n && n <= d.hi) out = T(n);
    }
}
// a typed text as the row knows it: without the spaces around it, another spelling by the word it stands for, "x4" as 4
inline std::wstring Plain(const Desc& d, std::wstring s)
{
    constexpr const wchar_t* kSpace = L" \t\r\n\v\f";
    s.erase(0, std::min(s.find_first_not_of(kSpace), s.size()));
    s.erase(s.find_last_not_of(kSpace) + 1);
    const auto knows = [&](auto w) { return wire::FindWord(d.words, d.nWords, w) || wire::FindWord(d.typed, d.nTyped, w); };
    if (knows(std::wstring_view(s))) return s;
    for (const settings::Spelling& t : settings::kTyped)
        if (const settings::Word one{ t.word, 0, nullptr }; wire::FindWord(&one, 1, std::wstring_view(s)) && knows(std::string_view(t.means))) return Wide(t.means);
    return d.ranged && !d.pin && s.size() > 1 && (s[0] == L'x' || s[0] == L'X') ? s.substr(1) : s;
}
// what a member is stored as; a value the row does not know is stored as the default
template <class T> std::wstring TextOf(const Desc& d, const T& m)
{
    if constexpr (kText<T>) return m.empty() ? Wide(d.def) : std::wstring(m.begin(), m.end());
    else {
        for (int i = 0; i < d.nWords; ++i) if (!d.words[i].means && d.words[i].v == double(m)) return Wide(d.words[i].word);
        if (!d.ranged || !(d.lo <= double(m) && double(m) <= d.hi)) return Wide(d.def);
        if constexpr (std::is_floating_point_v<T>) return DecimalStr(m); else return std::to_wstring(int(m));
    }
}
// the value an older build would have stored for v (Mirror, settings_table.h)
inline const char* MirrorWord(const settings::Mirror& m, double v)
{
    for (int i = 0; i < m.nWrites; ++i) if (m.writes[i].v == v) return m.writes[i].word;
    return "";
}

// get(value name) -> Value; every row starts at its own default word, on a route that has one for it (kRouteRows) at that; a row the
// route takes from its option alone (byOption) is not read from the store at all, so only Over gives it a value
template <class Get> Settings Read(Get&& get, const Desc* table = settings::kTable, Store store = kRegistry, RouteId route = kRouteCount)
{
    Settings s;
    const long version = std::wcstol(get(settings::kVersionKey).text.c_str(), nullptr, 10);
    for (int i = 0; i < settings::kCount; ++i) {
        const Desc& d = table[i];
        if (Stored(d) || (store.typed && Typed(d))) settings::Visit(s, i, [&](auto& m) {
            using T = std::remove_reference_t<decltype(m)>;
            ReadValue(d, Value{ Wide(d.def) }, m);
            bool own = true;
            for (const RouteRow& r : kRouteRows) if (r.route == route && r.row == i) { if (r.word) ReadValue(d, Value{ Wide(r.word) }, m, kIni); own = !r.byOption; }
            if (!own) return;
            Value v = get(d.key);
            if (store.typed) v.text = Plain(d, v.text);
            ReadValue(d, v, m, store);
            if constexpr (!kText<T>) {
                if (d.before && store.versioned && version < d.before->version && double(m) == d.before->v) m = T(int(d.before->means));
                if (d.mirror) {   // an old word that is not what this value would have left there was written later, by an older build: it wins
                    const std::wstring old = get(d.mirror->key).text;
                    const settings::Word* o = wire::FindWord(d.mirror->reads, v.text.empty() ? d.mirror->nAll : d.mirror->nReads, std::wstring_view(old));
                    if (o && (v.text.empty() || o != wire::FindWord(d.mirror->reads, d.mirror->nReads, std::string_view(MirrorWord(*d.mirror, double(m)))))) m = T(int(o->v));
                }
            }
        });
    }
    return s;
}
// a player's options or a plugin's arguments over the settings: get(the row's option name) -> the text given ("" = not given), read
// as a store typed by hand; a word the row does not take leaves the value below it, and so does the word the route keeps for the row
// (keeps). given: " name=text" per option that was given, a pin row's marked, as no engine of the hosts reads one yet
template <class Get> void Over(Settings& s, Get&& get, RouteId route = kRouteCount, std::string* given = nullptr)
{
    for (int i = 0; i < settings::kCount; ++i) {
        const Desc& d = settings::kTable[i];
        if (!*d.option) continue;
        const std::string v = get(d.option);
        bool given_ = !v.empty();
        for (const RouteRow& r : kRouteRows) if (const settings::Word k{ r.keeps, 0, nullptr }; r.route == route && r.row == i && r.keeps && wire::FindWord(&k, 1, std::string_view(v))) given_ = false;
        if (!given_) continue;
        settings::Visit(s, i, [&](auto& m) { ReadValue(d, Value{ Plain(d, Wide(v)) }, m, kIni); });
        if (given) *given += std::string(" ") + d.option + "=" + v + (d.pin ? " (not used by this engine)" : "");
    }
}
// a host's settings for its player route: the stored ones by this system's reader (load(route) -> Settings, passed in by the
// platform layer: the registry on Windows, settings.ini elsewhere), then its options over them by the same route (Over)
template <class Load, class Get> Settings WithOptions(Load&& load, Get&& get, RouteId route = kRouteCount, std::string* given = nullptr)
{
    Settings s = load(route);
    Over(s, get, route, given);
    return s;
}
// the one Enable gate (ruling K8-1): the stored row, then the host's own word over it (a script's enable argument, a player option).
// Every host asks it first at create / open: off, it opens nothing of ours (no probe, measurement or seed) and passes the video through
template <class Load, class Get> bool Enabled(Load&& load, Get&& get, RouteId route = kRouteCount) { return WithOptions(load, get, route).enable; }
// a route's rows from its player's own options alone, no store (Kodi's and VLC's byOption rows; the rows they list come from the
// system store, platform/store/system_store.h): each row at the route's own word (settings.json routes[].defaults, else the
// row's), opt(name) over it ("" = not given)
template <class Get> Settings OfRoute(RouteId route, Get&& opt) { return WithOptions([](RouteId r) { return Read([](const char*) { return Value{}; }, settings::kTable, kIni, r); }, opt, route); }
inline Settings OfRoute(RouteId route) { return OfRoute(route, [](const char*) { return std::string(); }); }
// put(value name, Value), del(value name); a row whose default is no value (an empty word, a pin) is deleted at its default
template <class Put, class Del> void Write(const Settings& s, Put&& put, Del&& del, const Desc* table = settings::kTable)
{
    put(settings::kVersionKey, Value{ Wide(settings::kVersion) });
    for (int i = 0; i < settings::kCount; ++i) {
        const Desc& d = table[i];
        if (Writable(d)) settings::Visit(s, i, [&](const auto& m) {
            const std::wstring w = TextOf(d, m);
            if constexpr (!kText<std::remove_cvref_t<decltype(m)>>) {
                if (AsNumber(d)) { put(d.key, Value{ double(m) != 0 ? L"1" : L"0", true }); return; }
                if (d.mirror) put(d.mirror->key, Value{ Wide(MirrorWord(*d.mirror, double(m))) });
            }
            if (w.empty() || (d.pin && w == Wide(d.def))) del(d.key); else put(d.key, Value{ w });
        });
    }
}

} }  // namespace pm::stored
