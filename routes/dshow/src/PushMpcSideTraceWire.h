// PushMPC filter: the side data trace's wiring (PUSHMPC_SIDE_TRACE=<file>, logic/hdr/side_trace.h) from LAV's side data
// (IMediaSideData.h, GUID -> bytes) to one CSV line per sample. The filter keeps only the call sites.
#pragma once
#include "../../../base/env.h"   // the one environment reader
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <share.h>
#include <string>
#include "IMediaSideData.h"
#include "../../../logic/hdr/side_trace.h"

namespace pm {
// the trace file, opened once; nullptr = off (the only cost then is this call)
inline FILE* SideTraceFile()
{
    static FILE* const f = [] {
        const std::string p = pm::SideTracePath(pm_env("PUSHMPC_SIDE_TRACE"));
        if (p.empty()) return static_cast<FILE*>(nullptr);
        FILE* t = _fsopen(p.c_str(), "a", _SH_DENYWR);
        if (t) { fprintf(t, "%s\n", pm::kSideTraceHeader); fflush(t); }
        return t;
    }();
    return f;
}
// one trace line: the sample's time (100 ns), the source frame whose side data it carries (nullptr: none) and that side
// data (m: the sample's GUID -> bytes map)
template <class SideMap>
inline void TraceSide(FILE* f, const char* kind, int64_t pts, const int64_t* srcPts, const SideMap& m)
{
    pm::SideTraceRec r;
    r.kind = kind; r.ptsMs = pts / 1e4; r.srcPtsMs = srcPts ? *srcPts / 1e4 : -1.0;
    if (auto p = m.find(IID_MediaSideDataHDR10Plus); p != m.end()) {
        r.h10p = true; r.h10pHash = pm::Fnv1a32(p->second.data(), p->second.size());
        if (p->second.size() == sizeof(MediaSideDataHDR10Plus)) {
            const auto& h = *reinterpret_cast<const MediaSideDataHDR10Plus*>(p->second.data());
            if (h.num_windows >= 1) r.h10pMaxscl = std::max({ h.windows[0].maxscl[0], h.windows[0].maxscl[1], h.windows[0].maxscl[2] });
        }
    }
    if (auto d = m.find(IID_MediaSideDataDOVIMetadataV2); d != m.end()) {
        r.dovi = true; r.doviHash = pm::Fnv1a32(d->second.data(), d->second.size());
        if (d->second.size() == sizeof(MediaSideDataDOVIMetadata)) {
            const auto& md = *reinterpret_cast<const MediaSideDataDOVIMetadata*>(d->second.data());
            for (int i = 0; i < LAV_DOVI_MAX_EXTENSIONS; ++i) if (md.Extensions[i].level == 1) { r.l1MaxPq = md.Extensions[i].Level1.max_pq; break; }
        }
    }
    if (auto p = m.find(IID_MediaSideDataDOVIRPU); p != m.end()) { r.rpu = true; r.rpuHash = pm::Fnv1a32(p->second.data(), p->second.size()); }
    if (auto c = m.find(IID_MediaSideDataHDRContentLightLevel); c != m.end() && c->second.size() == sizeof(MediaSideDataHDRContentLightLevel)) {
        r.maxCll = reinterpret_cast<const MediaSideDataHDRContentLightLevel*>(c->second.data())->MaxCLL;
        r.maxFall = reinterpret_cast<const MediaSideDataHDRContentLightLevel*>(c->second.data())->MaxFALL;
    }
    if (auto h = m.find(IID_MediaSideDataHDR); h != m.end() && h->second.size() == sizeof(MediaSideDataHDR))
        r.mdlMax = reinterpret_cast<const MediaSideDataHDR*>(h->second.data())->max_display_mastering_luminance;
    const std::string line = pm::SideTraceLine(r);
    static std::mutex lock;
    std::lock_guard<std::mutex> l(lock);
    fprintf(f, "%s\n", line.c_str());
    fflush(f);
}
} // namespace pm
