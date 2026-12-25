// span_look.h: the harness's look at the GPU time account (pushcore_gpu_harness --spans 1): the blocks of every source frame, and the whole window
// against the operating system's own count
#pragma once
#include <algorithm>
#include <cmath>
#include <format>
#include <iostream>
#include <string>
#include <vector>
#include "pushmpc/pushcore_abi.h"
#include "engine/src/frame_spans.h"   // the span block's rule (SpanFault)
#include "platform/os/load_probe.h"   // the OS's running time of this process (the account's window test)

// --spans 1: every span block the loop sees, held against the rule; the frame with the most spans is the one shown. And the account's window
// test: its busy from the first block seen to the last against the OS's running time of this process over the same window (load_probe.h).
// Valid only alone on the GPU and without --dump: a bracket also holds the time the GPU gave to other work.
struct SpanLook {
    static constexpr double kResidualMs = 0.15, kResidualShare = 0.03;   // the larger one (design of the account: a source frame's ms, or its busy's share)
    uint64_t seen = 0, looked = 0, faults = 0, noIngress = 0, hostUntimed = 0; std::string first; PushCoreStats best{}, last{}, start{}; std::vector<PushCoreStageSpan> bestSpans;
    pm::platform::WinLoadProbe probe; pm::measure::LoadSnapshot from;
    // the harness's own GPU work in the window (its upload and its presenter's copy: a player's work, not the core's): the OS counts it for this
    // process, the account cannot hold it. Printed, never subtracted. untimed: a copy with every query in flight
    pushmpc::core::GpuTimer11 host; ID3D11DeviceContext* ctx = nullptr; int64_t startAt = 0; double hostMs = 0;
    void hostInit(ID3D11Device* d, ID3D11DeviceContext* c) { if (host.init(d)) ctx = c; }
    void hostCollect() { host.collect(ctx, [&](const pushmpc::core::TickSpan& x) { if (startAt && x.issued >= startAt) hostMs += x.ms(); }); }
    template <class Copy> void hostCopy(Copy&& copy) {
        if (!ctx) { copy(); return; }
        hostCollect(); const int i = host.begin(ctx, 1); hostUntimed += startAt && i < 0;
        copy(); host.end(ctx, i);
    }
    void look(const PushCoreApi& api, PushCore* core, const PushCoreStats& s) {
        if (s.spanFrames == seen) return;
        std::vector<PushCoreStageSpan> v(s.spanCount); uint32_t n = 0;
        api.stageSpans(core, v.data(), sizeof(PushCoreStageSpan), s.spanCount, &n); v.resize(n);
        if (!looked) { start = s; from = probe.snapshot(); startAt = pushmpc::core::Now100(); }
        seen = s.spanFrames; ++looked; last = s;
        noIngress += std::none_of(v.begin(), v.end(), [](const PushCoreStageSpan& x) { return x.stage == uint32_t(pushmpc::stagecost::Ingress); });
        const char* fault = pushmpc::core::SpanFault(v.data(), n, s.spanSubmit100ns, s.spanSeen100ns, 1e4 * std::max({ 0.0, s.spanClockErrorMs[0], s.spanClockErrorMs[1] }));
        if (*fault && !faults++) first = std::format("{} at source frame {}", fault, s.spanFrame);
        if (*fault ? faults == 1 : !faults && n >= bestSpans.size()) { best = s; bestSpans = v; }
    }
    bool report() {
        namespace sc = pushmpc::stagecost;
        std::cout << std::format("SPANS {} of {} measured frames looked at, {} with a fault{}; {} spans outside their CPU window; clock error: graph queue {:.4f} ms, host queue {:.4f} ms ({})\n", looked, seen, faults,
                                 faults ? " (" + first + ")" : "", last.spanOutside, last.spanClockErrorMs[0], last.spanClockErrorMs[1], last.spanClockTied ? "one offset for both" : "its own offset, from the CPU's times");
        std::cout << std::format("SPANS source frame {}: {:.3f} ms from its submit to its last result; ms after the submit:\n", best.spanFrame, double(best.spanSeen100ns - best.spanSubmit100ns) / 1e4);
        for (const PushCoreStageSpan& x : bestSpans) {
            int parent = sc::kStages[x.stage].parent;   // named only where that stage's span of this frame holds it
            if (std::none_of(bestSpans.begin(), bestSpans.end(), [&](const PushCoreStageSpan& y) { return int(y.stage) == parent && y.begin100ns <= x.begin100ns && x.end100ns <= y.end100ns; })) parent = -1;
            std::cout << std::format("SPAN {:<10} {:<5} {:9.3f} .. {:9.3f} = {:8.3f}{}\n", sc::Name(int(x.stage)), x.queue ? "host" : "graph", double(x.begin100ns - best.spanSubmit100ns) / 1e4,
                                     double(x.end100ns - best.spanSubmit100ns) / 1e4, double(x.end100ns - x.begin100ns) / 1e4, parent < 0 ? std::string() : std::format("  inside {}", sc::Name(parent)));
        }
        return looked && !faults && !last.spanOutside && conserved();
    }
    bool conserved() {
        using E = pm::measure::Engine;
        if (ctx) { ctx->Flush(); for (int k = 0; k < 200 && host.oldest() != pushmpc::core::kNoFrame; ++k) { Sleep(1); hostCollect(); } }
        const pm::measure::LoadSample os = pm::measure::loadBetween(from, probe.snapshot(), GetCurrentProcessId());
        const double frames = double(last.accountFrames - start.accountFrames), per = 1.0 / std::max(1.0, frames);   // all below: ms a source frame
        const auto ms = [&](int64_t PushCoreStats::*f) { return double(last.*f - start.*f) / 1e4 * per; };
        const auto ours = [&](E e) { return os.ourBusy[int(e)] * os.dtSec * 1e3 * per; };
        const double busy = ms(&PushCoreStats::accountBusy100ns), residual = ours(E::k3D) + ours(E::Compute) - busy, allowed = std::max(kResidualShare * busy, kResidualMs);
        std::cout << std::format("ACCOUNT {} frames in {:.2f} s, ms a frame: busy {:.3f} (the graph's {:.3f}), waiting {:.3f}; OS running time of this process: 3D {:.3f}, compute {:.3f}, copy {:.3f}, other {:.3f}; "
                                 "others busy 3D {:.1f} %, compute {:.1f} %; the harness's own copies {:.3f} ({} untimed), blocks without an ingress span {}; residual {:+.3f}, allowed {:.3f}\n",
                                 frames, os.dtSec, busy, ms(&PushCoreStats::accountGraphBusy100ns), ms(&PushCoreStats::accountSpan100ns) - busy, ours(E::k3D), ours(E::Compute), ours(E::Copy), ours(E::Other),
                                 100 * os.othersBusy[int(E::k3D)], 100 * os.othersBusy[int(E::Compute)], hostMs * per, hostUntimed, noIngress, residual, allowed);
        return os.ok && frames > 0 && !hostUntimed && !noIngress && std::fabs(residual) <= allowed;
    }
};
