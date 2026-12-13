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
#include "../../logic/settings/settings_abi.h"   // PM_SMOOTHER_AUTO
#include "../../logic/settings/unlocks.h"   // the unlocks' names and switch rules (every OS)
#include "../../platform/store/policy_files.h"
#include "../../pushmpc/include/pushmpc/pm_data_root.h"   // DataPath   // S12: Bind, the Auto policy set's loader
#ifdef _WIN32
#include <windows.h>
#include "../../pushmpc/include/pushmpc/pm_root.h"   // registry root and subkeys from the names table
#include "../../pushmpc/include/pushmpc/unlocks.h"   // ReadUnlockMode: the one reader of the Unlocks group
#include "../../platform/store/registry.h"         // RegRead: the one reader of a stored value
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
    HKEY k = nullptr;   // the one reader at the value's own size; the text as UTF-8 (stored.h Bytes, D17)
    if (RegOpenKeyExW(HKEY_CURRENT_USER, pm::Root().c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return {};
    const std::string v = pm::stored::Bytes(pm::RegReadStr(k, pm::stored::Wide(name).c_str()));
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

// one unlock's switch: on Windows the unlock module's (ReadUnlockMode: its environment off switch, then the Unlocks DWORD),
// elsewhere the same environment switch, then settings.ini (whose sections are not told apart: the same flat name)
inline pmu::UnlockMode ReadUnlockSetting(pmu::Unlock u)
{
#ifdef _WIN32
    return pmu::ReadUnlockMode(u);
#else
    return pmu::ModeOf(pmu::EnvOn(pm::stored::Wide(EnvA(pm::stored::Bytes(pmu::EnvName(u)).c_str()))), ReadSetting(pm::stored::Bytes(pmu::UnlockName(u)).c_str()));
#endif
}

// the portable backend's settings: the registry / ini values, then the plugin arguments
struct PortableSettings {
    bool enable = true;
    int smoother = PM_SMOOTHER_AUTO;   // Auto, Off or 2..8
    int quality = -1;     // -1 Auto (balanced on both engines), 0 fast, 1 balanced, 2 high (8 px vectors at full size)
    int threads = -1;     // -1 Auto (the row's Auto): all hardware threads (at most 16), n = n threads
    std::string device;   // PortableDevice: "" / auto (the best Vulkan GPU), cpu (the CPU engine), a number or a part of a name
    std::string upscaler = "auto";   // Upscaler: auto | nis | fsr | off (RTX means auto here)
    std::string target = "screen";   // UpscaleTarget: screen | 1440p | 4k | 5k
    int dedup = -1;       // Dedup: -1 Auto (on), 0 off, 1 on
    int subtitleHold = -1;   // SubtitleHold: -1 Auto (on in the portable engine), 0 off, 1 on
    int holdTransients = -1; // HoldTransients ("Flash protection"): -1 Auto (off, P51), 0 off, 1 on: flashes held instead of interpolated
    int hudLock = -1;        // HudLock (HUD Lock, "steady logos"): -1 Auto (composes only while a still overlay over a moving picture is found), 0 off, 1 on
    std::string fgMethod;    // FgMethod, as far as the pmml engines go: "" Auto (and the methods they do not have) | PushFlow | VFG-EMA (backend.h IsVfgEmaMethod)
    int transitions = -1;    // TransitionRules: -1 Auto (on), 0 off, 1 on
    std::string motion = "auto";     // PortableMotion: auto (hybrid where NVIDIA optical flow is there, else the block matcher) | blocks | nvof | hybrid
    bool noiseFilter = false; float noiseStrength = 0.5f;   // NoiseFilter, NoiseFilterStrength: the Mac's temporal noise filter and its strength 0..1
    int flowOnce = -1; bool lineArt = false, vfgOnly = false;   // the options ml_flow_once (-1 = the engine's choice), ml_line_art, ml_vfg_only
    std::string runtime, models;   // MlRuntime, MlModels: the stored pmml runtime and PushFlow models folders ("" = none)
};
// the stored settings by the one reader (logic/settings/stored.h); get(name) returns the stored text or ""
template <class Get> pm::Settings StoredSettings(Get&& get, pm::stored::Store store = pm::stored::kIni, pm::RouteId route = pm::kRouteCount)
{
    return pm::stored::Read([&](const char* name) { return pm::stored::Value{ pm::stored::Wide(get(name)) }; }, pm::settings::kTable, store, route);
}
// this system's own store: on Windows the registry by its one reader (typed values, D18), elsewhere settings.ini. route: the player
// route, for what it says of a row itself (settings.json routes[].defaults, routes[].byOption)
// S12: the one host loader also loads the Auto policy set (policy_files.h Bind: the user's policy files, once per process)
#ifdef _WIN32
inline pm::Settings StoredSettings(pm::RouteId route = pm::kRouteCount) { pm::policy_files::Bind(pm::DataPath(L"policy")); return pm::LoadSettings(pm::stored::kRegistryTyped, route); }
#else
inline pm::Settings StoredSettings(pm::RouteId route = pm::kRouteCount) { pm::policy_files::Bind(pm::DataPath(L"policy")); return StoredSettings(ReadSetting, pm::stored::kIni, route); }
#endif
// this store, then a player's options or a plugin's arguments over it (stored.h WithOptions): opt(name) = the text given or ""
template <class Opt> pm::Settings SettingsWith(Opt&& opt, pm::RouteId route = pm::kRouteCount, std::string* given = nullptr) { return pm::stored::WithOptions([](pm::RouteId r) { return StoredSettings(r); }, opt, route, given); }
// the portable engines' view of them: their own codes, in this one place
inline PortableSettings ToPortable(const pm::Settings& p)
{
    constexpr const char* kTarget[] = { "screen", "1440p", "4k", "5k" }, *kMotion[] = { "auto", "blocks", "nvof", "hybrid" };
    PortableSettings s;
    s.enable = p.enable;
    s.smoother = pm::wire::ToAbi(pm::settings::kAbi_smoother, p.smoother);
    s.quality = p.portableQuality;
    s.threads = p.portableThreads;
    s.device = pm::stored::Bytes(p.portableDevice);
    s.runtime = pm::stored::Bytes(p.mlRuntime); s.models = pm::stored::Bytes(p.mlModels);
    s.upscaler = p.upscaler == pm::Upscaler::Off ? "off" : p.upscaler == pm::Upscaler::Nis ? "nis" : p.upscaler == pm::Upscaler::Fsr ? "fsr" : "auto";   // the others are no engine of this route
    s.target = kTarget[int(p.target)];
    s.dedup = p.dedup;
    s.subtitleHold = p.subtitleHold;
    s.holdTransients = p.holdTransients;
    s.hudLock = p.hudLock;
    s.transitions = p.transitionRules;
    s.motion = kMotion[int(p.portableMotion)];
    s.noiseFilter = p.noiseFilter; s.noiseStrength = p.noiseStrength;
    s.flowOnce = p.mlFlowOnce; s.lineArt = p.mlLineArt; s.vfgOnly = p.mlVfgOnly;
    s.fgMethod = p.fgMethod == pm::FgMethod::VfgEma ? "VFG-EMA" : p.fgMethod == pm::FgMethod::PushFlow ? "PushFlow" : "";
    return s;
}
template <class Get> PortableSettings LoadPortableSettings(Get&& get) { return ToPortable(StoredSettings(get)); }
inline PortableSettings LoadPortableSettings() { return ToPortable(StoredSettings()); }
template <class Opt> PortableSettings PortableSettingsWith(Opt&& opt, pm::RouteId route = pm::kRouteCount, std::string* given = nullptr) { return ToPortable(SettingsWith(opt, route, given)); }

} // namespace pmvs
