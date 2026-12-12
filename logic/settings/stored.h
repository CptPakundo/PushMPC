// The ONE reader and writer of stored settings, over the generated rows (schema/settings.json -> settings_table.h): what a
// stored value means, what a value is stored as. Pure: a store hands in get / put / del by value name and says what it is like
// (Store). Every other rule is a column of the row (words, reads, range, pin, maxLen, before, mirror); a row is never named here.
#pragma once
#include <cstring>
#include <cwchar>
#include <string>
#include <string_view>
#include <type_traits>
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
// a stored text (UTF-8, D17) and its wide form (UTF-16 on Windows, UTF-32 elsewhere), both ways: the one conversion. A byte that
// starts no UTF-8 character is held as U+DC00 + byte and given back as that byte, so a path row comes back as it went in (D5)
inline std::wstring Wide(std::string_view s)
{
    std::wstring w;
    for (size_t i = 0, n; i < s.size(); i += n) {
        const auto at = [&](size_t k) { return k < s.size() ? unsigned(static_cast<unsigned char>(s[k])) : 0u; };
        const unsigned c = at(i), len = c < 0x80 ? 1 : c < 0xC0 ? 0 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : c < 0xF8 ? 4 : 0;
        unsigned u = len > 1 ? c & (0x7F >> len) : c;
        for (n = 1; n < len && (at(i + n) & 0xC0) == 0x80; ++n) u = (u << 6) | (at(i + n) & 0x3F);
        if (len == 0 || n < len || u < (len == 2 ? 0x80u : len == 3 ? 0x800u : len == 4 ? 0x10000u : 0u) || u > 0x10FFFF || (u >> 11) == 0x1B) { w += wchar_t(0xDC00 + c); n = 1; }
        else if (u > 0xFFFF && sizeof(wchar_t) == 2) w += { wchar_t(0xD7C0 + (u >> 10)), wchar_t(0xDC00 | (u & 0x3FF)) };
        else w += wchar_t(u);
    }
    return w;
}
inline std::string Bytes(std::wstring_view w)
{
    std::string s;
    for (size_t i = 0; i < w.size(); ++i) {
        unsigned u = unsigned(w[i]);
        if (u - 0xD800 < 0x400 && i + 1 < w.size() && unsigned(w[i + 1]) - 0xDC00 < 0x400) u = 0x10000 + ((u - 0xD800) << 10) + (unsigned(w[++i]) - 0xDC00);
        else if (u - 0xDC80 < 0x80) { s += char(u - 0xDC00); continue; }   // a byte Wide held
        const int n = u < 0x80 ? 1 : u < 0x800 ? 2 : u < 0x10000 ? 3 : 4;
        s += char(n == 1 ? u : (0xF00 >> n) | (u >> (6 * (n - 1))));
        for (int k = n - 2; k >= 0; --k) s += char(0x80 | ((u >> (6 * k)) & 0x3F));
    }
    return s;
}
template <class T> inline constexpr bool kText = requires(T& t) { t.empty(); };
template <class T> T Of(double word) { if constexpr (std::is_floating_point_v<T>) return T(word); else return T(int(word)); }   // a word's value in the member's kind

// the stored value into its member; one the row does not take leaves the member as it is
template <class T> void ReadValue(const Desc& d, const Value& v, T& out, Store store = kRegistry)
{
    const std::wstring& s = v.text;
    const std::wstring_view w = s;
    if constexpr (kText<T>) {   // a narrow member takes a printable ASCII id; the row's words all stand for "none"
        constexpr bool kNarrow = sizeof(typename T::value_type) == 1;
        T t;
        for (const wchar_t c : s)
            if ((!kNarrow || (c > L' ' && c <= L'~')) && (!d.maxLen || t.size() < size_t(d.maxLen))) t += typename T::value_type(c);
        if (wire::FindWord(d.words, d.nWords, std::basic_string_view<typename T::value_type>(t))) t.clear();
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
// (keeps). given(row, text) per option that was given
template <class Get, class Given> void Over(Settings& s, Get&& get, Given&& given, const Desc* table = settings::kTable, RouteId route = kRouteCount)
{
    for (int i = 0; i < settings::kCount; ++i) {
        const Desc& d = table[i];
        if (!*d.option) continue;
        const std::string v = get(d.option);
        bool given_ = !v.empty();
        for (const RouteRow& r : kRouteRows) if (const settings::Word k{ r.keeps, 0, nullptr }; r.route == route && r.row == i && r.keeps && wire::FindWord(&k, 1, std::string_view(v))) given_ = false;
        if (!given_) continue;
        settings::Visit(s, i, [&](auto& m) { ReadValue(d, Value{ Plain(d, Wide(v)) }, m, kIni); });
        given(d, v);
    }
}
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
