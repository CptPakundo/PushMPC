// held_reads.cpp: the held-frame test's result reads (held_reads.h): the switches, the read and its wait, the log lines
#include "../../../base/env.h"   // the one environment reader
#include "engine/src/stages/held_reads.h"
#include "pushmpc/pm_root.h"   // the test switches of the registry
#include "engine/src/FenceWait.h"
#include "veyra/Log.h"
#include <algorithm>
#include <cstdlib>
#include <format>
#include <string>

namespace pushmpc::core {

bool HeldReads::open(Device11& device) {
    device_ = &device;
    readEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    return readEvent != nullptr;
}

void HeldReads::close() {
    if (readEvent) { CloseHandle(readEvent); readEvent = nullptr; }
}

bool HeldReads::aheadOn() {
    if (readAheadCached < 0) {
        int v = 1;
        if (const char* e = pm_env("PUSHMPC_TRANSIENT_READ_AHEAD")) v = std::atoi(e) != 0 ? 1 : 0;
        else {
            DWORD dw = 1, sz = sizeof(dw);
            if (RegGetValueW(HKEY_CURRENT_USER, ::pm::RegKey(::pm::names::kRegSubTest).c_str(), L"ReadAhead", RRF_RT_REG_DWORD, nullptr, &dw, &sz) == ERROR_SUCCESS) v = dw != 0 ? 1 : 0;
        }
        readAheadCached = v;
        veyra::log::info("pushcore", v ? std::string("test reads: the flash test's reads wait from one source interval before the presentation deadline")
                                       : std::string("test reads: TEST ONLY (PUSHMPC_TRANSIENT_READ_AHEAD 0 / Test ReadAhead 0): the flash test's reads wait only at the presentation deadline itself"));
    }
    return readAheadCached != 0;
}

bool HeldReads::fenceOn() {
    if (readFenceCached < 0) {
        int v = 1;
        if (const char* e = pm_env("PUSHMPC_READ_FENCE")) v = std::atoi(e) != 0 ? 1 : 0;
        else {
            DWORD dw = 1, sz = sizeof(dw);
            if (RegGetValueW(HKEY_CURRENT_USER, ::pm::RegKey(::pm::names::kRegSubTest).c_str(), L"ReadFence", RRF_RT_REG_DWORD, nullptr, &dw, &sz) == ERROR_SUCCESS) v = dw != 0 ? 1 : 0;
        }
        readFenceCached = v;
        veyra::log::info("pushcore", v ? std::string("test reads: a read that waits for the GPU waits on the CPU (fence), outside the D3D11 device's lock")
                                       : std::string("test reads: TEST ONLY (PUSHMPC_READ_FENCE 0 / Test ReadFence 0): a read that waits for the GPU waits inside Map, under the D3D11 device's lock"));
    }
    return readFenceCached != 0;
}

void HeldReads::deadlineSkipped(uint64_t seq, int64_t pts, bool released) {
    ++(released ? armedDeadlineSkips : armedDeadlineDeferred);
    const auto t = Clock::now();
    if (deadlineSkipLines - deadlineSkipLinesBase >= kDeadlineSkipLogFirst && std::chrono::duration<double, std::milli>(t - deadlineSkipLast).count() < kDeadlineSkipLogGapMs) return;
    ++deadlineSkipLines; deadlineSkipLast = t;
    veyra::log::info("pushcore", std::format("armed test read skipped in the deadline state: source frame {} (pts {:.3f} s) {}; no wait on the GPU under the host lock ({} released without the result, {} deferred this graph)",
        seq, double(pts) / 1e7, released ? "goes without its result (not comparable): it is the oldest queued frame" : "result not in, not waited for: the frame stays at the head while older frames feed the graph",
        armedDeadlineSkips, armedDeadlineDeferred));
}

bool HeldReads::read(pushmpc::HeldDetector& det, uint64_t seq, uint64_t test11, pushmpc::held::DiffStats& out, bool wait, pushmpc::held::CellGrid* grid) {
    Device11& device = *device_;
    if (!wait) return det.read(device.imm.Get(), seq, out, false, grid);
    const auto t0 = Clock::now();
    if (fenceOn() && test11 && readEvent && device.fence11->GetCompletedValue() < test11)
        (void)pushmpc::fence::WaitFor(device.fence11.Get(), readEvent, test11, kReadFenceWaitMs, pushmpc::fence::AliveOf(device.d11.Get()));   // Map waits for the rest
    const bool r = det.read(device.imm.Get(), seq, out, true, grid);
    const double ms = msSince(t0);
    ++readCalls;
    if (ms > 0.5) { ++readWaited; readWaitMs += ms; readWaitMax = std::max(readWaitMax, ms); }
    return r;
}

void HeldReads::logGraph(uint64_t deadlines, uint64_t deadlineGone) {
    if (armedReadsLater || armedWaitFinal || armedWaitRing || armedAbsent || armedDeadlineSkips || armedDeadlineDeferred || deadlines || deadlineGone)   // round 12: this graph's armed reads
        veyra::log::info("pushcore", std::format("armed test reads (this graph): {} frame(s) read later without a CPU wait; waits over 0.5 ms: {} at the release, {} for the result ring; {} result(s) not there (answered at once, not comparable); deadline state, not waited for: {} deferred at the head, {} released without their result; presentation deadline reached {} time(s); {} frame(s) went at the deadline without their plan",
            armedReadsLater, armedWaitFinal, armedWaitRing, armedAbsent, armedDeadlineDeferred, armedDeadlineSkips, deadlines, deadlineGone));
    armedReadsLater = armedWaitFinal = armedWaitRing = armedAbsent = armedDeadlineSkips = armedDeadlineDeferred = 0; deadlineSkipLinesBase = deadlineSkipLines; armedLaterSeq = UINT64_MAX;
}

void HeldReads::logTotals(bool flashPairs) {
    if (readCalls)   // round 7: the test reads that had to wait (the -Step mpcread proof and its cost; this instance so far)
        veyra::log::info("pushcore", std::format("test reads that wait: {} calls, {} took over 0.5 ms, {:.1f} ms in all, longest {:.1f} ms ({})", readCalls, readWaited, readWaitMs, readWaitMax,
            readFenceCached == 0 ? "TEST ONLY switch PUSHMPC_READ_FENCE 0: inside Map, under the D3D11 device's lock" : "a CPU wait on the fence, outside the D3D11 device's lock"));
    if (readAheadCached >= 0 && (flashPairs || readCalls))   // round 9: the -Step mpcstart proof (frames held by the rule ahead of the deadline)
        veyra::log::info("pushcore", std::format("test reads ahead of the deadline: {} frame(s) waited only for the rule one source interval before it ({})", readAheadWaits,
            readAheadCached == 0 ? "TEST ONLY switch PUSHMPC_TRANSIENT_READ_AHEAD 0: the rule is off" : "shipped"));
}

}  // namespace pushmpc::core
