// PushMPC's settings as Linux and macOS keep them: $XDG_CONFIG_HOME/pushmpc/settings.ini, else ~/.config/pushmpc/settings.ini.
// The same value names as the registry, as keys ("Smoother=4"), any section, case-insensitive, # and ; comments (a line of its
// own, or behind a value after a space; a value in quotes is taken as it stands). What a value means is the table's
// (logic/settings/stored.h); this file finds, reads and patches the file. A save writes only the keys whose text changes and keeps
// every other line (comments, sections, keys it does not know) as it was; it replaces the file at once (temp file + rename).
// Pure parts compile on every OS (routes/vapoursynth/tests/portable_test checks them on Windows too).
#pragma once
#include <cctype>
#include <fstream>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <filesystem>
#include <system_error>
#include "../../logic/settings/stored.h"   // path-independent: the hosts without the root on their include path read here too

namespace pm { namespace ini {

inline std::string LowerAscii(std::string s) { for (auto& c : s) c = char(std::tolower(static_cast<unsigned char>(c))); return s; }
inline std::string TrimAscii(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}
inline size_t Lead(const std::string& s) { size_t a = 0; while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a; return a; }
// where the comment behind a value starts: the first ; or # after white space, unless the value is in quotes (then after them)
inline size_t CommentAt(const std::string& raw)
{
    if (const size_t a = Lead(raw); a < raw.size() && raw[a] == '"')
        if (const size_t q = raw.find('"', a + 1); q != std::string::npos) return q + 1;
    for (size_t i = 1; i < raw.size(); ++i)
        if ((raw[i] == ';' || raw[i] == '#') && std::isspace(static_cast<unsigned char>(raw[i - 1]))) return i;
    return raw.size();
}
// what stands behind the "=": a value in quotes as it stands, else up to the comment
inline std::string IniValue(const std::string& raw)
{
    const std::string v = TrimAscii(raw.substr(0, CommentAt(raw)));
    return v.size() >= 2 && v[0] == '"' && v.back() == '"' ? v.substr(1, v.size() - 2) : v;
}
// the key of a key=value line, lower-cased ("" for a section, a comment, a blank line or a line without "=")
inline std::string KeyOf(const std::string& line)
{
    const std::string t = TrimAscii(line);
    const size_t eq = line.find('=');
    return t.empty() || t[0] == '#' || t[0] == ';' || t[0] == '[' || eq == std::string::npos ? std::string() : LowerAscii(TrimAscii(line.substr(0, eq)));
}
// key=value lines; keys lower-cased; the last value wins
inline std::map<std::string, std::string> ParseIni(const std::string& text)
{
    std::map<std::string, std::string> m;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line))
        if (const std::string k = KeyOf(line); !k.empty()) m[k] = IniValue(line.substr(line.find('=') + 1));
    return m;
}
inline std::string ResolveSettingsIni(const std::string& xdgConfigHome, const std::string& home)
{
    if (!xdgConfigHome.empty() && xdgConfigHome[0] == '/') return xdgConfigHome + "/pushmpc/settings.ini";
    return home.empty() ? std::string() : home + "/.config/pushmpc/settings.ini";
}

// a save's changes: key (as it is spelled when appended) -> its new text, none = the key goes
using Changes = std::map<std::string, std::optional<std::string>>;
// a value as the reader takes it back: in quotes when it would not read back as it stands
inline std::string Quoted(const std::string& v) { return IniValue(v) == v ? v : "\"" + v + "\""; }
// the text with the changes: a line of a changed key gets the new value (its key, spacing and comment kept), a removed key's lines
// go, a key the text does not have is appended; every other line stays byte-equal (line ends included)
inline std::string Patch(const std::string& text, const Changes& changes)
{
    std::map<std::string, std::pair<std::string, const std::optional<std::string>*>> want;   // lower key -> (spelling to append, value)
    for (const auto& [k, v] : changes) want[LowerAscii(k)] = { k, &v };
    std::string out;
    for (size_t pos = 0; pos < text.size();) {
        size_t end = text.find('\n', pos);
        const bool nl = end != std::string::npos;
        if (!nl) end = text.size();
        std::string line = text.substr(pos, end - pos);
        pos = nl ? end + 1 : end;
        const bool cr = !line.empty() && line.back() == '\r';
        if (cr) line.pop_back();
        if (const auto w = want.find(KeyOf(line)); w != want.end()) {
            w->second.first.clear();   // the text has it: nothing to append
            if (!*w->second.second) continue;   // removed, with its line end
            const size_t eq = line.find('=');
            const std::string raw = line.substr(eq + 1);
            if (IniValue(raw) != **w->second.second) {
                size_t c = CommentAt(raw);
                if (c < raw.size() && raw[c] != ' ' && raw[c] != '\t') while (c > 0 && std::isspace(static_cast<unsigned char>(raw[c - 1]))) --c;   // the comment keeps its spacing
                line = line.substr(0, eq + 1) + raw.substr(0, std::min(Lead(raw), c)) + Quoted(**w->second.second) + raw.substr(c);
            }
        }
        out += line + (cr ? "\r" : "") + (nl ? "\n" : "");
    }
    for (const auto& [k, w] : want)
        if (!w.first.empty() && *w.second) { if (!out.empty() && out.back() != '\n') out += '\n'; out += w.first + "=" + Quoted(**w.second) + "\n"; }
    return out;
}

// one load of the settings (settings.ini is typed by hand: a typed store): source() gives the keys once and every row is looked up
// in them, so one load is one version of the file even while the app saves; route: as stored::Read
template <class Source> Settings Load(Source&& source, RouteId route = kRouteCount)
{
    const auto keys = source();   // once: every row below from this one version
    return stored::Read([&](const char* n) { const auto it = keys.find(LowerAscii(n)); return stored::Value{ stored::Wide(it == keys.end() ? std::string() : it->second) }; }, settings::kTable, stored::kIni, route);
}
// the settings a text says
inline Settings Read(const std::string& text) { return Load([&] { return ParseIni(text); }); }
// the keys whose stored text differs between two settings (stored::Write of each)
inline Changes Diff(const Settings& was, const Settings& now)
{
    const auto texts = [](const Settings& s) {
        Changes c;
        stored::Write(s, [&](const char* k, const stored::Value& v) { c[k] = stored::Bytes(v.text); }, [&](const char* k) { c[k] = std::nullopt; });
        return c;
    };
    const Changes a = texts(was);
    Changes d;
    for (const auto& [k, v] : texts(now)) if (const auto it = a.find(k); it == a.end() || it->second != v) d[k] = v;
    return d;
}
// the text with now written over what it says: only the keys whose text changes
inline std::string Patched(const std::string& text, const Settings& now) { return Patch(text, Diff(Read(text), now)); }

inline std::string Text(const std::string& path) { std::ifstream f(path, std::ios::binary); std::stringstream ss; ss << f.rdbuf(); return ss.str(); }
// the file replaced at once: a reader sees the old text or the new one, never half of it. A link stays one (its file is replaced), and who may read it stays as it was
inline bool Replace(const std::string& path, const std::string& text)
{
    std::error_code e;
    std::filesystem::path p(path);
    if (std::filesystem::is_symlink(p, e)) if (auto to = std::filesystem::canonical(p, e); !e) p = std::move(to);
    std::filesystem::path tmp = p; tmp += ".tmp";
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), e);
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!(f << text) || !f.flush()) return false;
    }
    if (const auto was = std::filesystem::status(p, e); std::filesystem::exists(was)) std::filesystem::permissions(tmp, was.permissions(), e);
    std::filesystem::rename(tmp, p, e);
    if (std::error_code left; e) std::filesystem::remove(tmp, left);
    return !e;
}

// the file's keys as it is now, read on every call (a load reads once: Load): the content is the change key, so a player sees every
// change of the app on its next read (settings mirror live 1:1), a same-size save within one clock tick too; no file = no keys
inline std::map<std::string, std::string> Current(const std::string& path) { return ParseIni(Text(path)); }
inline std::string Get(const std::string& path, const char* name)
{
    const auto m = Current(path);
    const auto it = m.find(LowerAscii(name));
    return it == m.end() ? std::string() : it->second;
}

} }  // namespace pm::ini

#ifndef _WIN32
#include "../os/writer_lock.h"
namespace pm { namespace ini {
// The one writer of settings.ini (as registry.h UpdateSettings on Windows): fn(Settings&) gets them as stored now, under the lock
// beside the file (settings.ini.lock: the file itself is replaced by each save), saved as a patch and read back
template <class F> StoreSave Update(const std::string& path, F&& fn)
{
    std::error_code e; std::filesystem::create_directories(std::filesystem::path(path).parent_path(), e);   // the lock's folder: a new home has none
    return UpdateStored((path + ".lock").c_str(), [&] { return Read(Text(path)); }, [&](const Settings& s) { return Replace(path, Patched(Text(path), s)); }, fn);
}
} }  // namespace pm::ini
#endif
