// pushmpc.Enhance: settings and folders on every OS, for the portable backend (the nvidia backend keeps R1's own
// Windows code in pushmpc_vs.cpp / autopick.h).
//   Settings  Windows: HKCU\Software\PushMPC (the values MPC-HC's filter writes: Enable, Smoother, ...).
//             Linux, macOS: $XDG_CONFIG_HOME/pushmpc/settings.ini, else ~/.config/pushmpc/settings.ini; the same names
//             as keys ("Smoother=4"), any section, case-insensitive, # and ; comments
//             (a line of its own, or behind a value after a space; a value in quotes is taken as it stands).
//   Logs      Windows: %LOCALAPPDATA%\PushMPC\logs (vslog.h). Linux: $XDG_STATE_HOME/pushmpc/logs, else
//             ~/.local/state/pushmpc/logs. macOS: ~/Library/Logs/PushMPC. PUSHMPC_VS_LOG_DIR overrides it everywhere.
// The resolvers are pure functions (portable_test checks them on any OS); the readers touch the OS.
#pragma once
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include "../../logic/settings/stored.h"   // the one reader (path-independent: capture and Kodi include this file)
#ifdef _WIN32
#include <windows.h>
#include "../../pushmpc/include/pushmpc/pm_root.h"   // registry root and subkeys from the names table
#endif

namespace pmvs {

inline std::string LowerAscii(std::string s) { for (auto& c : s) c = char(std::tolower(static_cast<unsigned char>(c))); return s; }
inline std::string TrimAscii(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}
// what stands behind the "=": a value in quotes as it stands, else up to the first ; or # after white space (a comment)
inline std::string IniValue(const std::string& raw)
{
    const std::string v = TrimAscii(raw);
    if (const size_t q = v.empty() || v[0] != '"' ? std::string::npos : v.find('"', 1); q != std::string::npos) return v.substr(1, q - 1);
    for (size_t i = 1; i < raw.size(); ++i)
        if ((raw[i] == ';' || raw[i] == '#') && std::isspace(static_cast<unsigned char>(raw[i - 1]))) return TrimAscii(raw.substr(0, i));
    return v;
}
// key=value lines; keys lower-cased; sections, blank lines and comments skipped; the last value wins
inline std::map<std::string, std::string> ParseIni(const std::string& text)
{
    std::map<std::string, std::string> m;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        const std::string t = TrimAscii(line);
        if (t.empty() || t[0] == '#' || t[0] == ';' || t[0] == '[') continue;
        const size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        m[LowerAscii(TrimAscii(t.substr(0, eq)))] = IniValue(t.substr(eq + 1));
    }
    return m;
}
inline std::string ResolveSettingsIni(const std::string& xdgConfigHome, const std::string& home)
{
    if (!xdgConfigHome.empty() && xdgConfigHome[0] == '/') return xdgConfigHome + "/pushmpc/settings.ini";
    return home.empty() ? std::string() : home + "/.config/pushmpc/settings.ini";
}
inline std::string ResolvePosixLogDir(const std::string& overrideDir, const std::string& xdgStateHome, const std::string& home, bool mac)
{
    if (!overrideDir.empty()) return overrideDir;
    if (mac) return home.empty() ? std::string() : home + "/Library/Logs/PushMPC";
    if (!xdgStateHome.empty() && xdgStateHome[0] == '/') return xdgStateHome + "/pushmpc/logs";
    return home.empty() ? std::string() : home + "/.local/state/pushmpc/logs";
}
inline std::string EnvA(const char* name) { const char* v = std::getenv(name); return v ? std::string(v) : std::string(); }

// one setting by its registry / ini name ("" when absent)
inline std::string ReadSetting(const char* name)
{
#ifdef _WIN32
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, pm::Root().c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return {};
    char buf[512] = {}; DWORD type = 0, size = sizeof(buf) - 1;
    std::string v;
    if (RegQueryValueExA(k, name, nullptr, &type, reinterpret_cast<BYTE*>(buf), &size) == ERROR_SUCCESS) {
        if (type == REG_SZ) v.assign(buf);
        else if (type == REG_DWORD && size == 4) v = std::to_string(*reinterpret_cast<DWORD*>(buf));
    }
    RegCloseKey(k);
    return v;
#else
    static const std::map<std::string, std::string> ini = [] {
        const std::string path = ResolveSettingsIni(EnvA("XDG_CONFIG_HOME"), EnvA("HOME"));
        std::ifstream f(path, std::ios::binary);
        std::stringstream ss; ss << f.rdbuf();
        return ParseIni(ss.str());
    }();
    auto it = ini.find(LowerAscii(name));
    return it == ini.end() ? std::string() : it->second;
#endif
}

// one value of the Unlocks group ("" when absent): Windows HKCU\Software\PushMPC\Unlocks (DWORD or string), elsewhere
// settings.ini (whose sections are not told apart: the same flat name)
inline std::string ReadUnlockSetting(const char* name)
{
#ifdef _WIN32
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, pm::RegKey(pm::names::kRegSubUnlocks).c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return {};
    char buf[64] = {}; DWORD type = 0, size = sizeof(buf) - 1;
    std::string v;
    if (RegQueryValueExA(k, name, nullptr, &type, reinterpret_cast<BYTE*>(buf), &size) == ERROR_SUCCESS) {
        if (type == REG_SZ) v.assign(buf);
        else if (type == REG_DWORD && size == 4) v = std::to_string(*reinterpret_cast<DWORD*>(buf));
    }
    RegCloseKey(k);
    return v;
#else
    return ReadSetting(name);
#endif
}

// the portable backend's settings: the registry / ini values, then the plugin arguments
struct PortableSettings {
    bool enable = true;
    int smoother = 0;     // 0 Auto, 1 off, 2..8
    int quality = -1;     // -1 Auto (balanced on both engines), 0 fast, 1 balanced, 2 high (8 px vectors at full size)
    int threads = 0;      // 0 = all hardware threads (at most 16)
    std::string device;   // PortableDevice: "" / auto (the best Vulkan GPU), cpu (the CPU engine), a number or a part of a name
    std::string upscaler = "auto";   // Upscaler: auto | nis | fsr | off (RTX means auto here)
    std::string target = "screen";   // UpscaleTarget: screen | 1440p | 4k | 5k
    int dedup = -1;       // Dedup: -1 Auto (on), 0 off, 1 on
    int subtitleHold = -1;   // SubtitleHold: -1 Auto (on in the portable engine), 0 off, 1 on
    int holdTransients = -1; // HoldTransients ("Flash protection"): -1 Auto (off, P51), 0 off, 1 on: flashes held instead of interpolated
    int hudLock = -1;        // HudLock (HUD Lock, "steady logos"): -1 Auto (composes only while a still overlay over a moving picture is found), 0 off, 1 on
    std::string fgMethod;    // FgMethod, as far as the pmml engines go: "" Auto (and the methods they do not have) | PushFlow | VFG-EMA (backend.h IsVfgEmaMethod)
    std::string motion = "auto";     // PortableMotion: auto (hybrid where NVIDIA optical flow is there, else the block matcher) | blocks | nvof | hybrid
};
inline int ParseQuality(const std::string& v, int def)
{
    const std::string q = LowerAscii(TrimAscii(v));
    if (q == "fast" || q == "0") return 0;
    if (q == "balanced" || q == "1") return 1;
    if (q == "high" || q == "2") return 2;
    if (q == "auto") return -1;
    return def;
}
inline int ParseTri(const std::string& v, int def)
{
    const std::string s = LowerAscii(TrimAscii(v));
    if (s == "auto") return -1;
    if (s == "on" || s == "1" || s == "true" || s == "yes") return 1;
    if (s == "off" || s == "0" || s == "false" || s == "no") return 0;
    return def;
}
inline int ParseSmoother(const std::string& v, int def)
{
    const std::string s = LowerAscii(TrimAscii(v));
    if (s.empty()) return def;
    if (s == "auto") return 0;
    if (s == "off" || s == "0" || s == "1" || s == "false") return 1;
    const std::string n = s[0] == 'x' ? s.substr(1) : s;
    const int k = std::atoi(n.c_str());
    return k >= 2 && k <= 16 ? k : def;   // 16: kPortableMaxK (backend.h) = PUSHCORE_MAX_MULTIPLIER
}
inline bool ParseBool(const std::string& v, bool def)
{
    const std::string s = LowerAscii(TrimAscii(v));
    if (s == "0" || s == "off" || s == "false" || s == "no") return false;
    if (s == "1" || s == "on" || s == "true" || s == "yes") return true;
    return def;
}
// the stored settings by the one reader (logic/settings/stored.h); get(name) returns the stored text or ""
template <class Get> pm::Settings StoredSettings(Get&& get, pm::stored::Store store = pm::stored::kIni)
{
    return pm::stored::Read([&](const char* name) {
        const std::string v = get(name);
        pm::stored::Value w;
        for (const char c : v) w.text += wchar_t(static_cast<unsigned char>(c));   // byte by byte, and back the same way (Bytes)
        return w;
    }, pm::settings::kTable, store);
}
// this system's own store, as ReadSetting reads it: settings.ini, on Windows the registry
#ifdef _WIN32
inline constexpr pm::stored::Store kHostStore = pm::stored::kRegistryTyped;
#else
inline constexpr pm::stored::Store kHostStore = pm::stored::kIni;
#endif
inline pm::Settings StoredSettings() { return StoredSettings(ReadSetting, kHostStore); }
inline std::string Bytes(const std::wstring& w) { std::string s; for (const wchar_t c : w) s += char(c); return s; }
// the portable engines' view of them: their own codes, in this one place
inline PortableSettings FromStored(const pm::Settings& p)
{
    constexpr const char* kTarget[] = { "screen", "1440p", "4k", "5k" }, *kMotion[] = { "auto", "blocks", "nvof", "hybrid" };
    PortableSettings s;
    s.enable = p.enable;
    s.smoother = p.smoother == pm::kAuto ? 0 : p.smoother == pm::kOff ? 1 : p.smoother;
    s.quality = p.portableQuality;
    s.threads = p.portableThreads;
    s.device = Bytes(p.portableDevice);
    s.upscaler = p.upscaler == pm::Upscaler::Off ? "off" : p.upscaler == pm::Upscaler::Nis ? "nis" : p.upscaler == pm::Upscaler::Fsr ? "fsr" : "auto";   // the others are no engine of this route
    s.target = kTarget[int(p.target)];
    s.dedup = p.dedup;
    s.subtitleHold = p.subtitleHold;
    s.holdTransients = p.holdTransients;
    s.hudLock = p.hudLock;
    s.motion = kMotion[int(p.portableMotion)];
    s.fgMethod = p.fgMethod == pm::FgMethod::VfgEma ? "VFG-EMA" : p.fgMethod == pm::FgMethod::PushFlow ? "PushFlow" : "";
    return s;
}
template <class Get> PortableSettings LoadPortableSettings(Get&& get) { return FromStored(StoredSettings(get)); }
inline PortableSettings LoadPortableSettings() { return FromStored(StoredSettings()); }

} // namespace pmvs
