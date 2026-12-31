// platform/display/drm_screens.h - what the kernel's DRM says of the screens (Linux, BSD), read through libdrm loaded at run time (no build or link
// dependency). Reading needs no right a player has not: nothing is set, and no mode is probed.
//   DrmScreens      one per active CRTC, for the "which screen, does it follow the pictures" rules (logic/display/identity.h, logic/vrr/policy.h)
//   DrmConnectors   one per connected screen, for a player that switches HDR on by itself (Kodi without a desktop): can this screen, is it on now
//   DrmHdrOn        the last of these alone, for asking while a film plays
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>
#include "../../logic/display/identity.h"
#if defined(__linux__) || defined(__FreeBSD__)
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/utsname.h>
#include <unistd.h>
#endif

namespace pmvs {

// a connected screen: hdr.hdrCapable Yes = the driver sets everything at once (atomic), the connector takes HDR metadata and the screen's EDID takes HDR10's; Unknown = one of
// these could not be read. why: what is missing, in words. driver: with its version. on: the kernel has HDR metadata set for it now
struct DrmAt { int card = -1; uint32_t connector = 0; explicit operator bool() const { return card >= 0; } };   // where the kernel has it, in this session
struct DrmConnector { pm::display::DisplayFacts facts; DrmAt at; uint64_t edidHash = 0; std::string why; };
// the facts as they were read (Unknown: not read), judged
inline void JudgeHdr(DrmConnector& c, pm::display::Tri atomic, bool takesMetadata, const pm::hdr::EdidCaps& edid)
{
    using pm::display::Tri;
    c.facts.edid = edid.id; c.facts.edidValid = edid.valid; c.facts.edidPeak = edid.maxNits; c.edidHash = edid.hash;
    const bool screen = edid.staticBlock && edid.eotfPq && edid.staticType1;
    c.why = atomic == Tri::Unknown ? "the graphics driver could not be asked" : atomic == Tri::No || !takesMetadata ? "the graphics driver has no HDR for this screen"
        : !edid.valid || edid.badChecksums ? "what the screen can do could not be read" : !screen ? "the screen takes no HDR10" : "";
    c.facts.hdrCapable = c.why.empty() ? Tri::Yes : atomic == Tri::Unknown || (atomic == Tri::Yes && takesMetadata && (!edid.valid || edid.badChecksums)) ? Tri::Unknown : Tri::No;
}

#if defined(__linux__) || defined(__FreeBSD__)
namespace drm {
// the leading members of libdrm's xf86drmMode.h structures (stable ABI since libdrm 2.4)
struct Res { int count_fbs; uint32_t* fbs; int count_crtcs; uint32_t* crtcs; int count_connectors; uint32_t* connectors; int count_encoders; uint32_t* encoders;
             uint32_t min_width, max_width, min_height, max_height; };
struct ObjProps { uint32_t count_props; uint32_t* props; uint64_t* prop_values; };
struct PropHead { uint32_t prop_id; uint32_t flags; char name[32]; };
struct CrtcHead { uint32_t crtc_id, buffer_id, x, y, width, height; int mode_valid; };
struct Connector { uint32_t connector_id, encoder_id, connector_type, connector_type_id; int connection; uint32_t mmWidth, mmHeight; int subpixel; int count_modes; void* modes;
                   int count_props; uint32_t* props; uint64_t* prop_values; int count_encoders; uint32_t* encoders; };
struct Blob { uint32_t id, length; void* data; };
struct VersionHead { int major, minor, patchlevel, name_len; char* name; };   // xf86drm.h drmVersion (leading members)
constexpr uint32_t kObjectCrtc = 0xccccccccu;   // DRM_MODE_OBJECT_CRTC
constexpr uint64_t kCapAtomic = 3;              // DRM_CLIENT_CAP_ATOMIC
constexpr int kConnected = 1, kCards = 16;      // DRM_MODE_CONNECTED; the cards looked at

struct Lib {
    void* lib = dlopen("libdrm.so.2", RTLD_LAZY | RTLD_LOCAL);
    template <class F> F Get(const char* name) const { return lib ? reinterpret_cast<F>(dlsym(lib, name)) : nullptr; }
    Res* (*getRes)(int) = Get<Res* (*)(int)>("drmModeGetResources");
    void (*freeRes)(Res*) = Get<void (*)(Res*)>("drmModeFreeResources");
    CrtcHead* (*getCrtc)(int, uint32_t) = Get<CrtcHead* (*)(int, uint32_t)>("drmModeGetCrtc");
    void (*freeCrtc)(CrtcHead*) = Get<void (*)(CrtcHead*)>("drmModeFreeCrtc");
    ObjProps* (*getProps)(int, uint32_t, uint32_t) = Get<ObjProps* (*)(int, uint32_t, uint32_t)>("drmModeObjectGetProperties");
    void (*freeProps)(ObjProps*) = Get<void (*)(ObjProps*)>("drmModeFreeObjectProperties");
    PropHead* (*getProp)(int, uint32_t) = Get<PropHead* (*)(int, uint32_t)>("drmModeGetProperty");
    void (*freeProp)(PropHead*) = Get<void (*)(PropHead*)>("drmModeFreeProperty");
    VersionHead* (*getVer)(int) = Get<VersionHead* (*)(int)>("drmGetVersion");
    void (*freeVer)(VersionHead*) = Get<void (*)(VersionHead*)>("drmFreeVersion");
    // the connectors: "current" never makes the driver ask the screen again
    Connector* (*getConn)(int, uint32_t) = Get<Connector* (*)(int, uint32_t)>("drmModeGetConnectorCurrent");
    void (*freeConn)(Connector*) = Get<void (*)(Connector*)>("drmModeFreeConnector");
    Blob* (*getBlob)(int, uint32_t) = Get<Blob* (*)(int, uint32_t)>("drmModeGetPropertyBlob");
    void (*freeBlob)(Blob*) = Get<void (*)(Blob*)>("drmModeFreePropertyBlob");
    int (*setCap)(int, uint64_t, uint64_t) = Get<int (*)(int, uint64_t, uint64_t)>("drmSetClientCap");
    Lib() = default;
    Lib(const Lib&) = delete;
    Lib& operator=(const Lib&) = delete;
    ~Lib() { if (lib) dlclose(lib); }
    bool screens() const { return getRes && freeRes && getCrtc && freeCrtc && getProps && freeProps && getProp && freeProp && getVer && freeVer; }
    bool connectors() const { return screens() && getConn && freeConn && getBlob && freeBlob && setCap; }
    // f(property's name, its value)
    template <class F> void Each(int fd, uint32_t n, const uint32_t* props, const uint64_t* values, F&& f) const
    {
        for (uint32_t i = 0; i < n; ++i) if (PropHead* h = getProp(fd, props[i])) { f(std::string_view(h->name, strnlen(h->name, sizeof(h->name))), values[i]); freeProp(h); }
    }
};
// f(the open card, its number, its driver's name, its parts)
template <class F> void EachCard(const Lib& d, F&& f)
{
    for (int card = 0; card < kCards; ++card) {
        char path[32];
        std::snprintf(path, sizeof(path), "/dev/dri/card%d", card);
        const int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        std::string driver;
        if (VersionHead* v = d.getVer(fd)) { if (v->name && v->name_len > 0) driver.assign(v->name, size_t(v->name_len)); d.freeVer(v); }
        if (Res* res = d.getRes(fd)) { f(fd, card, driver, *res); d.freeRes(res); }
        close(fd);
    }
}
// a driver outside the kernel's own tree says its version (NVIDIA's); one inside it has the kernel's
inline std::string VersionOf(std::string driver)
{
    std::string module = driver; for (char& c : module) if (c == '-') c = '_';
    char line[64] = {};
    if (FILE* f = std::fopen(("/sys/module/" + module + "/version").c_str(), "r")) { if (!std::fgets(line, sizeof(line), f)) line[0] = 0; std::fclose(f); }
    line[std::strcspn(line, "\n")] = 0;
    utsname u{};
    return driver + " " + (line[0] ? line : uname(&u) == 0 ? u.release : "?");
}
}  // namespace drm

// the DRM facts as the display model's facts: one per active CRTC of every card (session "card:crtc"), its scan-out
// position as the desktop rect (an X server's shared buffer; per-CRTC buffers read 0,0 and ScreenOf then calls the layout
// not known), VRR_ENABLED as vrrOn (Unknown: no such property) and the card's DRM driver name; empty: no libdrm / no card
inline std::vector<pm::display::DisplayFacts> DrmScreens()
{
    std::vector<pm::display::DisplayFacts> out;
    const drm::Lib d;
    if (!d.screens()) return out;
    drm::EachCard(d, [&](int fd, int card, const std::string& driver, const drm::Res& res) {
        for (int i = 0; i < res.count_crtcs; ++i) {
            drm::CrtcHead* crtc = d.getCrtc(fd, res.crtcs[i]);
            const bool active = crtc && crtc->mode_valid;
            pm::display::DisplayFacts c;
            if (active) c.desktop = { crtc->x, crtc->y, int64_t(crtc->x) + crtc->width, int64_t(crtc->y) + crtc->height };
            if (crtc) d.freeCrtc(crtc);
            if (!active) continue;
            c.session = std::to_string(card) + ":" + std::to_string(res.crtcs[i]); c.driver = driver;
            if (drm::ObjProps* p = d.getProps(fd, res.crtcs[i], drm::kObjectCrtc)) {
                d.Each(fd, p->count_props, p->props, p->prop_values, [&](std::string_view name, uint64_t v) { if (name == "VRR_ENABLED") c.vrrOn = v ? pm::display::Tri::Yes : pm::display::Tri::No; });
                d.freeProps(p);
            }
            out.push_back(c);
        }
    });
    return out;
}
// every connected screen that has an encoder, as Kodi looks for its own (xbmc/windowing/gbm/drm/DRMUtils.cpp FindConnector)
inline std::vector<DrmConnector> DrmConnectors()
{
    std::vector<DrmConnector> out;
    const drm::Lib d;
    if (!d.connectors()) return out;
    drm::EachCard(d, [&](int fd, int card, const std::string& driver, const drm::Res& res) {
        const pm::display::Tri atomic = d.setCap(fd, drm::kCapAtomic, 1) == 0 ? pm::display::Tri::Yes : pm::display::Tri::No;   // of this handle alone
        for (int i = 0; i < res.count_connectors; ++i) {
            drm::Connector* k = d.getConn(fd, res.connectors[i]);
            if (!k) continue;
            if (k->connection == drm::kConnected && k->encoder_id) {
                DrmConnector c; bool takes = false; pm::hdr::EdidCaps edid;
                d.Each(fd, uint32_t(k->count_props), k->props, k->prop_values, [&](std::string_view name, uint64_t v) {
                    if (name == "HDR_OUTPUT_METADATA") { takes = true; c.facts.hdrOn = v != 0; }
                    if (name == "EDID" && v) if (drm::Blob* b = d.getBlob(fd, uint32_t(v))) { edid = pm::hdr::ParseEdid(static_cast<const uint8_t*>(b->data), b->length); d.freeBlob(b); }
                });
                c.at = { card, k->connector_id }; c.facts.session = std::to_string(card) + ":" + std::to_string(k->connector_id);
                c.facts.attachment = std::to_string(card) + "-" + std::to_string(k->connector_type) + "-" + std::to_string(k->connector_type_id);
                c.facts.driver = drm::VersionOf(driver);
                JudgeHdr(c, atomic, takes, edid);
                out.push_back(std::move(c));
            }
            d.freeConn(k);
        }
    });
    return out;
}
// HDR metadata is set for this connector now: 1 / 0; -1: not answered
inline int DrmHdrOn(const DrmAt& at)
{
    int on = -1; char path[32];
    static const drm::Lib d;   // asked while a film plays
    std::snprintf(path, sizeof(path), "/dev/dri/card%d", at.card);
    const int fd = at && d.connectors() ? open(path, O_RDONLY | O_CLOEXEC) : -1;
    if (fd < 0) return -1;
    if (drm::Connector* k = d.getConn(fd, at.connector)) {
        d.Each(fd, uint32_t(k->count_props), k->props, k->prop_values, [&](std::string_view name, uint64_t v) { if (name == "HDR_OUTPUT_METADATA") on = v != 0; });
        d.freeConn(k);
    }
    close(fd);
    return on;
}
#else   // no DRM here: unknown
inline std::vector<pm::display::DisplayFacts> DrmScreens() { return {}; }
inline std::vector<DrmConnector> DrmConnectors() { return {}; }
inline int DrmHdrOn(const DrmAt&) { return -1; }
#endif

}  // namespace pmvs
