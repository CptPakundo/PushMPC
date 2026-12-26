// held_reads.h: the held-frame test's result reads, a unit of the core: when a read waits for the GPU and how (a CPU wait on the fence,
// outside the D3D11 device's lock), the two test-only switches, what the waits cost and the per-graph ledger of the armed queue's reads.
// It is given the device and the detector it reads, never the core; its passes stand in held_reads.cpp.
#pragma once
#include "engine/src/core_device.h"
#include "engine/src/PushCoreHeld.h"

namespace pushmpc::core {

// the test reads: rules, waits and what they cost
class HeldReads {
public:
    // Round 7: a test result read that has to wait (HeldFrames.h TransientReadMustWait, the armed queue's second frame, the
    // detector's half-full ring). The device is the host's, multithread-protected (the filter sets SetMultithreadProtected):
    // a Map that waits for the GPU holds the device's lock for the whole wait, so every D3D11 call of the host's other
    // threads (the renderer's Deliver on the host's samples among them) waits too. Measured on the a38e0ce window (run
    // 20261130-002837, -Step mpcqt), start + quick graph window: with the flash test's queue on the quick graph (QT1 /
    // QT3) it reached its presentation deadline 15 / 16 times (each one a pump whose reads wait) and 37 / 45 Deliver calls
    // took over two output intervals (up to 16.8 / 24.8 ms); QT2, the same quick graph whose detector never waits, 3; the
    // healthy older builds 3 (AT1, Animation Off) and 0 (AT4). The lock is the inferred link. (The share of generated
    // frames dropped late does not follow the stalls alone: QT2 lost 56 of its 64 in one burst with the filter's ready
    // queue empty while the full graph's VFG was being made.) So the wait is a CPU wait on fence11 (signalled after the
    // frame's compares) outside every D3D11 call, then the Map, which no longer waits: the same numbers in the same order.
    // The submit thread still waits that long (under the host's own lock round pushcore, so its output polls wait too):
    // only the device lock is taken out of it. Round 12: the armed queue's reads wait only when they must (HeldFrames.h
    // ArmedReadMustWait), as the flash test's do since round 6 (c). Test-only switch
    // for the A/B (harness -Step mpcread): PUSHMPC_READ_FENCE=0 or HKCU\Software\PushMPC\Test ReadFence 0 (the Map
    // waits, as before); ships on.
    // Round 9: the flash test's reads that wait one source interval AHEAD of the presentation deadline (HeldFrames.h
    // TransientReadMustWait's nearDeadline) are the suspect of the quick graph's start-up drops: same-build A-B-A of
    // -Step mpcqt (run 20261130-002837): with the flash test on the quick graph (QT1 / QT3) the quick graph reached its
    // deadline 15 times, its Deliver p50 was 3.7 ms and 9-10 % of its generated frames dropped late all through; without it
    // (QT2) 0 deadlines, Deliver p50 0.08 ms and 0-2 of 105 per 0.5 s until one burst at 2.5 s; window 2 (c108bec): 24-50
    // deadlines and 168-194 waiting reads (0.6-1.1 s in all) per quick graph against 4-8 on the full graph. The earlier
    // reading "not the flash hold" came from whole-window shares that mixed QT2's burst in. Test-only switch for the A-B
    // (harness -Step mpcstart): PUSHMPC_TRANSIENT_READ_AHEAD=0 or HKCU\Software\PushMPC\Test ReadAhead 0: a read waits only
    // at the deadline itself (final), at the end, or for the result ring; the numbers and their order are those of a read
    // that always waits (rows queue/reads-* of tests/data/held.txt, which model no deadline release). The hold decisions under the
    // deadline releases of this regime (the switch moves when they come) are NOT measured: no clip has a flash inside the
    // quick phase, so the A-B alone cannot justify shipping it off. Ships on (1, as before).
    bool open(Device11& device);   // the device its reads use, the event a waiting read waits on (device open); false = no event (reads then wait inside Map)
    void close();                  // device close
    void logSwitches() { (void)fenceOn(); (void)aheadOn(); }   // log how a test read waits (the -Step mpcread / mpcstart switch proofs)
    bool aheadOn();   // the flash test's reads wait from one source interval before the presentation deadline (round 9)
    bool fenceOn();   // a read that waits for the GPU waits on the CPU (fence), outside the D3D11 device's lock (round 7)
    // one result of det for source frame seq (test11: fence11's value after its compares); wait = wait for the GPU if not in yet
    bool read(pushmpc::HeldDetector& det, uint64_t seq, uint64_t test11, pushmpc::held::DiffStats& out, bool wait, pushmpc::held::CellGrid* grid = nullptr);
    uint64_t waited() const { return readWaited; }   // reads that took > 0.5 ms so far (the pump compares before / after a read)
    // the pump's notes for the ledger: a frame waited only for the rule ahead of the deadline; an armed result not there; an armed
    // read that comes later without a CPU wait (true the first time for this frame); an armed read that waited, at the release or not
    void aheadWait(bool only) { readAheadWaits += only; }
    void absent() { ++armedAbsent; }
    bool later(uint64_t seq) { if (armedLaterSeq == seq) return false; armedLaterSeq = seq; ++armedReadsLater; return true; }
    void waitedAt(bool final) { ++(final ? armedWaitFinal : armedWaitRing); }
    void deadlineSkipped(uint64_t seq, int64_t pts, bool released);   // P351: an armed read in the deadline state not waited for
    // one graph's close: its armed reads' line (deadlines: the presentation deadline reached this graph; deadlineGone: frames that
    // went at the deadline without their plan), then the per-graph counts start over
    void logGraph(uint64_t deadlines, uint64_t deadlineGone);
    void logTotals(bool flashPairs);   // this instance so far: the reads that waited, the reads held by the rule ahead of the deadline

private:
    Device11* device_ = nullptr;  // the core's device (open() on)
    HANDLE readEvent = nullptr;   // round 7: the CPU wait on fence11
    int readAheadCached = -1;
    uint64_t readAheadWaits = 0;   // frames whose reads waited only for the rule one interval ahead of the deadline
    int readFenceCached = -1;
    static constexpr uint32_t kReadFenceWaitMs = 2000;   // a waiting read's CPU wait on the fence (Map waits for the rest)
    uint64_t readCalls = 0, readWaited = 0; double readWaitMs = 0, readWaitMax = 0;   // waiting reads; those that took > 0.5 ms
    // round 12, per graph (the teardown line): the armed queue's frames whose read came later without a CPU wait, and the
    // armed reads that waited (> 0.5 ms) by why (the release, the result ring), and the results that were not there
    uint64_t armedReadsLater = 0, armedWaitFinal = 0, armedWaitRing = 0, armedAbsent = 0, armedLaterSeq = UINT64_MAX;
    // P351, per graph: armed reads in the deadline state that were not waited for: frames released without their result
    // (not comparable; released) and frames kept at the head with older frames queued ahead (deferred); one log line for
    // both, the first 6 per graph, then at most one per 250 ms
    uint64_t armedDeadlineSkips = 0, armedDeadlineDeferred = 0, deadlineSkipLines = 0, deadlineSkipLinesBase = 0; Clock::time_point deadlineSkipLast{};
    static constexpr uint64_t kDeadlineSkipLogFirst = 6; static constexpr double kDeadlineSkipLogGapMs = 250.0;
};

struct HeldReadsState {
    HeldReads testReads;
};

}  // namespace pushmpc::core
