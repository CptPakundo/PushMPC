// pushcore_outinfo.h: the hosts' one re-read of a running core's output info by its generation (pushcore_abi.h), shared by
// the filter, the VapourSynth plugin and mpv-native (PASS-7: moved from the filter's PushMpcHdrOut.h).
#pragma once
#include <format>
#include "pushmpc/pushcore_abi.h"

// PASS-4: the one re-read of the running core's output info (a host's frame path, under its core lock; the filter: the
// copier thread): cur takes it when its generation moved (pushcore_abi.h: anything in the output info a host must re-read
// changed); false = no read
template <class LogFn>
inline bool SyncOutputInfo(const PushCoreApi* api, PushCore* c, PushCoreOutputInfo& cur, LogFn log)
{
    PushCoreOutputInfo oi = pmSized<PushCoreOutputInfo>();
    if (!c || api->outputInfo(c, &oi) != PUSHCORE_OK) return false;
    if (oi.generation == cur.generation) return true;
    if (oi.hdrOutput) log(std::format("output info generation {} (was {}): HDR metadata rewritten={} peak={} min={} cll={} fall={}", oi.generation, cur.generation,
        oi.hdrMetaRewritten, oi.hdr10Metadata.maxMasteringLuminance, oi.hdr10Metadata.minMasteringLuminance, oi.hdr10Metadata.maxContentLightLevel, oi.hdr10Metadata.maxFrameAverageLightLevel));
    cur = oi;
    return true;
}
