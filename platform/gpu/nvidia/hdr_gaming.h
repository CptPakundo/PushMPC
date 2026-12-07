// HDR tier Gaming adapter, NVIDIA back end: NvapiBackend (IGamingBackend of logic/hdr/gaming.h) over the one NVAPI
// loader. Its SetOutputMode is not even resolved unless PM_HDR_GAMING_ALLOW_SET is defined.
#pragma once
#include "../../../logic/hdr/gaming.h"
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include "nvapi.h"   // pm::detail::NvApi(): the one NVAPI loader

namespace pm::hdr {

namespace nvm {   // layout mirrors of the MIT nvapi headers (checked against the SDK in the test build)
struct HdrCapsV3 {
    uint32_t version;
    uint32_t flags;            // bit 0 ST2084, 1 trad HDR gamma, 2 EDR, 3 expand defaults, 4 trad SDR gamma, 5 DV, 6 HDR10+, 7 HDR10+ Gaming
    int32_t staticMetadataDescriptorId;
    uint16_t displayData[11];      // primaries x/y (8), max, min, max frame-average luminance
    uint32_t dvFlags;
    uint16_t dvData[10];
    uint16_t hdr10plusVsvdb;
};
struct EdidDataV2 {
    uint32_t version;
    uint8_t* pEdid;
    uint32_t sizeOfEdid;
    uint32_t reserved[8];
};
constexpr uint32_t Ver(uint32_t size, uint32_t v) { return size | (v << 16); }
constexpr int kOk = 0, kResourceInUse = -231, kInsufficientBuffer = -14;
}  // namespace nvm

class NvapiBackend : public IGamingBackend {
public:
    NvapiBackend()
    {
        const auto qi = pm::detail::NvApi();   // System32 nvapi64.dll, initialised once, pinned, never unloaded
        if (!qi) return;
        byName_ = reinterpret_cast<int (*)(const char*, uint32_t*)>(qi(0xae457190));
        caps_ = reinterpret_cast<int (*)(uint32_t, nvm::HdrCapsV3*)>(qi(0x84f2a8df));
        getMode_ = reinterpret_cast<int (*)(uint32_t, int*)>(qi(0x81fed88d));
        edid_ = reinterpret_cast<int (*)(uint32_t, nvm::EdidDataV2*, int*)>(qi(0x436ced76));
#ifdef PM_HDR_GAMING_ALLOW_SET
        setMode_ = reinterpret_cast<int (*)(uint32_t, int*)>(qi(0x98e7661a));
#endif
        ok_ = byName_ && caps_ && getMode_;
    }
    bool Available() override { return ok_; }
    int lastStatus = 0;        // raw NVAPI status of the last call (logging)
    Status DisplayIdFor(const std::string& gdiName, uint32_t& id) override
    {
        if (!ok_) return Status::Error;
        return Map(byName_(gdiName.c_str(), &id));
    }
    Status GetCaps(uint32_t id, GpuHdrCaps& c) override
    {
        if (!ok_) return Status::Error;
        nvm::HdrCapsV3 v = {}; v.version = nvm::Ver(sizeof(v), 3);
        const Status s = Map(caps_(id, &v));
        if (s != Status::Ok) { c = {}; return s; }
        c.known = true;
        c.dolbyVision = (v.flags >> 5) & 1; c.hdr10plus = (v.flags >> 6) & 1; c.hdr10plusGaming = (v.flags >> 7) & 1;
        rawCapsFlags = v.flags;
        return s;
    }
    uint32_t rawCapsFlags = 0;
    Status GetOutputMode(uint32_t id, OutputMode& m) override
    {
        if (!ok_) return Status::Error;
        int v = int(m);
        const Status s = Map(getMode_(id, &v));
        if (s == Status::Ok) m = OutputMode(v);
        return s;
    }
    Status SetOutputMode(uint32_t id, OutputMode& m) override
    {
        if (!ok_ || !setMode_) return Status::Error;      // not resolved unless PM_HDR_GAMING_ALLOW_SET
        int v = int(m);
        const Status s = Map(setMode_(id, &v));
        if (s == Status::Ok) m = OutputMode(v);
        return s;
    }
    // EDID as the GPU sees it; flag 0 = the one the driver uses, 1 = raw from the display
    Status ReadEdid(uint32_t id, int flag, std::vector<uint8_t>& out)
    {
        out.clear();
        if (!ok_ || !edid_) return Status::Error;
        nvm::EdidDataV2 d = {}; d.version = nvm::Ver(sizeof(d), 2);
        int f = flag;
        Status s = Map(edid_(id, &d, &f));
        if (s != Status::Ok || !d.sizeOfEdid || d.sizeOfEdid > 4096) return s == Status::Ok ? Status::Error : s;
        out.resize(d.sizeOfEdid); d.pEdid = out.data(); f = flag;
        s = Map(edid_(id, &d, &f));
        if (s != Status::Ok) out.clear(); else out.resize(d.sizeOfEdid);
        return s;
    }
    Status GetEdidHash(uint32_t id, uint64_t& hash) override
    {
        std::vector<uint8_t> e;
        const Status s = ReadEdid(id, 1, e);
        if (s == Status::Ok) hash = Fnv1a64(e.data(), e.size());
        return s;
    }

private:
    Status Map(int r)
    {
        lastStatus = r;
        return r == nvm::kOk ? Status::Ok : r == nvm::kResourceInUse ? Status::ResourceInUse : Status::Error;
    }
    bool ok_ = false;
    int (*byName_)(const char*, uint32_t*) = nullptr;
    int (*caps_)(uint32_t, nvm::HdrCapsV3*) = nullptr;
    int (*getMode_)(uint32_t, int*) = nullptr;
    int (*setMode_)(uint32_t, int*) = nullptr;
    int (*edid_)(uint32_t, nvm::EdidDataV2*, int*) = nullptr;
};

}  // namespace pm::hdr
#endif
