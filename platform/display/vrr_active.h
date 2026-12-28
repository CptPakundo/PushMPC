// Whether variable refresh is running, for Auto's cadence rule on the routes outside the Windows filter (vrr_query.h beside
// this file holds NVIDIA's, AMD's and Intel's own queries for Windows). Moved from routes/vapoursynth/src/vrr_probe.h (plan row e06). Linux / BSD: the kernel's DRM state, read through libdrm loaded at run
// time (no build or link dependency): the CRTC property "VRR_ENABLED" is what the compositor (Wayland, GBM such as
// Kodi on LibreELEC) or the X driver (amdgpu, modesetting) has switched on for an output. It is display-wide, like
// NVIDIA's "VRR running" flag, and it says what runs NOW (a compositor that enables VRR only for full screen sets it once
// the player is full screen). Not covered: drivers that do not expose the property (NVIDIA's proprietary X11 driver),
// X11 RandR has no standard VRR output property. Everything else (Windows, macOS, no DRM access): unknown.
//   LinuxVrrActive(fullscreen): pm::vrr::DecideLinux over these facts, NVIDIA's proprietary X11 driver's (NV-CONTROL
//   through libXNVCtrl.so.0, run-time load: NV_CTRL_DISPLAY_VRR_ENABLED 431 per enabled display target, NV_CTRL_VRR_ALLOWED
//   408 for the X screen, plus full screen: G-SYNC needs flipping) and the player's X11 window: 1 / 0 = VRR on / off for
//   the output showing the player (one active output: it), -1 = unknown (several outputs and no window position, as on
//   Wayland; a layout not known; no property; no DRM; Auto then assumes a fixed refresh, as before).
// VrrActive(fullscreen) on the other systems (fullscreen: 1 / 0 / -1 unknown; VRR on a fullscreen-only scope engages
// for a full-screen player only):
//   - Windows (MSVC builds): the DirectShow filter's facts (vrr_query.h ProbeVrr: NVAPI, AMD ADL, Intel IGCL) for the display of
//     the player's window (this process's largest visible window; else the primary display), the adapter's vendor picking
//     the driver, decided by pm::vrr::DecideWin (NVIDIA "VRR possible / running" + the VRR module's one program check, vrr::NvProgramScope:
//     scope values + G-SYNC override + NVIDIA's gate, own profile else global, as the DirectShow route; the monitor's
//     capability bits alone never count); the MinGW-built VLC plugin keeps -1;
//   - macOS: NSScreen.mainScreen minimumRefreshInterval < maximumRefreshInterval (macOS 12+: ProMotion or external
//     Adaptive-Sync), through the Objective-C runtime (dlsym, no link dependency), and a full-screen player: MacVrrActive.
// Not covered (-1, fixed refresh assumed): X11 RandR has no standard "VRR active" property (DRM covers amdgpu /
// modesetting).
#pragma once
#include "../../base/env.h"   // the one environment reader
#include <algorithm>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "../../logic/vrr/policy.h"    // pm::vrr::DecideDrm, DecideWin (pure): the one VRR decision on every route
#if defined(__linux__) || defined(__FreeBSD__)
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#elif defined(__APPLE__)
#include <dlfcn.h>
#include <unistd.h>
#elif defined(_WIN32)
#include "screen_look.h"
#if defined(_MSC_VER)
#include "vrr_query.h"   // ProbeVrr (the drivers' libraries, loaded at run time)
#endif
#endif

namespace pmvs {

// A scoped X error trap: Xlib's default handler ends the process, and a window that closes while it is read raises
// BadWindow. For the scope one handler (through the run-time XSetErrorHandler) records errors on our own connection and
// passes every other connection's errors to the handler installed before (the player's); failed() = XSync, then any
// error seen; the end syncs and puts the previous handler back (a handler someone else set meanwhile stays). One at a time.
struct XTrap {
    using Handler = int (*)(void*, void*);   // XErrorHandler: (Display*, XErrorEvent*)
    XTrap(void* d, Handler (*set)(Handler), int (*sync)(void*, int)) : lock_(Mutex()), set_(set), sync_(sync)
    { St().ours = d; St().hit = false; St().prev = set_(Handle); }
    ~XTrap() { sync_(St().ours, 0); const Handler was = set_(St().prev); if (was != Handle) set_(was); St().ours = nullptr; }
    bool failed() const { sync_(St().ours, 0); return St().hit; }
private:
    struct State { void* ours = nullptr; Handler prev = nullptr; bool hit = false; };
    static State& St() { static State s; return s; }
    static std::mutex& Mutex() { static std::mutex m; return m; }
    static int Handle(void* d, void* e) { if (d == St().ours) { St().hit = true; return 0; } return St().prev ? St().prev(d, e) : 0; }
    std::lock_guard<std::mutex> lock_;
    Handler (*set_)(Handler);
    int (*sync_)(void*, int);
};
// the DRM driver name of NVIDIA's own kernel driver, as drmGetVersion reports it (open-gpu-kernel-modules
// kernel-open/nvidia-drm/nvidia-drm-drv.c: `.name = "nvidia-drm"`): the DRM screens NV-CONTROL's facts speak for
constexpr const char* kNvDriver = "nvidia-drm";
// NV-CONTROL's facts: one per display target enabled on the X screen (a disconnected or stale target is no screen);
// vrr(id): 1 / 0, -1 = not answered (Unknown); off while the X screen does not allow VRR. No position (that needs a RandR /
// metamode read), so DecideLinux matches NV to a DRM screen of its driver only one to one
inline std::vector<pm::display::DisplayFacts> NvFacts(const std::vector<int>& enabled, bool allowed, const std::function<int(int)>& vrr)
{
    std::vector<pm::display::DisplayFacts> out;
    for (const int id : enabled) {
        pm::display::DisplayFacts f;
        f.session = "nv:" + std::to_string(id); f.driver = kNvDriver;
        const int v = vrr(id);
        f.vrrOn = v < 0 ? pm::display::Tri::Unknown : v && allowed ? pm::display::Tri::Yes : pm::display::Tri::No;
        out.push_back(f);
    }
    return out;
}

#if defined(__linux__) || defined(__FreeBSD__)
namespace vrrdetail {
// the leading members of libdrm's xf86drmMode.h structures (stable ABI since libdrm 2.4)
struct Res { int count_fbs; uint32_t* fbs; int count_crtcs; uint32_t* crtcs; int count_connectors; uint32_t* connectors; int count_encoders; uint32_t* encoders;
             uint32_t min_width, max_width, min_height, max_height; };
struct ObjProps { uint32_t count_props; uint32_t* props; uint64_t* prop_values; };
struct PropHead { uint32_t prop_id; uint32_t flags; char name[32]; };
struct CrtcHead { uint32_t crtc_id, buffer_id, x, y, width, height; int mode_valid; };
struct VersionHead { int major, minor, patchlevel, name_len; char* name; };   // xf86drm.h drmVersion (leading members)
constexpr uint32_t kObjectCrtc = 0xccccccccu;   // DRM_MODE_OBJECT_CRTC
}
// the DRM facts as the display model's facts: one per active CRTC of every card (session "card:crtc"), its scan-out
// position as the desktop rect (an X server's shared buffer; per-CRTC buffers read 0,0 and ScreenOf then calls the layout
// not known), VRR_ENABLED as vrrOn (Unknown: no such property) and the card's DRM driver name; empty: no libdrm / no card
inline std::vector<pm::display::DisplayFacts> DrmScreens()
{
    using namespace vrrdetail;
    std::vector<pm::display::DisplayFacts> out;
    void* lib = dlopen("libdrm.so.2", RTLD_LAZY | RTLD_LOCAL);
    if (!lib) return out;
    auto getRes = reinterpret_cast<Res* (*)(int)>(dlsym(lib, "drmModeGetResources"));
    auto freeRes = reinterpret_cast<void (*)(Res*)>(dlsym(lib, "drmModeFreeResources"));
    auto getCrtc = reinterpret_cast<CrtcHead* (*)(int, uint32_t)>(dlsym(lib, "drmModeGetCrtc"));
    auto freeCrtc = reinterpret_cast<void (*)(CrtcHead*)>(dlsym(lib, "drmModeFreeCrtc"));
    auto getProps = reinterpret_cast<ObjProps* (*)(int, uint32_t, uint32_t)>(dlsym(lib, "drmModeObjectGetProperties"));
    auto freeProps = reinterpret_cast<void (*)(ObjProps*)>(dlsym(lib, "drmModeFreeObjectProperties"));
    auto getProp = reinterpret_cast<PropHead* (*)(int, uint32_t)>(dlsym(lib, "drmModeGetProperty"));
    auto freeProp = reinterpret_cast<void (*)(PropHead*)>(dlsym(lib, "drmModeFreeProperty"));
    auto getVer = reinterpret_cast<VersionHead* (*)(int)>(dlsym(lib, "drmGetVersion"));
    auto freeVer = reinterpret_cast<void (*)(VersionHead*)>(dlsym(lib, "drmFreeVersion"));
    if (getRes && freeRes && getCrtc && freeCrtc && getProps && freeProps && getProp && freeProp && getVer && freeVer) {
        for (int card = 0; card < 16; ++card) {
            char path[32];
            std::snprintf(path, sizeof(path), "/dev/dri/card%d", card);
            const int fd = open(path, O_RDONLY | O_CLOEXEC);
            if (fd < 0) continue;
            std::string driver;
            if (VersionHead* v = getVer(fd)) { if (v->name && v->name_len > 0) driver.assign(v->name, size_t(v->name_len)); freeVer(v); }
            if (Res* res = getRes(fd)) {
                for (int i = 0; i < res->count_crtcs; ++i) {
                    CrtcHead* crtc = getCrtc(fd, res->crtcs[i]);
                    const bool active = crtc && crtc->mode_valid;
                    pm::display::DisplayFacts c;
                    if (active) c.desktop = { crtc->x, crtc->y, int64_t(crtc->x) + crtc->width, int64_t(crtc->y) + crtc->height };
                    if (crtc) freeCrtc(crtc);
                    if (!active) continue;
                    c.session = std::to_string(card) + ":" + std::to_string(res->crtcs[i]); c.driver = driver;
                    if (ObjProps* p = getProps(fd, res->crtcs[i], kObjectCrtc)) {
                        for (uint32_t j = 0; j < p->count_props; ++j) {
                            PropHead* h = getProp(fd, p->props[j]);
                            if (!h) continue;
                            if (std::strncmp(h->name, "VRR_ENABLED", sizeof(h->name)) == 0) c.vrrOn = p->prop_values[j] ? pm::display::Tri::Yes : pm::display::Tri::No;
                            freeProp(h);
                        }
                        freeProps(p);
                    }
                    out.push_back(c);
                }
                freeRes(res);
            }
            close(fd);
        }
    }
    dlclose(lib);
    return out;
}
// one X read: libX11 loaded at run time, a private connection, the read under XTrap; false: no X server, the read said
// no, or any X error during it (every X read of this module goes through here)
template <class Read> bool XRead(Read&& read)
{
    if (!pm_env("DISPLAY")) return false;
    void* x11 = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
    if (!x11) return false;
    auto openD = reinterpret_cast<void* (*)(const char*)>(dlsym(x11, "XOpenDisplay"));
    auto closeD = reinterpret_cast<int (*)(void*)>(dlsym(x11, "XCloseDisplay"));
    auto setH = reinterpret_cast<XTrap::Handler (*)(XTrap::Handler)>(dlsym(x11, "XSetErrorHandler"));
    auto sync = reinterpret_cast<int (*)(void*, int)>(dlsym(x11, "XSync"));
    bool ok = false;
    if (void* d = openD && closeD && setH && sync ? openD(nullptr) : nullptr) {
        { XTrap trap(d, setH, sync); ok = read(x11, d) && !trap.failed(); }
        closeD(d);
    }
    dlclose(x11);
    return ok;
}
// the player's window in X11 root coordinates: the largest EWMH client (_NET_CLIENT_LIST) whose _NET_WM_PID is this
// process (the plugin runs inside the player), as the Windows reader picks it; none: no X server (Wayland clients are
// not told where their window is), no such window, an X error during the walk (a window closed: not known)
inline std::optional<pm::display::Rect> PlayerWindowRect()
{
    std::optional<pm::display::Rect> best;
    const bool ok = XRead([&](void* x11, void* d) {
        using Dpy = void; using Xid = unsigned long;
        auto rootOf = reinterpret_cast<Xid (*)(Dpy*)>(dlsym(x11, "XDefaultRootWindow"));
        auto atom = reinterpret_cast<Xid (*)(Dpy*, const char*, int)>(dlsym(x11, "XInternAtom"));
        auto prop = reinterpret_cast<int (*)(Dpy*, Xid, Xid, long, long, int, Xid, Xid*, int*, unsigned long*, unsigned long*, unsigned char**)>(dlsym(x11, "XGetWindowProperty"));
        auto xfree = reinterpret_cast<int (*)(void*)>(dlsym(x11, "XFree"));
        auto geom = reinterpret_cast<int (*)(Dpy*, Xid, Xid*, int*, int*, unsigned*, unsigned*, unsigned*, unsigned*)>(dlsym(x11, "XGetGeometry"));
        auto toRoot = reinterpret_cast<int (*)(Dpy*, Xid, Xid, int, int, int*, int*, Xid*)>(dlsym(x11, "XTranslateCoordinates"));
        if (!rootOf || !atom || !prop || !xfree || !geom || !toRoot) return false;
        long long bestArea = 0;
        const Xid root = rootOf(d), list = atom(d, "_NET_CLIENT_LIST", 1), pidAtom = atom(d, "_NET_WM_PID", 1);
        constexpr Xid kAnyType = 0;
        // one property read: its items as longs (format 32), nullptr when absent
        auto read = [&](Xid w, Xid a, unsigned long& n) -> unsigned long* {
            Xid type = 0; int fmt = 0; unsigned long after = 0; unsigned char* data = nullptr; n = 0;
            if (!a || prop(d, w, a, 0, 4096, 0, kAnyType, &type, &fmt, &n, &after, &data) != 0 || !data) return nullptr;
            if (fmt != 32) { xfree(data); n = 0; return nullptr; }
            return reinterpret_cast<unsigned long*>(data);
        };
        unsigned long n = 0;
        if (unsigned long* wins = read(root, list, n)) {
            for (unsigned long i = 0; i < n; ++i) {
                unsigned long pn = 0;
                unsigned long* pid = read(wins[i], pidAtom, pn);
                const bool mine = pid && pn && long(pid[0]) == long(getpid());
                if (pid) xfree(pid);
                Xid r = 0, child = 0; int x = 0, y = 0, rx = 0, ry = 0; unsigned w = 0, h = 0, b = 0, depth = 0;
                if (!mine || !geom(d, wins[i], &r, &x, &y, &w, &h, &b, &depth) || !toRoot(d, wins[i], root, 0, 0, &rx, &ry, &child)) continue;
                if ((long long)w * h > bestArea) { bestArea = (long long)w * h; best = pm::display::Rect{ rx, ry, int64_t(rx) + w, int64_t(ry) + h }; }
            }
            xfree(wins);
        }
        return true;
    });
    return ok ? best : std::nullopt;
}
// NVIDIA's proprietary X11 driver (NV-CONTROL; libXNVCtrl's API as in nvidia-settings' NVCtrlLib.h): NvFacts over the
// display targets enabled on the default X screen (nvidia-settings src/libXNVCtrl/NVCtrl.h:4736-4748:
// NV_CTRL_BINARY_DATA_DISPLAYS_ENABLED_ON_XSCREEN 17, a CARD32 count then CARD32 ids; NVCtrl.c allocates it with Xmalloc)
inline std::vector<pm::display::DisplayFacts> NvScreens()
{
    std::vector<pm::display::DisplayFacts> out;
    void* nvc = dlopen("libXNVCtrl.so.0", RTLD_LAZY | RTLD_LOCAL);
    if (!nvc) return out;
    const bool ok = XRead([&](void* x11, void* d) {
        auto defScreen = reinterpret_cast<int (*)(void*)>(dlsym(x11, "XDefaultScreen"));
        auto xfree = reinterpret_cast<int (*)(void*)>(dlsym(x11, "XFree"));
        auto queryExt = reinterpret_cast<int (*)(void*, int*, int*)>(dlsym(nvc, "XNVCTRLQueryExtension"));
        auto queryAttr = reinterpret_cast<int (*)(void*, int, unsigned, unsigned, int*)>(dlsym(nvc, "XNVCTRLQueryAttribute"));
        auto queryTarget = reinterpret_cast<int (*)(void*, int, int, unsigned, unsigned, int*)>(dlsym(nvc, "XNVCTRLQueryTargetAttribute"));
        auto queryBinary = reinterpret_cast<int (*)(void*, int, int, unsigned, unsigned, unsigned char**, int*)>(dlsym(nvc, "XNVCTRLQueryTargetBinaryData"));
        int ev = 0, er = 0;
        if (!defScreen || !xfree || !queryExt || !queryAttr || !queryTarget || !queryBinary || !queryExt(d, &ev, &er)) return false;
        constexpr unsigned kVrrAllowed = 408, kDisplayVrrEnabled = 431, kDisplaysEnabledOnXScreen = 17;   // NVCtrl.h:3280, 3566, 4748
        constexpr int kTargetXScreen = 0, kTargetDisplay = 8;   // NV_CTRL_TARGET_TYPE_X_SCREEN, _DISPLAY
        const int screen = defScreen(d);
        int allowed = 1;
        queryAttr(d, screen, 0, kVrrAllowed, &allowed);   // not answered: allowed, as before
        unsigned char* data = nullptr; int len = 0;
        if (!queryBinary(d, kTargetXScreen, screen, 0, kDisplaysEnabledOnXScreen, &data, &len) || !data) return false;
        const int* ints = reinterpret_cast<const int*>(data);
        const int count = len >= int(sizeof(int)) ? std::min(ints[0], len / int(sizeof(int)) - 1) : 0;
        const std::vector<int> enabled(ints + 1, ints + 1 + std::max(count, 0));
        xfree(data);
        out = NvFacts(enabled, allowed != 0, [&](int id) { int v = 0; return queryTarget(d, kTargetDisplay, id, 0, kDisplayVrrEnabled, &v) ? (v ? 1 : 0) : -1; });
        return true;
    });
    dlclose(nvc);
    if (!ok) out.clear();
    return out;
}
#else
inline std::vector<pm::display::DisplayFacts> DrmScreens() { return {}; }      // no DRM here: unknown
inline std::vector<pm::display::DisplayFacts> NvScreens() { return {}; }
inline std::optional<pm::display::Rect> PlayerWindowRect() { return std::nullopt; }
#endif
// the X server's screens (RandR: one per CRTC that shows a mode) with their place and rate. Two at one place show the same pictures: the first
// is taken as the one the desktop keeps step with
#if defined(__linux__) || defined(__FreeBSD__)
inline std::vector<pm::display::DisplayFacts> RandrScreens()
{
    std::vector<pm::display::DisplayFacts> out;
    void* xrr = dlopen("libXrandr.so.2", RTLD_LAZY | RTLD_LOCAL);
    if (!xrr) return out;
    using Xid = unsigned long;   // the few Xlib / Xrandr declarations used, so no X11 headers are needed at build time
    struct Mode { Xid id; unsigned width, height; unsigned long dotClock; unsigned hSyncStart, hSyncEnd, hTotal, hSkew, vSyncStart, vSyncEnd, vTotal; char* name; unsigned nameLength; unsigned long modeFlags; };
    struct Res { unsigned long timestamp, configTimestamp; int ncrtc; Xid* crtcs; int noutput; Xid* outputs; int nmode; Mode* modes; };
    struct CrtcHead { unsigned long timestamp; int x, y; unsigned width, height; Xid mode; };
    constexpr unsigned long kInterlace = 0x10, kDoubleScan = 0x20;   // RR_Interlace, RR_DoubleScan
    (void)XRead([&](void* x11, void* d) {
        auto rootOf = reinterpret_cast<Xid (*)(void*)>(dlsym(x11, "XDefaultRootWindow"));
        auto getRes = reinterpret_cast<Res* (*)(void*, Xid)>(dlsym(xrr, "XRRGetScreenResourcesCurrent"));
        auto freeRes = reinterpret_cast<void (*)(Res*)>(dlsym(xrr, "XRRFreeScreenResources"));
        auto getCrtc = reinterpret_cast<CrtcHead* (*)(void*, Res*, Xid)>(dlsym(xrr, "XRRGetCrtcInfo"));
        auto freeCrtc = reinterpret_cast<void (*)(CrtcHead*)>(dlsym(xrr, "XRRFreeCrtcInfo"));
        if (!rootOf || !getRes || !freeRes || !getCrtc || !freeCrtc) return false;
        Res* r = getRes(d, rootOf(d));
        for (int c = 0; r && c < r->ncrtc; ++c) {
            CrtcHead* ci = getCrtc(d, r, r->crtcs[c]);
            for (int m = 0; ci && ci->mode && m < r->nmode; ++m) {
                const Mode& mi = r->modes[m];
                if (mi.id != ci->mode || !mi.hTotal || !mi.vTotal) continue;
                pm::display::DisplayFacts f;
                f.session = "crtc:" + std::to_string(r->crtcs[c]);
                f.desktop = { ci->x, ci->y, int64_t(ci->x) + ci->width, int64_t(ci->y) + ci->height };
                f.refresh = { uint32_t(mi.modeFlags & kDoubleScan ? mi.dotClock / 2 : mi.dotClock), mi.hTotal * mi.vTotal };
                if (mi.modeFlags & kInterlace) f.refresh.den /= 2;
                f.mirrorGroup = std::to_string(ci->x) + "," + std::to_string(ci->y) + "," + std::to_string(ci->width) + "x" + std::to_string(ci->height);
                f.syncSource = std::none_of(out.begin(), out.end(), [&](const auto& o) { return o.mirrorGroup == f.mirrorGroup; });
                out.push_back(f);
            }
            if (ci) freeCrtc(ci);
        }
        if (r) freeRes(r);
        return true;
    });
    dlclose(xrr);
    return out;
}
#endif
// the questions of the Linux answer (a test gives its own facts)
struct LinuxVrrIo {
    std::function<std::vector<pm::display::DisplayFacts>()> screens = DrmScreens, nv = NvScreens;
    std::function<std::optional<pm::display::Rect>()> window = PlayerWindowRect;
};
// 1 / 0 / -1 for the screen showing the player's window: the DRM and NV-CONTROL facts through pm::vrr::DecideLinux
inline int LinuxVrrActive(int fullscreen, const LinuxVrrIo& io = {})
{
    const std::optional<pm::display::Rect> win = io.window();
    return pm::vrr::ToInt(pm::vrr::DecideLinux(io.screens(), io.nv(), win, fullscreen).active);
}
// macOS's answer from the screen's refresh intervals in seconds (0: not told) and the host's full screen state
inline int MacVrrActive(int fullscreen, double minInterval, double maxInterval)
{
    if (!(minInterval > 0) || !(maxInterval > 0)) return -1;
    return pm::vrr::ToInt(pm::vrr::DecideMac(minInterval < maxInterval * 0.99, pm::vrr::FromInt(fullscreen)).active);
}
#if defined(__linux__) || defined(__FreeBSD__)
inline int VrrActive(int fullscreen) { return LinuxVrrActive(fullscreen); }
#elif defined(__APPLE__)
// NSScreen.mainScreen (the one with the player's active window) through the Objective-C runtime (AppKit is loaded in the players)
struct MacScreen {
    using Id = void*;
    using Sel = void*;
    void* send = dlsym(RTLD_DEFAULT, "objc_msgSend");
    Id (*getClass)(const char*) = reinterpret_cast<Id (*)(const char*)>(dlsym(RTLD_DEFAULT, "objc_getClass"));
    Sel (*selName)(const char*) = reinterpret_cast<Sel (*)(const char*)>(dlsym(RTLD_DEFAULT, "sel_registerName"));
    Id screen = nullptr;
    MacScreen() { if (send && getClass && selName) if (const Id cls = getClass("NSScreen")) screen = Ask<Id>(cls, "mainScreen"); }
    template <class R, class... A> R Ask(Id on, const char* what, A... a) const { return reinterpret_cast<R (*)(Id, Sel, A...)>(send)(on, selName(what), a...); }
    bool Has(const char* what) const { return screen && Ask<signed char>(screen, "respondsToSelector:", selName(what)); }
};
inline int VrrActive(int fullscreen)   // from the screen's minimum / maximum refresh interval
{
    const MacScreen s;
    if (!s.Has("minimumRefreshInterval") || !s.Has("maximumRefreshInterval")) return -1;
    return MacVrrActive(fullscreen, s.Ask<double>(s.screen, "minimumRefreshInterval"), s.Ask<double>(s.screen, "maximumRefreshInterval"));
}
#elif defined(_WIN32)
// the player's window: the largest visible top-level window of this process (the plugin runs inside the player)
inline HWND ProcessPlayerWindow()
{
    std::vector<pm::vrr::WinCandidate> c;
    EnumWindows([](HWND h, LPARAM l) -> BOOL {
        DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
        if (pid != GetCurrentProcessId()) return TRUE;
        RECT r{}; const bool rect = GetWindowRect(h, &r) != 0;
        pm::vrr::WinCandidate w; w.h = reinterpret_cast<uintptr_t>(h); w.visible = IsWindowVisible(h) != 0; w.minimized = IsIconic(h) != 0;
        w.area = rect ? (long long)(r.right - r.left) * (r.bottom - r.top) : 0;
        reinterpret_cast<std::vector<pm::vrr::WinCandidate>*>(l)->push_back(w);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&c));
    return reinterpret_cast<HWND>(pm::vrr::PickPlayerWindow(c));
}
#if defined(_MSC_VER)
// the display of the player's window (else the primary one, said so): NVAPI's profile scope and "VRR possible / running"
// for that display, AMD FreeSync or Intel Adaptive Sync, by the adapter's vendor; decided by pm::vrr (capability alone never counts)
inline int VrrActive(int fullscreen)
{
    const HWND wnd = ProcessPlayerWindow();
    MONITORINFOEXW mi{}; mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(wnd ? MonitorFromWindow(wnd, MONITOR_DEFAULTTONEAREST) : MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY), &mi)) return -1;
    const pm::vrr::WinProbeFacts f = pm::ProbeVrr(wnd, mi, pm::vrr::NvidiaFirst(pm::DisplayVendor(mi)));
    return pm::vrr::ToInt(pm::vrr::DecideWin(f, pm::vrr::PortableFullscreen(fullscreen, pm::WindowFullscreen(wnd, mi))).active);
}
#else
inline int VrrActive(int) { return -1; }
#endif
#else
inline int VrrActive(int) { return -1; }
#endif

// The refresh rate of the screen this process's window is on, for a host that is not told it. 0: no window of ours (a command line tool, a player
// that embeds us in another process, a Wayland client), or a screen whose rate nobody tells: the caller says so and takes what it has
inline double WindowHz()
{
#if defined(_WIN32)
    const HWND wnd = ProcessPlayerWindow();
    const pm::Display d = wnd ? pm::LookAtScreen(wnd).d : pm::Display{};
    return d.refreshRead ? d.refreshHz : 0.0;
#elif defined(__linux__) || defined(__FreeBSD__)
    return pm::display::RateAt(PlayerWindowRect(), RandrScreens());
#elif defined(__APPLE__)
    const MacScreen s;
    const auto modeOf = reinterpret_cast<void* (*)(uint32_t)>(dlsym(RTLD_DEFAULT, "CGDisplayCopyDisplayMode"));
    const auto rateOf = reinterpret_cast<double (*)(void*)>(dlsym(RTLD_DEFAULT, "CGDisplayModeGetRefreshRate"));
    const auto release = reinterpret_cast<void (*)(void*)>(dlsym(RTLD_DEFAULT, "CGDisplayModeRelease"));
    void* const text = s.screen ? s.getClass("NSString") : nullptr;
    if (!text || !modeOf || !rateOf || !release) return 0.0;
    void* const facts = s.Ask<void*>(s.screen, "deviceDescription");
    void* const id = facts ? s.Ask<void*>(facts, "objectForKey:", s.Ask<void*>(text, "stringWithUTF8String:", "NSScreenNumber")) : nullptr;
    void* const mode = id ? modeOf(s.Ask<uint32_t>(id, "unsignedIntValue")) : nullptr;
    const double hz = mode ? rateOf(mode) : 0.0;
    if (mode) release(mode);
    return hz;   // 0 on some built-in panels
#else
    return 0.0;
#endif
}

// the other end of a socket is a Wayland compositor's: path: its address, named: WAYLAND_DISPLAY (a name or a whole path; empty: the default)
inline bool WaylandSocket(std::string_view path, std::string_view named)
{
    const auto last = [](std::string_view p) { return p.substr(p.rfind('/') + 1); };
    return !path.empty() && (last(path) == (named.empty() ? std::string_view("wayland-0") : last(named)) || last(path).starts_with("wayland-"));
}
// Does this process show a window? A player does; what writes a file (mpv's --o, FFmpeg's command line) does not. Known on Windows (a visible window of its own), X11 (a window the
// window manager lists as ours), the Mac (one of ours on the screen) and Wayland, where nobody can look up a client's windows, but its line to the compositor is a socket of this
// process. NOT seen, so taken for one that writes: a player on a bare console (DRM), one that draws into another program's window, one whose only window is minimised on the Mac
inline bool HasWindow()
{
#if defined(_WIN32)
    return ProcessPlayerWindow() != nullptr;
#elif defined(__linux__) || defined(__FreeBSD__)
    if (PlayerWindowRect()) return true;
    const char* const named = pm_env("WAYLAND_DISPLAY"); constexpr long kMost = 1024;   // a player has a few dozen files open
    for (int fd = 0; fd < std::min(sysconf(_SC_OPEN_MAX), kMost); ++fd) {
        sockaddr_un a{}; socklen_t n = sizeof(a);
        if (getpeername(fd, reinterpret_cast<sockaddr*>(&a), &n) == 0 && a.sun_family == AF_UNIX && WaylandSocket({ a.sun_path, strnlen(a.sun_path, sizeof(a.sun_path)) }, named ? named : "")) return true;
    }
    return false;
#elif defined(__APPLE__)
    // the window server's own list, which any thread may ask: the windows on the screen now, each with its owner
    const MacScreen s; const auto listOf = reinterpret_cast<void* (*)(uint32_t, uint32_t)>(dlsym(RTLD_DEFAULT, "CGWindowListCopyWindowInfo")); const auto release = reinterpret_cast<void (*)(const void*)>(dlsym(RTLD_DEFAULT, "CFRelease"));
    void* const text = s.send && s.getClass && s.selName ? s.getClass("NSString") : nullptr; constexpr uint32_t kOnScreen = 1;
    void* const all = text && listOf && release ? listOf(kOnScreen, 0) : nullptr;
    if (!all) return false;
    bool ours = false; void* const owner = s.Ask<void*>(text, "stringWithUTF8String:", "kCGWindowOwnerPID");
    for (unsigned long i = 0, n = s.Ask<unsigned long>(all, "count"); i < n && !ours; ++i) if (void* const pid = s.Ask<void*>(s.Ask<void*>(all, "objectAtIndex:", i), "objectForKey:", owner)) ours = s.Ask<int>(pid, "intValue") == getpid();
    release(all);
    return ours;
#else
    return false;
#endif
}

} // namespace pmvs
