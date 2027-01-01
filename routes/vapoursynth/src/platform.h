// pushmpc.Enhance: settings and folders on every OS, for the portable backend (the nvidia backend keeps R1's own
// Windows code in pushmpc_vs.cpp / autopick.h).
//   Settings  Windows: HKCU\Software\PushMPC (the values MPC-HC's filter writes: Enable, Smoother, ...).
//             Linux, macOS: settings.ini (platform/store/ini.h: where it is, how it reads and is patched).
//   Logs      Windows: %LOCALAPPDATA%\PushMPC\logs (vslog.h). Linux: $XDG_STATE_HOME/pushmpc/logs, else
//             ~/.local/state/pushmpc/logs. macOS: ~/Library/Logs/PushMPC. PUSHMPC_VS_LOG_DIR overrides it everywhere.
// The resolvers are pure functions (portable_test checks them on any OS); the readers touch the OS.
#pragma once
#include "../../../base/env.h"   // the one environment reader
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include "../../../engines/grain/asked.h"   // grain removal's word
#include "../../../logic/picture/colour_vision.h"
#include "../../../logic/settings/stored.h"   // the one reader (path-independent: capture and Kodi include this file)
#include "../../../logic/settings/settings_abi.h"   // PM_SMOOTHER_AUTO
#include "../../../logic/settings/unlocks.h"   // the unlocks' names and switch rules (every OS)
#include "../../../platform/store/policy_files.h"   // Bind: the settings.ini loader binds the Auto policy set (registry.h's LoadSettings binds itself)
#include "../../../platform/store/ini.h"       // settings.ini: where it is, how it reads (every OS compiles it)
#include "../../../platform/store/log_folder.h"
#include "../../../platform/store/system_store.h"   // StoredSettings: this system's own store
#ifdef _WIN32
#include <windows.h>
#include "../../../engine/include/pushmpc/pm_root.h"   // registry root and subkeys from the names table
#include "../../../engine/include/pushmpc/unlocks.h"   // ReadUnlockMode: the one reader of the Unlocks group
#include "../../../platform/store/registry.h"         // RegRead: the one reader of a stored value
#endif

namespace pmvs {

using pm::ini::LowerAscii; using pm::ini::TrimAscii; using pm::ini::ParseIni; using pm::ini::ResolveSettingsIni;   // the store module's (platform/store/ini.h)
using pm::store::ResolvePosixLogDir;
using pm::store::SettingsIni; using pm::store::StoredSettings;   // the system's store (platform/store/system_store.h)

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
    return pm::ini::Get(SettingsIni(), name);   // read again when the file changed
#endif
}

// one unlock's switch: on Windows the unlock module's (ReadUnlockMode: its environment off switch, then the Unlocks DWORD),
// elsewhere the same environment switch, then settings.ini (whose sections are not told apart: the same flat name)
inline pmu::UnlockMode ReadUnlockSetting(pmu::Unlock u)
{
#ifdef _WIN32
    return pmu::ReadUnlockMode(u);
#else
    return pmu::ModeOf(pmu::EnvOn(pm::stored::Wide(pm_env_str(pm::stored::Bytes(pmu::EnvName(u)).c_str()))), ReadSetting(pm::stored::Bytes(pmu::UnlockName(u)).c_str()));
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
    bool twoSteps = false;           // TwoSteps ("Upscale in two steps")
    std::string target = "screen";   // UpscaleTarget: screen | 1440p | 4k | 5k
    int dedup = -1;       // Dedup: -1 Auto (on), 0 off, 1 on
    int subtitleHold = -1;   // SubtitleHold: -1 Auto (on in the portable engine), 0 off, 1 on
    int holdTransients = -1; // HoldTransients ("Flash protection"): -1 Auto (off, P51), 0 off, 1 on: flashes held instead of interpolated
    int hudLock = -1;        // HudLock (HUD Lock, "steady logos"): -1 Auto (composes only while a still overlay over a moving picture is found), 0 off, 1 on
    pm::areas::Wish areas; // Areas and AreaList ("Areas left alone"): the boxes added pictures leave alone; none = off
    std::string fgMethod;    // FgMethod, as far as the pmml engines go: "" Auto (and the methods they do not have) | PushFlow | VFG-EMA (backend.h IsVfgEmaMethod)
    int transitions = -1;    // TransitionRules: -1 Auto (on), 0 off, 1 on
    std::string motion = "auto";     // PortableMotion: auto (hybrid where NVIDIA optical flow is there, else the block matcher) | blocks | nvof | hybrid
    pm::grain::Wish grain;   // film grain removal as the user asked for it (engines/grain/asked.h): one film's wish is made of it (wish.h OfFilm, OnDevice)
    bool noiseFilter = false; float noiseStrength = 0.5f;   // NoiseFilter, NoiseFilterStrength: the Mac's temporal noise filter and its strength 0..1
    pm::vision::Wish vision; // Colour vision assist: who shows the film decides where it may run (an encode, a film of foreign colours: nowhere)
    int flowOnce = -1; bool lineArt = false, vfgOnly = false;   // the options ml_flow_once (-1 = the engine's choice), ml_line_art, ml_vfg_only
    std::string runtime, models;   // MlRuntime, MlModels: the stored pmml runtime and PushFlow models folders ("" = none)
    std::string preset;      // AutoPreset: the user's Auto preset id (policy_set.h Resolve; pm::DecidePortable(facts, preset))
};
// the stored settings by the one reader (logic/settings/stored.h); get(name) returns the stored text or ""
template <class Get> pm::Settings StoredSettings(Get&& get, pm::stored::Store store = pm::stored::kIni, pm::RouteId route = pm::kRouteCount)
{
    return pm::stored::Read([&](const char* name) { return pm::stored::Value{ pm::stored::Wide(get(name)) }; }, pm::settings::kTable, store, route);
}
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
    s.runtime = pm::stored::Bytes(p.mlRuntime); s.models = pm::stored::Bytes(p.mlModels); s.preset = p.preset;
    s.upscaler = p.upscaler == pm::Upscaler::Off || p.sharper == pm::kOff ? "off" : p.upscaler == pm::Upscaler::Nis ? "nis" : p.upscaler == pm::Upscaler::Fsr ? "fsr" : "auto";   // the others are no engine of this route
    s.target = kTarget[int(p.target)];
    s.twoSteps = p.twoSteps > 0;
    s.dedup = p.dedup;
    s.subtitleHold = p.subtitleHold;
    s.holdTransients = p.holdTransients;
    s.hudLock = p.hudLock;
    s.areas = pm::areas::Asked(p.areas, p.areaList);
    s.transitions = p.transitionRules;
    s.motion = kMotion[int(p.portableMotion)];
    s.grain = pm::grain::Asked(p); s.vision = pm::vision::Asked(p);
    s.noiseFilter = p.noiseFilter; s.noiseStrength = p.noiseStrength;
    s.flowOnce = p.mlFlowOnce; s.lineArt = p.mlLineArt; s.vfgOnly = p.mlVfgOnly;
    s.fgMethod = p.fgMethod == pm::FgMethod::VfgEma ? "VFG-EMA" : p.fgMethod == pm::FgMethod::PushFlow ? "PushFlow" : "";
    return s;
}
template <class Get> PortableSettings LoadPortableSettings(Get&& get) { return ToPortable(StoredSettings(get)); }
inline PortableSettings LoadPortableSettings() { return ToPortable(StoredSettings()); }
// ... and what an open's own options or arguments say over them
template <class Opt> PortableSettings PortableSettingsWith(Opt&& opt, pm::RouteId route = pm::kRouteCount, std::string* given = nullptr) { return ToPortable(SettingsWith(opt, route, given)); }
// film grain removal in front of a host's engine, for one film of that rate; say: a line for the log
inline bool NamesProcessor(const PortableSettings& s) { return LowerAscii(s.device) == pm::grain::kProcessor; }   // PortableDevice = cpu: the user's own word
inline pm::grain::Wish WishOf(const PortableSettings& s, double fps, const std::function<void(const std::string&)>& say)
{
    const char* const any = pm_env("PUSHMPC_VK_ALLOW_CPU"); return pm::grain::OnDevice(pm::grain::OfFilm(s.grain, fps, say, say), { .processor = NamesProcessor(s), .allowCpu = any && *any == '1' });
}

} // namespace pmvs
