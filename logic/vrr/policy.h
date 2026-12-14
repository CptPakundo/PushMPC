// PushMPC: one model of variable refresh (VRR) for every OS, GPU and player. Pure decisions only (standard library, no
// windows.h), so the Windows filter and the portable routes (vsplugin) share them; the per-platform readers and writers
// fill the facts in. A view is for ONE display: the one showing the player's window.
//   capable: the display and GPU can do VRR at all; on: switched on (driver / OS / compositor) for this display;
//   covers: the scope or policy covers this window as it is now (windowed / covering the monitor / full screen);
//   active: engaged for this window now. Auto counts ONLY active == Yes: capability or a display-wide mode alone never
//   counts as VRR (a fixed refresh is assumed, as before).
// The player table is the one list every per-app backend uses (NVIDIA profile, Windows per-program entry, Intel per-app
// value, KDE window rule). The NVIDIA plan follows the driver's facts; the table's profile kind is only a prior.
#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace pm::vrr {

enum class Tri : uint8_t { No, Yes, Unknown };
enum class Backend : uint8_t { Unset, NvDrs, AmdAdl, IntelIgcl, WinOs, LinuxDrm, NvCtrl, KWinRule, KWinPolicy, Mutter, Wlroots, Hyprland, MacScreen, Capture };
// what PushMPC does with a fix: writes it itself (and restores it), asks the user once and then writes, or only tells the
// user where the switch is (the lever is the user's or no write path is proven)
enum class FixAction : uint8_t { WriteAuto, AskOnce, PointOnly };
struct Fix {
    Backend backend = Backend::Unset;
    bool perApp = true;              // false: changes it for the whole display / PC / every app
    FixAction action = FixAction::PointOnly;
    bool untestedOnHardware = false; // no hardware here: written, read back, restored exactly, but never seen working
    std::wstring key;                // the per-app key it writes: exe name, full exe path (Windows per-program entry), window class
    std::wstring what;               // plain sentence for the log and the settings page
};
struct VrrView {
    Tri capable = Tri::Unknown, on = Tri::Unknown, covers = Tri::Unknown, active = Tri::Unknown;
    Backend backend = Backend::Unset;
    std::wstring how;
    std::vector<Fix> fixes;
};

// ------------------------------------------------------------------------------------------------ the core rule
// Yes only when capable, on and covering are all Yes; any No -> No; else Unknown
inline Tri Active(Tri capable, Tri on, Tri covers)
{
    if (capable == Tri::No || on == Tri::No || covers == Tri::No) return Tri::No;
    if (capable == Tri::Yes && on == Tri::Yes && covers == Tri::Yes) return Tri::Yes;
    return Tri::Unknown;
}
inline bool CountsForAuto(const VrrView& v) { return v.active == Tri::Yes; }
inline Tri FromBool(bool b) { return b ? Tri::Yes : Tri::No; }
inline Tri FromInt(int v) { return v < 0 ? Tri::Unknown : v ? Tri::Yes : Tri::No; }   // -1 unknown, 0 no, else yes
inline VrrView Make(Backend b, Tri capable, Tri on, Tri covers, std::wstring how)
{
    VrrView v; v.backend = b; v.capable = capable; v.on = on; v.covers = covers; v.active = Active(capable, on, covers); v.how = std::move(how);
    return v;
}

// ------------------------------------------------------------------------------------------------ NVIDIA (DRS + NvAPI)
// mode / request: the profile's two G-SYNC values (0 off, 1 fullscreen only, 2 fullscreen and windowed; -1 none set:
// the driver default 1); NvScope = their scope alone, used only by NvProgramScope below (the one program check).
// DecideNv: scope = NvProgramScope's answer for the player's program. capable: NvAPI says the monitor can do VRR in its
// mode. running: the driver's display-wide "VRR running" flag (another program may cause it): it confirms, it never decides.
// values: the profile's values for the wording (the filter's log: ": application mode 1, ..."), empty = none.
inline int NvScope(int mode, int request)
{
    auto c = [](int v) { return v < 0 ? 1 : v > 2 ? 2 : v; };
    const int m = c(mode), r = c(request);
    return m < r ? m : r;
}
inline VrrView DecideNv(Tri capable, int scope, bool fullscreen, bool running, const std::wstring& values = {})
{
    const Tri on = FromBool(scope > 0), covers = FromBool(scope == 2 || (scope == 1 && fullscreen));
    VrrView v = Make(Backend::NvDrs, capable, on, covers, L"");
    if (v.active == Tri::Yes) v.how = scope == 2 ? L"G-SYNC for this window (fullscreen and windowed)" : L"G-SYNC for this window (fullscreen only, player fullscreen)";
    else if (capable == Tri::No) v.how = L"the monitor or its mode has no VRR (NVIDIA driver)";
    else if (scope == 0) v.how = L"G-SYNC is off for this program (NVIDIA profile" + values + L")";
    else if (covers == Tri::No) v.how = L"G-SYNC is fullscreen-only and the player is windowed" + (values.empty() ? values : L" (NVIDIA profile" + values + L")");
    else v.how = L"the NVIDIA driver did not say whether the monitor can do VRR";
    if (running) v.how += v.active == Tri::Yes ? L", confirmed running by the driver" : L"; VRR running for another program";
    if (scope != 2) v.fixes.push_back({ Backend::NvDrs, true, FixAction::WriteAuto, false, L"", L"G-SYNC for windowed and fullscreen in the player's NVIDIA profile" });
    return v;
}

// ------------------------------------------------------------------------------------------------ AMD (ADL / ADLX)
// FreeSync is per display (supported, usable in the applied mode, switched on); it engages for flip presentation of a
// window covering its monitor. perGame: the game profile's FreeSync in AMD Software (Unknown until it is readable;
// No = switched off for this player). No AMD hardware here: the per-game write is untested.
inline VrrView DecideAmd(bool supported, bool usableInMode, bool switchedOn, bool coversMonitor, Tri perGame)
{
    const Tri capable = FromBool(supported && usableInMode);
    const Tri on = !switchedOn ? Tri::No : perGame == Tri::No ? Tri::No : Tri::Yes;
    VrrView v = Make(Backend::AmdAdl, capable, on, FromBool(coversMonitor), L"");
    if (v.active == Tri::Yes) v.how = L"FreeSync for this window (AMD driver: on, window covers the monitor)";
    else if (!supported) v.how = L"the monitor has no FreeSync (AMD driver)";
    else if (!usableInMode) v.how = L"FreeSync is not available in this display mode (AMD driver)";
    else if (!switchedOn) v.how = L"FreeSync is off for this display in AMD Software";
    else if (perGame == Tri::No) v.how = L"FreeSync is off in this player's AMD Software game profile";
    else v.how = L"FreeSync engages when the player covers the monitor and the player is windowed (AMD driver)";
    if (supported && usableInMode && perGame == Tri::No)
        v.fixes.push_back({ Backend::AmdAdl, true, FixAction::WriteAuto, true, L"", L"FreeSync on in the player's AMD Software game profile" });
    return v;
}

// ------------------------------------------------------------------------------------------------ Intel (IGCL)
// Arc Sync: supported for the monitor, switched on; covering the monitor engages it (as AMD, INFER: no "running" query).
// A window not covering the monitor only through the per-app VRR_WINDOWED_BLT value, which Intel marks reserved:
// windowedBlt Yes still gives Unknown (never seen working), so Auto does not count it.
inline VrrView DecideIntel(bool supported, bool switchedOn, bool coversMonitor, Tri windowedBlt)
{
    const Tri covers = coversMonitor ? Tri::Yes : windowedBlt == Tri::Yes ? Tri::Unknown : Tri::No;
    VrrView v = Make(Backend::IntelIgcl, FromBool(supported), FromBool(switchedOn), covers, L"");
    if (v.active == Tri::Yes) v.how = L"Adaptive Sync for this window (Intel driver: on, window covers the monitor)";
    else if (!supported) v.how = L"the monitor has no Adaptive Sync (Intel driver)";
    else if (!switchedOn) v.how = L"Adaptive Sync is off in Intel Graphics Software";
    else if (covers == Tri::Unknown) v.how = L"windowed Adaptive Sync is set for the player (Intel's reserved setting, unproven)";
    else v.how = L"Adaptive Sync engages when the player covers the monitor and the player is windowed (Intel driver)";
    if (supported && switchedOn && !coversMonitor && windowedBlt != Tri::Yes)
        v.fixes.push_back({ Backend::IntelIgcl, true, FixAction::WriteAuto, true, L"", L"windowed Adaptive Sync for the player (Intel per-app setting)" });
    return v;
}

// ------------------------------------------------------------------------------------------------ Linux DRM
// VRR_ENABLED per CRTC: -1 the CRTC has no such property, 0 off, 1 on. Only the CRTC that drives the player's output
// counts; when that is not known it counts only if exactly one CRTC is active (one display: it is the player's).
struct DrmCrtc { uint32_t id = 0; bool active = false; int vrrEnabled = -1; };
inline VrrView DecideDrm(const std::vector<DrmCrtc>& crtcs, uint32_t playerCrtc)
{
    const DrmCrtc* pick = nullptr; int activeCount = 0;
    for (const auto& c : crtcs) if (c.active) { ++activeCount; if (playerCrtc && c.id == playerCrtc) pick = &c; }
    if (!playerCrtc && activeCount == 1) for (const auto& c : crtcs) if (c.active) pick = &c;
    if (!pick) {
        VrrView v; v.backend = Backend::LinuxDrm;
        v.how = playerCrtc ? L"the player's output was not found among the active outputs (DRM)" : L"several outputs and the player's is not known (DRM): not counted";
        return v;
    }
    const Tri on = FromInt(pick->vrrEnabled);
    // VRR_ENABLED is what runs now: the compositor sets it for the windows its policy covers
    VrrView v = Make(Backend::LinuxDrm, on == Tri::Yes ? Tri::Yes : Tri::Unknown, on, on, L"");
    v.how = on == Tri::Yes ? L"VRR on for the player's output (DRM VRR_ENABLED)" : on == Tri::No ? L"VRR off for the player's output (DRM VRR_ENABLED)"
                                                                                                 : L"the player's output has no VRR property (DRM)";
    return v;
}

// ------------------------------------------------------------------------------------------------ macOS
// adaptiveMode: the player window's screen has min < max refresh interval (Adaptive-Sync / ProMotion mode). VRR engages
// for a FULL-SCREEN app (Apple, WWDC21 10147). A built-in ProMotion screen in a window: unproven -> Unknown.
inline VrrView DecideMac(bool adaptiveMode, bool fullscreen, bool builtinProMotion)
{
    const Tri covers = fullscreen ? Tri::Yes : builtinProMotion ? Tri::Unknown : Tri::No;
    VrrView v = Make(Backend::MacScreen, adaptiveMode ? Tri::Yes : Tri::Unknown, FromBool(adaptiveMode), covers, L"");
    if (v.active == Tri::Yes) v.how = L"Adaptive-Sync for this window (screen in variable refresh mode, player full screen)";
    else if (!adaptiveMode) v.how = L"the player's screen is not in variable refresh mode";
    else if (covers == Tri::Unknown) v.how = L"ProMotion with a windowed player: not known whether it varies";
    else v.how = L"variable refresh engages for full-screen players and the player is windowed";
    if (!adaptiveMode) v.fixes.push_back({ Backend::MacScreen, false, FixAction::PointOnly, false, L"", L"choose a variable refresh rate in System Settings > Displays" });
    return v;
}

// ------------------------------------------------------------------------------------------------ Windows, portable routes
// The routes outside the DirectShow filter (vsplugin in mpv / VLC) read the filter's NVAPI / AMD ADL facts for the display
// of the player's window and decide here. capable = NVIDIA's "VRR possible" or "running" for that display: the monitor's
// capability bits alone never count. AMD: FreeSync per display; Intel / others: no reader -> Unknown (fixed refresh).
struct WinProbeFacts {
    bool known = false, amd = false;                 // a driver answered; it was AMD's ADL (else NVAPI)
    bool nvPossible = false, nvCaps = false, nvRunning = false; int scope = 1;   // scope: NvProgramScope of the player's program
    bool amdSupported = false, amdUsable = false, amdOn = false;
    bool windowKnown = false;                        // false: the player's window was not found, the primary display was used
};
// NVIDIA "capable" for BOTH Windows routes (the filter's ProbeVrr and DecideWin below), so they cannot drift apart:
// NVAPI's VRR info "possible" (or "requested") or "running" (enabled / display in VRR mode). The monitor capability
// bits (supports VRR, capable in this mode) are read and logged but never count alone: they say what the hardware can
// do, not that G-SYNC is switched on for the display. When unsure, fixed refresh is assumed (the safe side for pacing).
// R3: on this PC the driver gave possible = caps = 1 on the active display, so the dump did not tell the two rules
// apart; the rule is chosen, not measured.
inline bool NvCapable(bool possible, bool caps, bool running) { (void)caps; return possible || running; }
inline VrrView DecideWin(const WinProbeFacts& f, bool fullscreen)
{
    VrrView v;
    if (!f.known) v.how = L"no NVIDIA or AMD driver answered for this display";
    else if (f.amd) v = DecideAmd(f.amdSupported, f.amdUsable, f.amdOn, fullscreen, Tri::Unknown);
    else v = DecideNv(FromBool(NvCapable(f.nvPossible, f.nvCaps, f.nvRunning)), f.scope, fullscreen, f.nvRunning);
    if (!f.windowKnown) v.how += L" (player's window not found: assumed primary display)";
    return v;
}
inline int ToInt(Tri t) { return t == Tri::Yes ? 1 : t == Tri::No ? 0 : -1; }
// fullscreen: the host's flag (1 / 0, -1 unknown) wins; unknown -> whether the window covers its monitor
inline bool PortableFullscreen(int hostFs, bool windowCovers) { return hostFs == 1 || (hostFs < 0 && windowCovers); }
// the PCI vendor of a display adapter from its device ID ("PCI\VEN_10DE&DEV_..."), any case; 0 = none
inline constexpr uint16_t kVenNvidia = 0x10DE, kVenAmd = 0x1002, kVenIntel = 0x8086;
inline uint16_t VendorFromDeviceId(const std::wstring& id)
{
    auto up = [](wchar_t c) { return c >= L'a' && c <= L'z' ? wchar_t(c - 32) : c; };
    for (size_t i = 0; i + 8 <= id.size(); ++i) {
        if (up(id[i]) != L'V' || up(id[i + 1]) != L'E' || up(id[i + 2]) != L'N' || id[i + 3] != L'_') continue;
        uint16_t v = 0; bool ok = true;
        for (size_t k = 0; k < 4 && ok; ++k) {
            const wchar_t c = up(id[i + 4 + k]);
            ok = (c >= L'0' && c <= L'9') || (c >= L'A' && c <= L'F');
            v = uint16_t(v * 16 + (c <= L'9' ? c - L'0' : c - L'A' + 10));
        }
        return ok ? v : 0;
    }
    return 0;
}
// NVAPI first (then AMD) for an NVIDIA adapter or an unknown one (the old order); another vendor: AMD only
inline bool NvidiaFirst(uint16_t vendor) { return vendor == kVenNvidia || vendor == 0; }
// the player's window among this process's top-level windows: the largest visible, not minimized one; 0 = none
struct WinCandidate { uintptr_t h = 0; bool visible = false, minimized = false; long long area = 0; };
inline uintptr_t PickPlayerWindow(const std::vector<WinCandidate>& c)
{
    uintptr_t best = 0; long long bestArea = 0;
    for (const auto& w : c) if (w.visible && !w.minimized && w.area > bestArea) { best = w.h; bestArea = w.area; }
    return best;
}
inline const wchar_t* BackendName(Backend b)
{
    switch (b) {
    case Backend::NvDrs: return L"NVIDIA G-SYNC"; case Backend::AmdAdl: return L"AMD FreeSync"; case Backend::IntelIgcl: return L"Intel Adaptive Sync";
    case Backend::LinuxDrm: return L"DRM"; case Backend::NvCtrl: return L"NV-CONTROL"; case Backend::MacScreen: return L"macOS screen";
    default: return L"no driver";
    }
}
// one log line per probe: "VRR: <backend> capable <t>, on <t>, covers <t>, active <t> on <display>; <how>"
inline std::wstring VrrLogLine(const VrrView& v, const std::wstring& display)
{
    auto t = [](Tri x) { return std::wstring(x == Tri::Yes ? L"yes" : x == Tri::No ? L"no" : L"unknown"); };
    return std::wstring(L"VRR: ") + BackendName(v.backend) + L" capable " + t(v.capable) + L", on " + t(v.on) + L", covers " + t(v.covers) + L", active " + t(v.active) +
           L" on " + display + L"; " + v.how;
}

// ------------------------------------------------------------------------------------------------ the player table
// os bits; nv: the prior for the NVIDIA profile (the driver's facts decide); sharedName: the bare exe name is used by
// other programs too (mpv.exe: SVP's mpv and others), so no bare-name write ever; blt: presents with a blt swap chain
// (MPC Video Renderer without Flip / HDR), the Windows per-program "optimizations for windowed games" candidate;
// kwinClass: the KDE window class for the per-player rule (INFER, to verify on KDE); install: the installer rule.
enum OsBit : unsigned { kWin = 1, kLinux = 2, kMac = 4 };
enum class NvKind : uint8_t { Own, NvidiaPredefined, SharedName, NoExe };
struct Player { const wchar_t* id; const wchar_t* exe; unsigned os; NvKind nv; bool blt; const wchar_t* kwinClass; const wchar_t* install; };
inline const Player kPlayers[] = {
    { L"mpc-hc", L"mpc-hc64.exe", kWin, NvKind::NvidiaPredefined, true, L"", L"always (PushMPC installs into it)" },
    { L"mpc-be", L"mpc-be64.exe", kWin, NvKind::Own, true, L"", L"MPC-BE registry ExePath / Uninstall entry / Program Files (PushMpcExtras.h MpcBeInstalled)" },
    { L"potplayer", L"PotPlayerMini64.exe", kWin, NvKind::Own, false, L"", L"DAUM registry ProgramPath / Program Files (pushmpc-install.ps1 Find-PotPlayerExe)" },
    { L"mpv", L"mpv.exe", kWin | kLinux | kMac, NvKind::SharedName, false, L"mpv", L"PATH / Program Files / scoop (Test-MpvFamily)" },
    { L"mpv-native", L"mpv.exe", kWin, NvKind::SharedName, false, L"", L"PushMPC's own mpv: <InstallDir>\\mpv-native\\mpv.exe (full path only)" },
    { L"mpvnet", L"mpvnet.exe", kWin, NvKind::Own, false, L"", L"PATH / Program Files / scoop (mpv-integration.ps1)" },
    { L"vlc", L"vlc.exe", kWin | kLinux | kMac, NvKind::NvidiaPredefined, false, L"vlc", L"VideoLAN registry InstallDir / Program Files" },
    { L"kodi", L"kodi.exe", kWin | kLinux | kMac, NvKind::Own, false, L"kodi", L"mpv-integration.ps1 (kodi.exe)" },
    { L"mpc-qt", L"mpc-qt.exe", kWin | kLinux, NvKind::Own, false, L"mpc-qt", L"mpv-integration.ps1 (mpc-qt.exe)" },
    { L"smplayer", L"smplayer.exe", kWin | kLinux, NvKind::Own, false, L"smplayer", L"mpv-integration.ps1 (smplayer.exe; plays through mpv.exe)" },
    { L"stremio", L"stremio-shell-ng.exe", kWin | kLinux, NvKind::Own, false, L"", L"mpv-integration.ps1 (stremio-shell-ng.exe / stremio.exe)" },
    // exe names not read this round: no per-exe lever until they are (next round)
    { L"plex", L"", kWin | kLinux | kMac, NvKind::NoExe, false, L"", L"Program Files\\Plex\\Plex (exe name to read)" },
    { L"plex-htpc", L"", kWin | kLinux, NvKind::NoExe, false, L"", L"Program Files\\Plex\\Plex HTPC (exe name to read)" },
    { L"jellyfin-desktop", L"", kWin | kLinux | kMac, NvKind::NoExe, false, L"", L"LOCALAPPDATA Jellyfin Desktop (exe name to read)" },
    { L"celluloid", L"", kLinux, NvKind::NoExe, false, L"io.github.celluloid_player.Celluloid", L"distribution package" },
    { L"haruna", L"", kLinux, NvKind::NoExe, false, L"org.kde.haruna", L"distribution package" },
    { L"iina", L"", kMac, NvKind::NoExe, false, L"", L"/Applications/IINA.app (no per-app lever on macOS)" },
};
inline bool IEq(const std::wstring& a, const std::wstring& b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        wchar_t x = a[i], y = b[i];
        if (x >= L'A' && x <= L'Z') x = wchar_t(x - L'A' + L'a');
        if (y >= L'A' && y <= L'Z') y = wchar_t(y - L'A' + L'a');
        if (x != y) return false;
    }
    return true;
}
// the row for an exe name (the first: "mpv" before "mpv-native"); nullptr: not a player PushMPC knows
inline const Player* FindByExe(const std::wstring& exe)
{
    for (const auto& p : kPlayers) if (*p.exe && IEq(p.exe, exe)) return &p;
    return nullptr;
}
inline const Player* FindById(const std::wstring& id)
{
    for (const auto& p : kPlayers) if (IEq(p.id, id)) return &p;
    return nullptr;
}

// the OS-level fixes for a player (vendor fixes come from the Decide functions):
//   Windows, blt presenter: "optimizations for windowed games" per program, keyed on the FULL exe path (the OS keys its
//   per-program entries on paths), only our token, unknown tokens kept - when the per-program way is proven
//   (perProgramWorks Yes); else (No / not yet tested) only a pointer to the global switch (it changes every app);
//   KDE (Plasma 6.1+): a per-player window rule forcing adaptive sync, asked once, removed on switch-off / uninstall.
inline std::vector<Fix> OsFixes(const Player& p, unsigned os, Tri perProgramWorks, const std::wstring& exePath, bool kde)
{
    std::vector<Fix> f;
    if ((os & kWin) && (p.os & kWin) && p.blt) {
        if (perProgramWorks == Tri::Yes && !exePath.empty())
            f.push_back({ Backend::WinOs, true, FixAction::WriteAuto, false, exePath, L"Windows optimizations for windowed games for this player" });
        else
            f.push_back({ Backend::WinOs, false, FixAction::PointOnly, false, L"", L"Windows Settings > Display > Graphics: optimizations for windowed games (all apps)" });
    }
    if ((os & kLinux) && kde && *p.kwinClass)
        f.push_back({ Backend::KWinRule, true, FixAction::AskOnce, false, p.kwinClass, L"a KDE window rule giving this player adaptive sync in a window" });
    return f;
}

// ------------------------------------------------------------------------------------------------ NVIDIA write plan
// One plan per NVIDIA PROFILE (NVIDIA's "Media Player Classic" profile lists several programs: written once, recorded
// once). The driver's facts decide:
//   the global / base profile: never; a shared exe name (mpv.exe): never by bare name - only PushMPC's own build by its
//   full path (the driver's acceptance of a path entry is untested), else skipped; NVIDIA's own (predefined) profile:
//   only our two values are written into it, the old ones recorded for an exact restore; our own single-program
//   profile: written; a profile the user shares between programs: refused; no profile: one of our own is made.
//   NVIDIA's profile gated by its own 0x1077A11A = 0 (kNvVrrGateId): Gated - nothing written without the user's OK
//   (one elevated step, see kNvVrrGateId).
enum class NvPlanKind : uint8_t { UseOwn, CreateOwn, CreateByPath, WriteIntoNvidia, Gated, Skip, Refuse };
// gated: NVIDIA's profile holds 0x1077A11A = 0 of its own (read from the driver by NvFacts, never from the name)
struct NvProfileFacts { bool found = false, predefined = false, isGlobalOrBase = false, gated = false; std::wstring profileName; std::vector<std::wstring> apps; };
// a recorded old value: Absent = the profile had none of its own (inherited); UserSet = a value of its own;
// NvidiaDefault = NVIDIA's predefined value in its own profile (restore = back to NVIDIA's default, not a plain set);
// NotRecorded = never written by PushMPC (the gate outside the elevated step, old records): restore leaves it
enum class OldOrigin : uint8_t { Absent, UserSet, NvidiaDefault, NotRecorded };
struct OldValue { OldOrigin origin = OldOrigin::Absent; uint32_t value = 0; };
struct NvRestoreRecord { std::wstring profileName, exe; bool created = false; OldValue mode, request, appOverride, gate{ OldOrigin::NotRecorded, 0 }; };
struct NvPlan { NvPlanKind kind = NvPlanKind::Skip; std::wstring key; bool untested = false; std::wstring why; };
// app entry names this exe (bare or ...\exe / .../exe, case-insensitive)
inline bool AppIsExe(const std::wstring& app, const std::wstring& exe)
{
    if (exe.empty() || app.size() < exe.size()) return false;
    const size_t at = app.size() - exe.size();
    if (!IEq(app.substr(at), exe)) return false;
    return at == 0 || app[at - 1] == L'\\' || app[at - 1] == L'/';
}
// ownPath: PushMPC's own build's full exe path when this row is it (empty otherwise); done: profile names already
// planned this run (a second program of the same profile adds nothing)
inline NvPlan PlanNv(const Player& p, const NvProfileFacts& f, const std::wstring& ownPath, const std::vector<std::wstring>& done = {})
{
    NvPlan r;
    if (!*p.exe || !(p.os & kWin)) { r.why = L"no Windows exe for this player"; return r; }
    if (f.isGlobalOrBase) { r.kind = NvPlanKind::Refuse; r.why = L"the global profile is never written"; return r; }
    if (p.nv == NvKind::SharedName) {
        if (!ownPath.empty() && (!f.found || f.predefined == false)) { r.kind = NvPlanKind::CreateByPath; r.key = ownPath; r.untested = true; r.why = L"PushMPC's own build by its full path (driver acceptance untested)"; return r; }
        r.why = std::wstring(p.exe) + L" is used by other programs too; never written by its bare name";
        return r;
    }
    for (const auto& d : done) if (f.found && IEq(d, f.profileName)) { r.why = L"profile already planned for another program"; return r; }
    if (!f.found) { r.kind = NvPlanKind::CreateOwn; r.key = p.exe; r.why = L"no profile: one of PushMPC's own"; return r; }
    if (f.predefined && f.gated) { r.kind = NvPlanKind::Gated; r.key = f.profileName; r.why = L"NVIDIA's profile \"" + f.profileName + L"\" keeps G-SYNC off for this program; PushMPC cannot change that without your OK"; return r; }
    if (f.predefined) { r.kind = NvPlanKind::WriteIntoNvidia; r.key = f.profileName; r.why = L"NVIDIA's own profile: only the two G-SYNC values, old ones recorded"; return r; }
    if (f.apps.size() == 1 && AppIsExe(f.apps[0], p.exe)) { r.kind = NvPlanKind::UseOwn; r.key = f.profileName; r.why = L"the player's own profile"; return r; }
    r.kind = NvPlanKind::Refuse; r.why = L"a profile shared with other programs (the user's): not written";
    return r;
}
// restore of one value: current = the value now (-1 none of its own), written = what we wrote
enum class NvRestoreStep : uint8_t { Delete, SetOld, RestoreNvidiaDefault, KeepUsersChange, Leave };
inline NvRestoreStep RestoreStep(const OldValue& old, int current, uint32_t written)
{
    if (old.origin == OldOrigin::NotRecorded) return NvRestoreStep::Leave;
    if (current < 0 || uint32_t(current) != written) return NvRestoreStep::KeepUsersChange;
    if (old.origin == OldOrigin::Absent) return NvRestoreStep::Delete;
    if (old.origin == OldOrigin::NvidiaDefault) return NvRestoreStep::RestoreNvidiaDefault;
    return NvRestoreStep::SetOld;
}

// ------------------------------------------------------------------------------------------------ NVIDIA writer engine
// The apply / restore / state walk over an abstract driver and backup store (the filter wraps NVAPI + HKCU NvBackup,
// auto_test a fake). One record per PROFILE (key = profile name), saved BEFORE the driver write; an older per-exe record
// (key = exe, from earlier builds) counts as the first record for that exe and is restored the same way. We always
// write 2 / 2 (full screen and windowed). CreateByPath is planned but never executed until a driver test of a full-path
// entry passes (untested): note only.
inline constexpr uint32_t kNvVrrModeId = 0x1194F158, kNvVrrRequestId = 0x1094F1F7, kNvWritten = 2;
// VRR_APP_OVERRIDE (NVCP "G-SYNC" per-program setting; NvApiDriverSettings.h: ALLOW 0, FORCE_OFF 1, DISALLOW 2, ULMB 3,
// FIXED_REFRESH 4). NVIDIA's predefined "Media Player Classic" profile carries FORCE_OFF as its default, one of that
// profile's settings. FORCE_OFF alone does block G-SYNC (measured on a predefined profile whose only setting it is),
// but writing ALLOW here together with the two ids above was measured NOT enough to get G-SYNC for MPC-HC (still
// fixed refresh): see kNvVrrGateId. We write ALLOW (where no gate holds) and restore it like the other two.
inline constexpr uint32_t kNvVrrAppOverrideId = 0x10A879CF, kNvAppOverrideWritten = 0;
// predefined 0x1077A11A = 0 keeps G-SYNC off even with 10A879CF = ALLOW (measured R8: MPC, Unreal CRC FIXED; EA without
// it VRR); not writable non-elevated (-137 NVAPI_INVALID_USER_PRIVILEGE, measured R8/R9); an own profile cannot take the
// exe (-167 NVAPI_EXECUTABLE_ALREADY_IN_USE, measured R9). An ELEVATED write of 1077A11A = 1 + 10A879CF = 0 on that
// profile gives VRR, and an elevated restore-default of both ids brings the driver back identical (measured T1 on the
// TV: mpc-hc64.exe 8.332 ms median, dump identical) - route 1: the elevated step (NvElevated below; host: the updater's --nv-gate mode), only after the user's OK. Moving the
// exe into our profile (route 2, the fallback when the user declines) is unproven: needs a TV test.
inline constexpr uint32_t kNvVrrGateId = 0x1077A11A, kNvGateWritten = 1;
// every id PushMPC writes, with the value written (one list for apply, restore, state and the backup record); the last
// kNvElevatedCount ids are the elevated step's set on a gated profile (the gate + the G-SYNC override), never more
inline constexpr uint32_t kNvIds[4] = { kNvVrrModeId, kNvVrrRequestId, kNvVrrAppOverrideId, kNvVrrGateId };
inline constexpr uint32_t kNvWrittenOf[4] = { kNvWritten, kNvWritten, kNvAppOverrideWritten, kNvGateWritten };
inline constexpr size_t kNvElevatedFirst = 2, kNvElevatedCount = 2;
// the Windows players the NVIDIA writer looks at (moved from routes/dshow/src/PushMpcExtras.h; each is a row of kPlayers)
inline const wchar_t* const kNvPlayers[] = { L"mpc-hc64.exe", L"mpc-be64.exe", L"PotPlayerMini64.exe", L"mpv.exe", L"mpvnet.exe", L"vlc.exe" };
// after the save: the player's values read back, the global values before and after (-1: none); empty = as meant
inline std::wstring VerifyNote(const std::wstring& exe, int mode, int request, int globModeBefore, int globReqBefore, int globModeAfter, int globReqAfter)
{
    auto n = [](int v) { return std::to_wstring(v); };
    std::wstring r;
    if (mode != 2 || request != 2) r += exe + L": read back " + n(mode) + L" / " + n(request) + L" instead of 2 / 2; ";
    if (globModeBefore != globModeAfter || globReqBefore != globReqAfter)
        r += L"the global profile changed (" + n(globModeBefore) + L" / " + n(globReqBefore) + L" -> " + n(globModeAfter) + L" / " + n(globReqAfter) + L"); ";
    return r;
}
struct NvRead { bool own = false, isNvidiaDefault = false; uint32_t value = 0; };   // own: a value of this profile's own
struct NvDrsIo {
    virtual ~NvDrsIo() = default;
    virtual void* Find(const std::wstring& exe) = 0;                                     // the profile listing exe (nullptr: none)
    virtual bool Facts(void* prof, NvProfileFacts& f, uint32_t& settings) = 0;           // false: unreadable
    virtual bool Read(void* prof, uint32_t id, NvRead& r) = 0;
    virtual bool Set(void* prof, uint32_t id, uint32_t v) = 0;
    virtual bool Delete(void* prof, uint32_t id) = 0;
    virtual bool RestoreDefault(void* prof, uint32_t id) = 0;                            // false: not available / refused
    virtual void* Create(const std::wstring& name, const std::wstring& app) = 0;
    virtual bool DeleteProfile(void* prof) = 0;
    virtual bool Save() = 0;
    virtual void* Global() { return nullptr; }                                           // the global profile (nullptr: not read)
};
// the facts of a profile (prof nullptr: none, f.found false); false when unreadable
inline bool NvFacts(NvDrsIo& io, void* prof, NvProfileFacts& f, uint32_t& settings)
{
    if (!prof) return true;
    if (!io.Facts(prof, f, settings)) return false;
    f.found = true;
    NvRead g; f.gated = f.predefined && io.Read(prof, kNvVrrGateId, g) && g.own && g.value == 0;
    return true;
}
// THE G-SYNC check for one program (StateNv below = the windowed-VRR feature's state, and the filter's live probe): the scope
// its profile's two values give (0 off, 1 fullscreen only, 2 fullscreen and windowed; -1 none: driver default 1), 0 when
// NVIDIA's gate holds (gated, R8) or a G-SYNC override other than ALLOW (NVIDIA's MPC profile ships FORCE_OFF) applies
inline int NvProgramScope(int mode, int request, int appOverride, bool gated)
{
    return gated || (appOverride >= 0 && appOverride != int(kNvAppOverrideWritten)) ? 0 : NvScope(mode, request);
}
// a program's profile as the driver applies it: facts + the three values (the profile's own, else the global profile's)
struct NvProgram { bool readable = false, own = false; NvProfileFacts f; int mode = -1, request = -1, appOverride = -1;
                   int Scope() const { return NvProgramScope(mode, request, appOverride, f.gated); } };
inline NvProgram ReadNvProgram(NvDrsIo& io, void* prof)
{
    NvProgram p; uint32_t settings = 0;
    if (!NvFacts(io, prof, p.f, settings)) return p;
    p.readable = true;
    void* glob = io.Global(); int owned = 0;
    auto value = [&](uint32_t id) {
        NvRead r;
        if (prof && io.Read(prof, id, r) && r.own) { ++owned; return int(r.value); }
        return glob && io.Read(glob, id, r) && r.own ? int(r.value) : -1;
    };
    p.mode = value(kNvVrrModeId); p.request = value(kNvVrrRequestId); p.own = owned == 2; p.appOverride = value(kNvVrrAppOverrideId);
    return p;
}
struct NvBackupStore {
    virtual ~NvBackupStore() = default;
    virtual std::vector<std::wstring> Keys() = 0;
    virtual bool Load(const std::wstring& key, NvRestoreRecord& r) = 0;   // old per-exe keys: r.exe = key, profileName empty
    virtual bool Save(const std::wstring& key, const NvRestoreRecord& r) = 0;   // writes every value of EncodeRecord (overwrite only)
    virtual bool Remove(const std::wstring& key) = 0;
};
struct NvTarget { const Player* p = nullptr; std::wstring ownPath; };
// covered: players whose profile was already written for another player this run (counted as done, not "left alone")
// gated: players NVIDIA's gate keeps off (nothing written; the OSD / app shows the note and asks)
struct NvApplyResult { std::vector<std::wstring> written, covered, gated, notes, errors; bool saved = false; };
// the targets for a list of exe names (unknown ones dropped; mpv.exe -> the "mpv" row) plus PushMPC's own mpv by its path
inline std::vector<NvTarget> NvTargetsFor(const std::vector<std::wstring>& exes, const std::wstring& ownMpvPath)
{
    std::vector<NvTarget> t;
    for (const auto& e : exes) if (const Player* p = FindByExe(e)) t.push_back({ p, L"" });
    if (!ownMpvPath.empty()) if (const Player* p = FindById(L"mpv-native")) t.push_back({ p, ownMpvPath });
    return t;
}
// the backup record as registry values (one key per record): Exe, Profile (REG_SZ), Created (REG_DWORD 1), and per id
// (8 hex digits) REG_DWORD = the user's value, REG_SZ "absent" = none of its own, REG_SZ "nvidia-default:XXXXXXXX" =
// NVIDIA's predefined value (kept for the fallback when the driver's restore-default call is missing). Old per-exe keys
// (earlier builds) have no Exe value: exe = the key name, no profile name.
struct NvRegVal { bool present = false, isDword = false; uint32_t dword = 0; std::wstring str; };
using NvRegVals = std::vector<std::pair<std::wstring, NvRegVal>>;
inline std::wstring Hex8(uint32_t v)
{
    static const wchar_t d[] = L"0123456789ABCDEF";
    std::wstring s(8, L'0');
    for (int i = 7; i >= 0; --i, v >>= 4) s[size_t(i)] = d[v & 15];
    return s;
}
inline NvRegVal EncodeOld(const OldValue& o)
{
    NvRegVal r; r.present = true;
    if (o.origin == OldOrigin::UserSet) { r.isDword = true; r.dword = o.value; }
    else if (o.origin == OldOrigin::NvidiaDefault) r.str = L"nvidia-default:" + Hex8(o.value);
    else r.str = o.origin == OldOrigin::NotRecorded ? L"not-recorded" : L"absent";
    return r;
}
inline OldValue DecodeOld(const NvRegVal& r)
{
    if (!r.present) return {};
    if (r.isDword) return { OldOrigin::UserSet, r.dword };
    if (r.str == L"not-recorded") return { OldOrigin::NotRecorded, 0 };
    const std::wstring pre = L"nvidia-default";
    if (r.str.compare(0, pre.size(), pre) == 0) {
        uint32_t v = 1;   // a bare "nvidia-default" (never written): the driver default for these ids
        if (r.str.size() > pre.size() + 1 && r.str[pre.size()] == L':') {
            v = 0;
            for (size_t i = pre.size() + 1; i < r.str.size(); ++i) {
                const wchar_t c = r.str[i];
                v = v * 16 + uint32_t(c >= L'0' && c <= L'9' ? c - L'0' : c >= L'A' && c <= L'F' ? c - L'A' + 10 : c >= L'a' && c <= L'f' ? c - L'a' + 10 : 0);
            }
        }
        return { OldOrigin::NvidiaDefault, v };
    }
    return {};   // "absent" or anything unknown
}
// the record's old values in kNvIds order
inline std::array<const OldValue*, 4> Olds(const NvRestoreRecord& r) { return { &r.mode, &r.request, &r.appOverride, &r.gate }; }
// TOTAL: every name is written on each save (Created 0/1, every id, NotRecorded too), so a store that only overwrites
// (the registry) holds exactly the last record
inline NvRegVals EncodeRecord(const NvRestoreRecord& r)
{
    NvRegVals v;
    NvRegVal s; s.present = true;
    s.str = r.exe; v.push_back({ L"Exe", s });
    s.str = r.profileName; v.push_back({ L"Profile", s });
    NvRegVal c; c.present = c.isDword = true; c.dword = r.created ? 1 : 0; v.push_back({ L"Created", c });
    const auto olds = Olds(r);
    for (size_t i = 0; i < olds.size(); ++i) v.push_back({ Hex8(kNvIds[i]), EncodeOld(*olds[i]) });
    return v;
}
inline NvRestoreRecord DecodeRecord(const std::wstring& key, const NvRegVals& vals)
{
    auto get = [&](const std::wstring& n) { for (const auto& [k, x] : vals) if (IEq(k, n)) return x; return NvRegVal{}; };
    NvRestoreRecord r;
    const NvRegVal exe = get(L"Exe"), prof = get(L"Profile"), created = get(L"Created");
    if (exe.present && !exe.isDword && !exe.str.empty()) { r.exe = exe.str; r.profileName = prof.present && !prof.isDword ? prof.str : L""; }
    else r.exe = key;   // an old per-exe key
    r.created = created.present && created.isDword && created.dword != 0;
    r.mode = DecodeOld(get(Hex8(kNvVrrModeId)));
    r.request = DecodeOld(get(Hex8(kNvVrrRequestId)));
    r.appOverride = DecodeOld(get(Hex8(kNvVrrAppOverrideId)));
    const NvRegVal g = get(Hex8(kNvVrrGateId));
    if (g.present) r.gate = DecodeOld(g);   // missing: not recorded (records from the non-elevated path and older builds)
    return r;
}
inline OldValue OldFrom(const NvRead& r) { return !r.own ? OldValue{} : OldValue{ r.isNvidiaDefault ? OldOrigin::NvidiaDefault : OldOrigin::UserSet, r.value }; }
inline std::wstring NvOwnProfileName(const std::wstring& exe) { return L"PushMPC " + exe; }
// the profile's current values into a record (gate too only for the elevated step's record)
inline void RecordOld(NvDrsIo& io, void* prof, NvRestoreRecord& r, bool gate)
{
    NvRead m, q, o, g; io.Read(prof, kNvVrrModeId, m); io.Read(prof, kNvVrrRequestId, q); io.Read(prof, kNvVrrAppOverrideId, o);
    r.mode = OldFrom(m); r.request = OldFrom(q); r.appOverride = OldFrom(o);
    if (gate) { io.Read(prof, kNvVrrGateId, g); r.gate = OldFrom(g); }
}
inline NvApplyResult ApplyNv(NvDrsIo& io, NvBackupStore& st, const std::vector<NvTarget>& targets)
{
    NvApplyResult out;
    std::vector<std::wstring> done, keys = st.Keys();
    auto hasKey = [&](const std::wstring& k) { for (const auto& x : keys) if (IEq(x, k)) return true; return false; };
    auto note = [&](const std::wstring& n) { for (const auto& x : out.notes) if (x == n) return; out.notes.push_back(n); };
    for (const auto& t : targets) {
        if (!t.p || !*t.p->exe) continue;
        const Player& p = *t.p;
        const std::wstring exe = p.exe;
        void* prof = io.Find(exe);
        NvProfileFacts f; uint32_t settings = 0;
        if (!NvFacts(io, prof, f, settings)) { note(exe + L": its driver profile could not be read; left alone"); continue; }
        const NvPlan plan = PlanNv(p, f, t.ownPath, done);
        if (plan.kind == NvPlanKind::Skip && f.found && !f.isGlobalOrBase) {
            bool inDone = false; for (const auto& d : done) if (IEq(d, f.profileName)) inDone = true;
            if (inDone) { out.covered.push_back(exe); continue; }
        }
        if (plan.kind == NvPlanKind::Gated) { note(exe + L": " + plan.why); out.gated.push_back(exe); continue; }
        if (plan.kind == NvPlanKind::Skip || plan.kind == NvPlanKind::Refuse) { note(exe + L": " + plan.why); continue; }
        if (plan.kind == NvPlanKind::CreateByPath) { note(plan.key + L": not written (a full-path driver entry is untested)"); continue; }
        const std::wstring name = plan.kind == NvPlanKind::CreateOwn ? NvOwnProfileName(exe) : f.profileName;
        // the first record wins: this profile's, or an older per-exe one for this exe
        if (!hasKey(name) && !hasKey(exe)) {
            NvRestoreRecord r; r.profileName = name; r.exe = exe; r.created = plan.kind == NvPlanKind::CreateOwn;
            if (prof) RecordOld(io, prof, r, false);
            if (!st.Save(name, r)) { out.errors.push_back(exe + L": the backup could not be saved"); continue; }
            keys.push_back(name);
        }
        if (plan.kind == NvPlanKind::CreateOwn) {
            prof = io.Create(name, exe);
            if (!prof) { out.errors.push_back(exe + L": the profile could not be created"); continue; }
        }
        if (!io.Set(prof, kNvVrrModeId, kNvWritten) || !io.Set(prof, kNvVrrRequestId, kNvWritten)
            || !io.Set(prof, kNvVrrAppOverrideId, kNvAppOverrideWritten)) { out.errors.push_back(exe + L": the setting was refused"); continue; }
        done.push_back(name);
        out.written.push_back(exe);
    }
    if (!out.written.empty()) { out.saved = io.Save(); if (!out.saved) out.errors.push_back(L"the driver settings could not be saved"); }
    return out;
}
// true when every record was handled and the driver saved (records cleared); kept: user changes and grown profiles left
// A record still holding the gate waits for the elevated step (NvElevatedRestores): kept, never touched here, so one
// refused gate never blocks the others
inline bool RestoreNv(NvDrsIo& io, NvBackupStore& st, std::vector<std::wstring>& kept)
{
    bool ok = true;
    std::vector<std::wstring> done;
    for (const auto& key : st.Keys()) {
        NvRestoreRecord r;
        if (!st.Load(key, r)) { ok = false; continue; }
        if (r.gate.origin != OldOrigin::NotRecorded) { kept.push_back(r.exe + L" (waits for Windows' permission)"); continue; }
        done.push_back(key);
        void* prof = io.Find(r.exe);
        if (!prof) continue;   // the profile is gone: nothing of ours left
        NvProfileFacts f; uint32_t settings = 0;
        if (!io.Facts(prof, f, settings)) { ok = false; continue; }
        if (f.isGlobalOrBase) { kept.push_back(r.exe + L" (now in the global profile: never written)"); continue; }
        if (!r.profileName.empty() && !IEq(r.profileName, f.profileName)) { kept.push_back(r.exe + L" (moved to another profile)"); continue; }
        NvRead m, q, o; io.Read(prof, kNvVrrModeId, m); io.Read(prof, kNvVrrRequestId, q); io.Read(prof, kNvVrrAppOverrideId, o);
        const int cm = m.own ? int(m.value) : -1, cq = q.own ? int(q.value) : -1, co = o.own ? int(o.value) : -1;
        if (r.created) {
            // ours only while it is not NVIDIA's and carries our name; deleted while it holds nothing but our values and one program
            const bool mine = !f.predefined && IEq(f.profileName, NvOwnProfileName(r.exe));
            if (!mine) { kept.push_back(r.exe + L" (not PushMPC's profile)"); continue; }
            const uint32_t ourVals = (m.own ? 1u : 0u) + (q.own ? 1u : 0u) + (o.own ? 1u : 0u);
            if (settings <= ourVals && f.apps.size() <= 1) { ok = io.DeleteProfile(prof) && ok; continue; }
            kept.push_back(r.exe + L" (PushMPC's profile has other settings now)");
        }
        NvRead g; io.Read(prof, kNvVrrGateId, g);
        const OldValue olds[] = { r.created ? OldValue{} : r.mode, r.created ? OldValue{} : r.request, r.created ? OldValue{} : r.appOverride, r.gate };
        const int cur[] = { cm, cq, co, g.own ? int(g.value) : -1 };
        bool changed = false;
        for (int i = 0; i < 4; ++i) {
            switch (RestoreStep(olds[i], cur[i], kNvWrittenOf[i])) {
            case NvRestoreStep::Delete: ok = io.Delete(prof, kNvIds[i]) && ok; break;
            case NvRestoreStep::SetOld: ok = io.Set(prof, kNvIds[i], olds[i].value) && ok; break;
            case NvRestoreStep::RestoreNvidiaDefault:   // fallback when the driver call is missing: NVIDIA's recorded value
                if (!io.RestoreDefault(prof, kNvIds[i])) ok = io.Set(prof, kNvIds[i], olds[i].value) && ok;
                break;
            case NvRestoreStep::KeepUsersChange: if (!changed) kept.push_back(r.exe + L" (changed since)"); changed = true; break;
            }
        }
    }
    if (ok) { ok = io.Save(); if (ok) for (const auto& k : done) ok = st.Remove(k) && ok; }
    return ok;
}
// 1: the host's profile and every other one PushMPC may write hold 2 / 2; 0: not. The host decides in ANY readable
// profile it has (NVIDIA's, its own, or one the user shares: its own values there must be 2 / 2); a host without a
// profile, with an unreadable one or in the global profile: 0. Other players: refused / skipped / unreadable do not count.
inline int StateNv(NvDrsIo& io, const std::vector<NvTarget>& targets, const std::wstring& hostExe)
{
    int state = 1; bool sawHost = false;
    for (const auto& t : targets) {
        if (!t.p || !*t.p->exe) continue;
        const bool host = IEq(t.p->exe, hostExe); sawHost = sawHost || host;
        void* prof = io.Find(t.p->exe);
        const NvProgram g = ReadNvProgram(io, prof);
        if (!g.readable || g.f.gated) { if (host) state = 0; continue; }   // 2 / 2 + ALLOW under the gate is still fixed refresh (R8)
        const NvPlan plan = PlanNv(*t.p, g.f, L"");
        const bool hostReads = host && prof && !g.f.isGlobalOrBase;
        if (!hostReads && plan.kind != NvPlanKind::UseOwn && plan.kind != NvPlanKind::WriteIntoNvidia) { if (host) state = 0; continue; }
        if (!g.own || g.Scope() != 2) state = 0;   // its own 2 / 2, no override blocking it (e.g. NVIDIA's FORCE_OFF)
    }
    return sawHost ? state : 0;   // the host not among the targets: not known to be set
}

// ------------------------------------------------------------------------------------------------ NVIDIA elevated step (route 1)
// NVIDIA's gated profile (Gated plan) needs one elevated write: only the elevated set of kNvIds, nothing else. The app asks
// the user first (one OK per profile; the record holding the gate is that OK, remembered), records the old values in the
// user's own backup BEFORE the step (non-elevated: the elevated side may run under another account's HKCU, and after the
// write 10A879CF reads as an own value, losing its NVIDIA-default origin), then starts the step ("runas", exit code below).
// The step itself reads no record: apply needs NVIDIA's profile still gated; restore puts back NVIDIA's default for each id
// of the set that still holds our value (a value the user changed since is left).
enum class NvElevOp : uint8_t { Apply, Restore };
enum NvElevRc : int { kElevOk = 0, kElevBadArgs = 2, kElevNoDriver = 3, kElevNoProfile = 4, kElevNotGated = 5, kElevRefused = 6,
                      kElevSaveFailed = 7, kElevVerifyFailed = 8, kElevStartFailed = 9, kElevDeclined = 1223 /* ERROR_CANCELLED from ShellExecuteEx */ };
// the step's argv: op + one known player exe (ids and values are fixed here, never taken from the command line)
inline bool NvElevArgs(const std::wstring& op, const std::wstring& exe, NvElevOp& o)
{
    if (op == L"apply") o = NvElevOp::Apply; else if (op == L"restore") o = NvElevOp::Restore; else return false;
    for (const wchar_t* e : kNvPlayers) if (IEq(e, exe)) return FindByExe(exe) != nullptr;
    return false;
}
// the write (session one); NvElevCheck reads back in a fresh session (the driver's saved state)
// apply: only where the plan for this player's row is Gated (shared names, user profiles, ungated: never)
inline bool NvGatedPlan(const std::wstring& exe, const NvProfileFacts& f) { const Player* p = FindByExe(exe); return p && PlanNv(*p, f, L"").kind == NvPlanKind::Gated; }
inline int NvElevated(NvDrsIo& io, NvElevOp op, const std::wstring& exe)
{
    void* prof = io.Find(exe);
    NvProfileFacts f; uint32_t settings = 0;
    if (!prof || !NvFacts(io, prof, f, settings) || !f.found) return kElevNoProfile;
    if (op == NvElevOp::Apply ? !NvGatedPlan(exe, f) : !f.predefined || f.isGlobalOrBase) return kElevNotGated;   // only NVIDIA's own profile
    for (size_t i = kNvElevatedFirst; i < kNvElevatedFirst + kNvElevatedCount; ++i) {
        if (op == NvElevOp::Apply) { if (!io.Set(prof, kNvIds[i], kNvWrittenOf[i])) return kElevRefused; continue; }
        NvRead r;
        if (io.Read(prof, kNvIds[i], r) && r.own && !r.isNvidiaDefault && r.value == kNvWrittenOf[i] && !io.RestoreDefault(prof, kNvIds[i])) return kElevRefused;
    }
    return io.Save() ? kElevOk : kElevSaveFailed;
}
inline int NvElevCheck(NvDrsIo& io, NvElevOp op, const std::wstring& exe)
{
    void* prof = io.Find(exe);
    NvProfileFacts f; uint32_t settings = 0;
    if (!prof || !NvFacts(io, prof, f, settings) || !f.found) return kElevNoProfile;
    NvRead g, o; io.Read(prof, kNvVrrGateId, g); io.Read(prof, kNvVrrAppOverrideId, o);
    const bool ours = g.own && g.value == kNvGateWritten && o.own && o.value == kNvAppOverrideWritten;
    return op == NvElevOp::Apply ? (ours ? kElevOk : kElevVerifyFailed) : (f.gated ? kElevOk : kElevVerifyFailed);
}
// THE elevated step's whole run (host: the updater's `--nv-gate apply|restore <exe>`; its exit code = the result, NvElevText
// its words): open() gives a loaded driver session (null: no driver), a fresh one per phase so the read-back sees what the
// driver saved. A refused write returns before Save (nothing persists); a saved apply that does not read back is restored.
template <class Open> int NvGateMain(const std::vector<std::wstring>& args, Open open)   // args: what follows --nv-gate
{
    NvElevOp o{};
    if (args.size() != 2 || !NvElevArgs(args[0], args[1], o)) return kElevBadArgs;
    const std::wstring& exe = args[1];
    int rc = kElevNoDriver;
    if (auto io = open()) rc = NvElevated(*io, o, exe);
    if (rc != kElevOk) return rc;
    rc = kElevNoDriver;
    if (auto io = open()) rc = NvElevCheck(*io, o, exe);
    if (rc != kElevOk && o == NvElevOp::Apply) if (auto io = open()) NvElevated(*io, NvElevOp::Restore, exe);   // rollback
    return rc;
}
// the caller's record before the apply step (non-elevated): the profile's record (an existing one keeps its values and
// gains the gate); false: not a Gated plan or not saved. undo: the store before, for NvElevUndo after a failed or
// declined step (nothing was written, so nothing may wait for a restore)
struct NvPreRecord { std::wstring key; bool had = false; NvRestoreRecord prev; };
inline bool NvRecordGated(NvDrsIo& io, NvBackupStore& st, const std::wstring& exe, NvPreRecord& undo)
{
    void* prof = io.Find(exe);
    NvProfileFacts f; uint32_t settings = 0;
    if (!prof || !NvFacts(io, prof, f, settings) || !NvGatedPlan(exe, f)) return false;
    undo.key = f.profileName; undo.had = st.Load(f.profileName, undo.prev);
    NvRestoreRecord r = undo.prev;
    if (!undo.had) { r = {}; r.profileName = f.profileName; r.exe = exe; RecordOld(io, prof, r, true); }
    else if (r.gate.origin == OldOrigin::NotRecorded) { NvRead g, o; io.Read(prof, kNvVrrGateId, g); io.Read(prof, kNvVrrAppOverrideId, o); r.gate = OldFrom(g); r.appOverride = OldFrom(o); }
    return st.Save(f.profileName, r);
}
inline bool NvElevUndo(NvBackupStore& st, const NvPreRecord& u) { return u.had ? st.Save(u.key, u.prev) : st.Remove(u.key); }
// the caller's side of the elevated apply, after the user's in-app OK (open: a fresh driver session, as NvGateMain; start:
// the injected process start, (op, exe) -> {started, Windows' last error, the step's exit code}). Record before; no start
// -> kElevDeclined (1223 = the UAC prompt was declined) or kElevStartFailed; undo the record unless a fresh read shows
// the elevated set is ours (the step never started, or stopped before or without keeping its write)
struct NvElevStart { bool started = false; unsigned long lastError = 0; int exitCode = 0; };
inline int NvElevRc(const NvElevStart& s) { return s.started ? s.exitCode : s.lastError == static_cast<unsigned long>(kElevDeclined) ? int(kElevDeclined) : int(kElevStartFailed); }
template <class Open, class Start> int NvElevApply(Open open, NvBackupStore& st, const std::wstring& exe, Start start)
{
    NvPreRecord undo;
    { auto io = open(); if (!io) return kElevNoDriver; if (!NvRecordGated(*io, st, exe, undo)) return kElevNotGated; }
    const NvElevStart s = start(NvElevOp::Apply, exe);
    const int rc = NvElevRc(s);
    bool ours = false;
    if (s.started) if (auto io = open()) ours = NvElevCheck(*io, NvElevOp::Apply, exe) == kElevOk;
    if (!ours) NvElevUndo(st, undo);
    return rc;
}
// records whose restore needs the elevated step (their gate was written); after it succeeded, NvElevDone marks the
// elevated set restored so the non-elevated RestoreNv puts back the rest and clears the record
inline std::vector<std::wstring> NvElevatedRestores(NvBackupStore& st)
{
    std::vector<std::wstring> exes; NvRestoreRecord r;
    for (const auto& k : st.Keys()) if (st.Load(k, r) && r.gate.origin != OldOrigin::NotRecorded) exes.push_back(r.exe);
    return exes;
}
inline bool NvElevDone(NvBackupStore& st, const std::wstring& exe)
{
    NvRestoreRecord r;
    for (const auto& k : st.Keys())
        if (st.Load(k, r) && IEq(r.exe, exe)) { r.gate = r.appOverride = { OldOrigin::NotRecorded, 0 }; return st.Save(k, r); }
    return false;
}
// the caller's side of the restore (setting off, uninstall): the elevated step through the same start for each record
// holding the gate, NvElevDone when it succeeded, then the non-elevated rest in a fresh session (RestoreNv keeps a record
// still holding the gate, so a declined step leaves only that one and PushMPC asks again next time; a vanished or no
// longer gated profile counts as done, so Windows never asks for nothing). Returns kElevOk or
// the first step's failure (NvElevText(rc, Restore) words it); restored: RestoreNv's result
template <class Open, class Start> int NvElevRestoreAll(Open open, NvBackupStore& st, Start start, std::vector<std::wstring>& kept, bool& restored)
{
    int rc = kElevOk;
    for (const auto& exe : NvElevatedRestores(st)) {
        const int r = NvElevRc(start(NvElevOp::Restore, exe));   // profile gone / no longer NVIDIA's: nothing to put back = done
        if (r == kElevOk || r == kElevNoProfile || r == kElevNotGated) NvElevDone(st, exe); else if (rc == kElevOk) rc = r;
    }
    auto io = open(); restored = io && RestoreNv(*io, st, kept);
    return rc;
}
// the step's result in plain words for the app (rc: the step's exit code, or kElevDeclined / kElevStartFailed from the start)
inline std::wstring NvElevText(int rc, NvElevOp op)
{
    const bool on = op == NvElevOp::Apply;
    switch (rc) {
    case kElevOk: return on ? L"G-SYNC is allowed for this player now. Restart the player to use it." : L"NVIDIA's settings for this player are back as they were.";
    case kElevDeclined: return on ? L"Nothing was changed: Windows' permission was not given." : L"NVIDIA's settings were not put back: Windows' permission was not given. PushMPC asks again next time.";
    case kElevNotGated: return on ? L"Nothing to change: NVIDIA's settings no longer block G-SYNC for this player." : L"Nothing to put back.";
    case kElevNoDriver: return L"The NVIDIA driver could not be reached. Nothing was changed.";
    case kElevNoProfile: return L"NVIDIA has no settings for this player. Nothing was changed.";
    case kElevRefused: case kElevSaveFailed: return L"The NVIDIA driver refused the change. Nothing was changed.";
    case kElevVerifyFailed: return L"The NVIDIA driver did not keep the change. Try again after a restart.";
    default: return L"The change could not be started. Nothing was changed.";
    }
}

// ------------------------------------------------------------------------------------------------ renderer video processor
// MPC Video Renderer's own D3D11 video processor pins the presentation to a fixed refresh: measured on a 4K 144 Hz
// monitor, Windows HDR on (12-07), the filter's Y410 with the renderer's processor on = fixed 144 Hz, off = VRR. PushMPC
// upscales and maps HDR itself, so the renderer's processor is switched off for the format the filter sends, for the
// session only, whenever VRR may engage for the session: the user did not pin fixed refresh and the display is not known
// to be unable (capable != No; covers is left out: it changes with the window while the switch is taken once).
// The answer names why not, so the log tells "not wanted" from "never asked".
enum class VpOff : uint8_t { Wanted, UserFixedRefresh, DisplayNoVrr };
inline VpOff RendererVpOff(bool userFixedRefresh, Tri capable) { return userFixedRefresh ? VpOff::UserFixedRefresh : capable == Tri::No ? VpOff::DisplayNoVrr : VpOff::Wanted; }
// the renderer's per-format switch for a subtype (its own mapping, DX11VideoProcessor.cpp "case CF_NV12: disableD3D11VP",
// identical at 0.10.9 and 0.11.2): NV12; P010 / P016; YUY2; every other format (Y410, Y416, RGB) -> Other.
// fourcc: the subtype GUID's first field
enum class VpSwitch : uint8_t { Nv12, P01x, Yuy2, Other };
inline constexpr uint32_t FourCc(const char (&s)[5]) { return uint32_t(uint8_t(s[0])) | uint32_t(uint8_t(s[1])) << 8 | uint32_t(uint8_t(s[2])) << 16 | uint32_t(uint8_t(s[3])) << 24; }
inline VpSwitch VpSwitchFor(uint32_t fourcc)
{
    struct Row { uint32_t cc; VpSwitch sw; };
    static constexpr Row kRows[] = { { FourCc("NV12"), VpSwitch::Nv12 }, { FourCc("P010"), VpSwitch::P01x }, { FourCc("P016"), VpSwitch::P01x }, { FourCc("YUY2"), VpSwitch::Yuy2 } };
    for (const Row& r : kRows) if (r.cc == fourcc) return r.sw;
    return VpSwitch::Other;
}

}  // namespace pm::vrr
