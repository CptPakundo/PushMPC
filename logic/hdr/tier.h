// hdr_tier.h: the display's HDR tiers from its EDID, and the per-display HDR route decision (HDR tier feature, build
// round R1). Pure code: no Windows, no NVAPI, no I/O. The hosts read the EDID bytes and the GPU caps and pass them in;
// the watcher (R2) and the NVIDIA adapter (R3) build on this. Detection keys on what the EDID and the caps report,
// never on model ids.
#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>

namespace pm::hdr {

// ---- EDID parse -------------------------------------------------------------------------------------------------
struct ScreenId {                  // screen identity from the EDID base block (bytes 8-17, the 18-byte descriptors)
    std::string maker;             // 3-letter PnP id
    std::string name;              // monitor name descriptor
    std::string serialText;        // serial string descriptor ("" = none)
    uint32_t serial = 0;           // binary serial (some screens report a fixed dummy value)
    uint16_t product = 0;          // product code: loose (one screen can report two codes), never required to match
};
struct EdidCaps {
    bool valid = false;            // base block header + checksum OK
    int blocks = 0;                // blocks parsed (base + extensions within the buffer)
    int declaredExt = 0;           // base byte 126, or the HF-EEODB count when present
    bool eeodb = false;            // HDMI Forum EDID extension override block seen
    int badChecksums = 0;          // extension blocks whose checksum failed (skipped)
    // CTA HDR static metadata block
    bool staticBlock = false;
    bool eotfSdr = false, eotfHdrGamma = false, eotfPq = false, eotfHlg = false, staticType1 = false;   // staticType1: it reads the HDR10 metadata
    double maxNits = 0, maxFallNits = 0, minNits = 0;   // 0 = not advertised
    // HDR10+ vendor-specific video data block (OUI 90-84-8B)
    bool hdr10plus = false;
    int hdr10plusAppVersion = -1, hdr10plusPeakIndex = -1, hdr10plusFullFramePeakIndex = -1;
    // Dolby Vision vendor-specific video data block (OUI 00-D0-46)
    bool dolbyVision = false;
    int dvVersion = -1;            // block version (0, 1, 2)
    int dvInterface = -1;          // version 2 only: low two bits of the third payload byte (edid-decode layout)
    bool dvStandard = false;       // it maps the film itself, from the film's own data in the signal (versions 0 and 1; version 2: interface 2, 3)
    bool dvLowLatency = false;     // it takes a picture the PC has mapped to its target below (version 1 when it says so; version 2 always)
    int dvTargetMinPq = -1, dvTargetMaxPq = -1;   // version 2 only (12-bit PQ codes)
    double dvTargetMaxNits = 0;    // version 2 only, from the PQ code
    // HDMI Forum VSDB (OUI C4-5D-D8): game-related flags
    bool hfVsdb = false, allm = false;   // ALLM: auto low-latency mode (game mode signalling)
    uint64_t hash = 0;             // FNV-1a 64 over the whole buffer (identity for the display record)
    ScreenId id;                   // maker, name, serials (for the calibration pin; not part of the watcher record's compare)
};

inline uint64_t Fnv1a64(const uint8_t* p, size_t n)
{
    uint64_t h = 14695981039346656037ull;
    for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}
// ST 2084 (PQ)
inline constexpr double kPqM1 = 2610.0 / 16384, kPqM2 = 2523.0 / 4096 * 128, kPqC1 = 3424.0 / 4096, kPqC2 = 2413.0 / 4096 * 32, kPqC3 = 2392.0 / 4096 * 32, kPqMost = 10000.0;
// a code (0..4095) to nits
inline double PqToNits(double code)
{
    const double e = std::pow(code / 4095.0, 1.0 / kPqM2);
    const double d = kPqC2 - kPqC3 * e;
    const double v = e - kPqC1 > 0 ? e - kPqC1 : 0;
    return d > 0 ? kPqMost * std::pow(v / d, 1.0 / kPqM1) : kPqMost;
}
// nits to the signal (0..1)
inline double PqOfNits(double nits)
{
    const double p = std::pow((nits > 0 ? nits : 0) / kPqMost, kPqM1);
    return std::pow((kPqC1 + kPqC2 * p) / (1 + kPqC3 * p), kPqM2);
}

namespace detail {
inline bool SumOk(const uint8_t* b) { unsigned s = 0; for (int i = 0; i < 128; ++i) s += b[i]; return (s & 0xff) == 0; }
inline uint32_t Oui(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16; }  // stored LSB first
// one CTA data block collection [p, end)
inline void CtaBlocks(const uint8_t* p, const uint8_t* end, EdidCaps& c)
{
    while (p < end) {
        const int tag = p[0] >> 5, len = p[0] & 31;
        const uint8_t* x = p + 1;
        if (x + len > end) break;                                   // block runs past the collection: stop
        if (tag == 3 && len >= 3) {                                 // vendor-specific data block
            const uint32_t oui = Oui(x);
            if (oui == 0xC45DD8) {                                  // HDMI Forum VSDB: OUI, version, TMDS, 2 flag bytes, then FRL/ALLM
                c.hfVsdb = true;
                if (len >= 8) c.allm = (x[7] & 0x02) != 0;
            }
        } else if (tag == 7 && len >= 1) {                          // extended tag
            const int ext = x[0];
            const uint8_t* y = x + 1; const int n = len - 1;
            if (ext == 6 && n >= 2) {                               // HDR static metadata
                c.staticBlock = true;
                c.eotfSdr = y[0] & 1; c.eotfHdrGamma = y[0] & 2; c.eotfPq = y[0] & 4; c.eotfHlg = y[0] & 8; c.staticType1 = y[1] & 1;
                if (n >= 3 && y[2]) c.maxNits = 50.0 * std::pow(2.0, y[2] / 32.0);
                if (n >= 4 && y[3]) c.maxFallNits = 50.0 * std::pow(2.0, y[3] / 32.0);
                if (n >= 5 && y[4] && c.maxNits > 0) c.minNits = c.maxNits * (y[4] / 255.0) * (y[4] / 255.0) / 100.0;
            } else if (ext == 1 && n >= 3) {                        // vendor-specific video data block
                const uint32_t oui = Oui(y);
                const uint8_t* v = y + 3; const int m = n - 3;
                if (oui == 0x90848B) {
                    c.hdr10plus = true;
                    if (m >= 1) { c.hdr10plusAppVersion = v[0] & 3; c.hdr10plusFullFramePeakIndex = (v[0] >> 2) & 3; c.hdr10plusPeakIndex = v[0] >> 4; }
                } else if (oui == 0x00D046) {
                    c.dolbyVision = true;
                    if (m >= 1) {
                        c.dvVersion = v[0] >> 5;
                        c.dvStandard = c.dvVersion < 2; c.dvLowLatency = c.dvVersion == 1 && m >= 4 && (v[3] & 1);
                        if (c.dvVersion == 2 && m >= 3) {
                            c.dvTargetMinPq = 20 * (v[1] >> 3);
                            c.dvTargetMaxPq = 2055 + 65 * (v[2] >> 3);
                            c.dvInterface = v[2] & 3; c.dvLowLatency = true; c.dvStandard = c.dvInterface >= 2;
                            c.dvTargetMaxNits = PqToNits(c.dvTargetMaxPq);
                        }
                    }
                }
            } else if (ext == 0x78 && n >= 1) {                     // HF-EEODB (only valid in the first extension)
                c.eeodb = true;
            }
        }
        p = x + len;
    }
}
}  // namespace detail

// Parses a whole EDID (base + extensions; HF-EEODB count honoured; never reads past `size`).
inline EdidCaps ParseEdid(const uint8_t* b, size_t size)
{
    EdidCaps c;
    if (!b || size < 128) return c;
    static const uint8_t hdr[8] = { 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0 };
    for (int i = 0; i < 8; ++i) if (b[i] != hdr[i]) return c;
    if (!detail::SumOk(b)) return c;
    c.valid = true; c.blocks = 1; c.hash = Fnv1a64(b, size);
    c.declaredExt = b[126];
    const unsigned m = unsigned(b[8]) << 8 | b[9];
    for (int sh : { 10, 5, 0 }) { const unsigned l = (m >> sh) & 31; if (l >= 1 && l <= 26) c.id.maker += char('A' + l - 1); }
    c.id.product = uint16_t(b[10] | b[11] << 8);
    c.id.serial = uint32_t(b[12]) | uint32_t(b[13]) << 8 | uint32_t(b[14]) << 16 | uint32_t(b[15]) << 24;
    for (int d = 54; d <= 108; d += 18) {                        // display descriptors: 0xFC name, 0xFF serial string
        if (b[d] || b[d + 1] || (b[d + 3] != 0xFC && b[d + 3] != 0xFF)) continue;
        std::string t;
        for (int i = 5; i < 18 && b[d + i] != 0x0A; ++i) t += char(b[d + i] >= 32 && b[d + i] < 127 ? b[d + i] : '?');
        while (!t.empty() && t.back() == ' ') t.pop_back();
        (b[d + 3] == 0xFC ? c.id.name : c.id.serialText) = t;
    }
    // HF-EEODB: first CTA extension, first data block, extended tag 0x78; its count overrides byte 126
    if (size >= 256 && b[128] == 0x02 && b[130] >= 7 && b[130] <= 127) {
        const uint8_t* p = b + 128 + 4;
        if ((p[0] >> 5) == 7 && (p[0] & 31) >= 2 && p[1] == 0x78) { c.eeodb = true; c.declaredExt = p[2]; }
    }
    const size_t avail = size / 128 - 1;
    const size_t count = size_t(c.declaredExt) < avail ? size_t(c.declaredExt) : avail;
    for (size_t e = 1; e <= count; ++e) {
        const uint8_t* x = b + e * 128;
        ++c.blocks;
        if (!detail::SumOk(x)) { ++c.badChecksums; continue; }
        if (x[0] != 0x02) continue;                                 // DisplayID and others: not parsed in R1
        const int dtd = x[2];
        if (dtd < 4 || dtd > 127) continue;                         // no data block collection (0) or bad offset
        detail::CtaBlocks(x + 4, x + dtd, c);
    }
    return c;
}

// ---- route decision ---------------------------------------------------------------------------------------------
enum class TitleTier { Sdr, Hlg, Hdr10, Hdr10Plus, DolbyVision };
// What a title is, from the picture's transfer and what comes beside it. An HLG or SDR picture stays that with Dolby Vision data beside it.
inline TitleTier TitleOf(bool pq, bool hlg, bool hdr10plus, bool dolbyVision)
{
    if (!pq) return hlg ? TitleTier::Hlg : TitleTier::Sdr;
    return dolbyVision ? TitleTier::DolbyVision : hdr10plus ? TitleTier::Hdr10Plus : TitleTier::Hdr10;
}
inline const char* TitleText(TitleTier t)
{
    return t == TitleTier::Sdr ? "SDR" : t == TitleTier::Hlg ? "HLG" : t == TitleTier::Hdr10 ? "HDR10" : t == TitleTier::Hdr10Plus ? "HDR10+" : "Dolby Vision";
}
enum class Os { Windows, MacOs, Linux };
enum class GpuVendor { Unknown, Nvidia, Amd, Intel };
enum class Connector { Unknown, Hdmi, DisplayPort, Internal };
enum class HdrOutputSetting { Auto, Hdr10Only };

// GPU-reported caps for this display (NVIDIA: NvAPI_Disp_GetHdrCapabilities V3)
struct GpuHdrCaps {
    bool known = false;
    bool hdr10plus = false, hdr10plusGaming = false, dolbyVision = false;
};

// What Windows says it sends to the screen (platform/display/wire_sent.h). Unknown: not asked, or this Windows can't say.
enum class Sent { Unknown, Sdr, Hdr10, Hdr10Plus, DolbyVision };
// From the numbers of its DisplayWireFormatHdrMetadata and DisplayWireFormatEotf
inline Sent SentOf(int metadata, int eotf)
{
    return metadata == 3 ? Sent::DolbyVision : metadata == 2 ? Sent::Hdr10Plus : metadata == 1 || (metadata == 0 && eotf == 1) ? Sent::Hdr10 : metadata == 0 && eotf == 0 ? Sent::Sdr : Sent::Unknown;
}

struct DisplayState {
    EdidCaps edid;
    Sent sent = Sent::Unknown;
    GpuHdrCaps caps;
    Connector connector = Connector::Unknown;
    bool windowsHdr = false;            // HDR / advanced colour on for this display
    bool idsAgree = true;               // active monitor device id, EDID hash and caps all describe the same display (rule b)
    bool gamingRefused = false;         // the last engage got RESOURCE_IN_USE (another app holds the override)
    bool postEngageMismatch = false;    // rule (g): after engaging, caps/EDID/present rate disagreed
};

struct Policy {
    Os os = Os::Windows;
    GpuVendor gpu = GpuVendor::Nvidia;
    HdrOutputSetting output = HdrOutputSetting::Auto;
    bool gamingSetting = true;          // "HDR10+ Gaming on TVs that support it": Auto (true) / Off
    bool gamingGatesPassed = false;     // gates G3-G8 passed: until then Gaming is never engaged (rows 3/6)
};

enum class Wire { SdrToneMap, Hdr10Static, Hdr10PlusGaming, DolbyVision };
enum class Mapper { Display, None, Source };    // who fits highlights besides the display's own curve; None = no mapping of ours; Source = the PC does
enum class Reason {
    HdrOff,              // row 8
    DolbyByWindows,      // row 2: Windows holds the screen in Dolby Vision (low latency)
    Hdr10OnlySetting,    // user setting
    NonWindows,          // rows 10/11
    NotNvidia,           // row 9
    DisplayPort,         // row 7
    GamingEngaged,       // rows 3/6
    GamingNotGated,      // rows 3/6 before the gates pass
    GamingSettingOff,
    GamingRefused,       // row 12
    CapsDisagree,        // row 12 (caps vs EDID vs id)
    NoGamingCaps,        // rows 4/5
    NoHdr10PlusDisplay,  // rows 1/2
    NotHdrTitle,         // SDR / HLG title: unchanged by the tier feature, never Gaming (rule f: only while playing HDR)
};

// Dolby Vision and the screen, for the status words
enum class DolbyOut {
    NotAsked,        // the screen has no Dolby Vision, or it's no Dolby Vision title, or Windows doesn't say what it sends
    ByWindows,       // Windows sends it, whatever plays
    Hdr10Instead,    // a Dolby Vision title, a screen that could: Windows sends something else now
    StandardOnly,    // a Dolby Vision title, but the screen wants the film's data in the signal, and Windows has no such way
};

struct Route {
    Wire wire = Wire::Hdr10Static;
    bool dvPlayerLed = false;          // DV title: RPU kept, the renderer reshapes, HDR10 static on the wire
    DolbyOut dolby = DolbyOut::NotAsked;
    bool hdr10plusKeptForRenderer = false;  // HDR10+ title on a non-Gaming wire: data kept for the renderer's own mapping
    bool hdr10plusSentAsHdr10 = false; // HDR10+ title, display has the HDR10+ video block, but film data cannot go out
    Mapper mapper = Mapper::Display;   // provisional until G7: None while Gaming is engaged (rule d)
    Reason reason = Reason::NoHdr10PlusDisplay;
};

// The per-display decision (design section 1; precedence top to bottom):
//   HDR off -> SDR tone map (row 8); Windows sends Dolby Vision (row 2: a fact, for every title, card and cable; nothing of ours is entered or left);
//   "HDR10 only" setting; non-Windows (10/11); non-NVIDIA (9); DisplayPort (7);
//   Gaming only when caps known + caps Gaming + EDID HDR10+ block + HDMI + ids agree + not refused + no post-engage
//   mismatch (rule b, row 12) + setting on + gates passed (rows 3/6); otherwise HDR10 static (rows 1/2/4/5/12).
// HLG titles are unchanged by the tier feature (HDR10-style wire as today; not in the table).
inline Route Decide(TitleTier title, const DisplayState& d, const Policy& p)
{
    Route r;
    if (!d.windowsHdr) { r.wire = Wire::SdrToneMap; r.reason = Reason::HdrOff; return r; }
    const bool dvTitle = title == TitleTier::DolbyVision, plusTitle = title == TitleTier::Hdr10Plus;
    if (d.sent == Sent::DolbyVision) {
        r.wire = Wire::DolbyVision; r.mapper = Mapper::Source; r.reason = Reason::DolbyByWindows; r.dolby = DolbyOut::ByWindows;
        r.dvPlayerLed = dvTitle; r.hdr10plusKeptForRenderer = plusTitle;
        return r;
    }
    if (dvTitle && d.edid.dvLowLatency && d.sent != Sent::Unknown) r.dolby = DolbyOut::Hdr10Instead;
    else if (dvTitle && d.edid.dvStandard && !d.edid.dvLowLatency) r.dolby = DolbyOut::StandardOnly;
    auto staticRoute = [&](Reason why) {
        r.wire = Wire::Hdr10Static; r.mapper = Mapper::Display; r.reason = why;
        r.dvPlayerLed = dvTitle;
        r.hdr10plusKeptForRenderer = plusTitle;
        r.hdr10plusSentAsHdr10 = plusTitle && d.edid.hdr10plus;
        return r;
    };
    if (p.output == HdrOutputSetting::Hdr10Only) return staticRoute(Reason::Hdr10OnlySetting);
    if (title == TitleTier::Sdr || title == TitleTier::Hlg) return staticRoute(Reason::NotHdrTitle);
    if (p.os != Os::Windows) return staticRoute(Reason::NonWindows);
    if (p.gpu != GpuVendor::Nvidia) return staticRoute(Reason::NotNvidia);
    if (d.connector == Connector::DisplayPort) return staticRoute(Reason::DisplayPort);
    const bool gamingCaps = d.caps.known && d.caps.hdr10plusGaming;
    if (!gamingCaps) return staticRoute(d.edid.hdr10plus ? Reason::NoGamingCaps : Reason::NoHdr10PlusDisplay);
    // caps claim Gaming: every source must agree (rule b); the read-back is never proof (fact 6)
    if (!d.edid.hdr10plus || d.connector != Connector::Hdmi || !d.idsAgree || d.postEngageMismatch) return staticRoute(Reason::CapsDisagree);
    if (d.gamingRefused) return staticRoute(Reason::GamingRefused);
    if (!p.gamingSetting) return staticRoute(Reason::GamingSettingOff);
    if (!p.gamingGatesPassed) return staticRoute(Reason::GamingNotGated);
    r.wire = Wire::Hdr10PlusGaming; r.mapper = Mapper::None; r.reason = Reason::GamingEngaged;
    r.dvPlayerLed = dvTitle;           // DV reshaping only (provisional, G7)
    return r;
}

}  // namespace pm::hdr
