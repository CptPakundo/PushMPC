// held_queue.h: the held queue: the source frames that wait for their test result, for the next distinct frame or for the graph, and the
// two ways it starts over (a seek; the route arming with nothing queued), which forget what the planner and the source repair remember of
// them. CPU only (held_test drives it).
#pragma once
#include "engine/src/stages/frame_keys.h"
#include "pushmpc/pushcore_abi.h"
#include "pushmpc/src/HeldFrames.h"
#include <deque>
#include <map>

namespace pushmpc::core {

// a source frame that waits for its turn
struct Pending {
    uint32_t slot = 0; uint64_t seq = 0; int64_t pts = 0; uint32_t flags = 0; uint64_t copyValue = 0;
    bool compared = false, haveTiming = false;
    bool compared2 = false;            // also tested against the frame two before (held2: the live inserted-frame test)
    uint64_t test11 = 0;               // round 7: fence11 after this frame's compares (testRead's CPU wait; 0: none)
    pushmpc::held::TransientRead tread;   // the route not armed: the first compare's result, kept while the second is not in (HeldFrames.h)
    PushCoreSubmitTiming timing{};
};
// a pair given to the graph
struct ReadyGraph { uint64_t seq; uint32_t multiplier, gap, k; };   // CAD-4a: k = the running multiplier multiplier was asked at

struct HeldQueue {
    std::deque<Pending> pendingIn;         // ingested, the test result not read yet
    std::map<uint64_t, Pending> waiting;   // tested: waiting for the next distinct frame, or for the graph
    std::deque<ReadyGraph> readyGraph;     // to the graph, in order, when it has a slot
    pushmpc::held::Retimer retimer;
    static constexpr size_t kMaxQueued = pushmpc::held::kLookahead + pushmpc::held::kCascadeLookahead + 3;   // waiting held frames + the repair's lookahead (the cascade: 6) + tested + new (12; 9 before)

    size_t queued(bool repairBusy) const { return pendingIn.size() + waiting.size() + (repairBusy ? 1u : 0u); }   // repairBusy: the frame whose repair is under way
    // a seek: its frames and the re-timer go, and with them what the planner (its book, under its lock) and the source repair (SpanKeys)
    // remember of them. The core's only way to forget either
    template <class Book>
    void startOver(LockedBook<Book> book, SpanKeys& keys) {
        pendingIn.clear(); waiting.clear(); readyGraph.clear(); retimer.Reset();
        book.forget();
        keys.forget();
    }
    // the route arms: the queue starts with the next source frame when nothing is queued; when
    // it arms again while a disarm still drains the queue, the frames in it simply take the route again
    template <class Book>
    void armStart(bool repairBusy, LockedBook<Book> book, SpanKeys& keys) { if (!queued(repairBusy)) startOver(book, keys); }
};

}  // namespace pushmpc::core
