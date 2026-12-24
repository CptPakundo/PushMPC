// platform/core/core_notes.h - what only a host knows goes to the core's time account (PushCoreApi::accountNote): the processor time its own threads spend on an
// element (its copy of the picture, the look at what the picture is, the status box), and whether other programs used the card. Any thread notes; the thread
// that calls the core hands over (CoreAccount::Read, once a second). Fixed memory. Contract: tests/contract/core_account.cpp
#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include "../../base/clock.h"
#include "../../base/ring.h"
#include "../../engine/include/pushmpc/pushcore_abi.h"
#include "../../logic/measure/account.h"

namespace pm {

class CoreNotes {
public:
    void Work(measure::Element e, double ms) { const int64_t now = Mono100ns(); Add({ sizeof(PushCoreAccountNote), uint32_t(e), 0, 0, now - int64_t(ms * 1e4), now }); }   // just done
    void State(uint32_t state, int64_t from, int64_t to) { Add({ sizeof(PushCoreAccountNote), 0, state, 0, from, to }); }   // logic/measure/account.h State
    // under the host's own lock of the core; a core that has no such call: they go
    void Give(const PushCoreApi& api, PushCore* core)
    {
        std::array<PushCoreAccountNote, kMost> x; const uint32_t n = Take(x);
        if (n && core && api.accountNote) api.accountNote(core, x.data(), uint32_t(sizeof x[0]), n);
    }
    // for a host behind the bridge, which has no core of its own to hand them to: each piece of work, as element and ms
    template <class F> void Tell(F&& f) { std::array<PushCoreAccountNote, kMost> x; for (uint32_t i = 0, n = Take(x); i < n; ++i) if (!x[i].state) f(int(x[i].element), double(x[i].to100ns - x[i].from100ns) / 1e4); }
private:
    static constexpr size_t kMost = 256;   // only a bound: a second of them; the oldest go
    uint32_t Take(std::array<PushCoreAccountNote, kMost>& x) { std::lock_guard<std::mutex> lk(lock_); uint32_t n = 0; for (const auto& note : notes_) x[n++] = note; notes_.clear(); return n; }
    void Add(const PushCoreAccountNote& n) { std::lock_guard<std::mutex> lk(lock_); notes_.push(n); }
    std::mutex lock_; Ring<PushCoreAccountNote, kMost> notes_;
};

// the work of one scope; before: ms spent on the same thing elsewhere. Nobody to tell: nothing
struct NotedWork {
    std::shared_ptr<CoreNotes> to; measure::Element element; double before = 0; int64_t from = Mono100ns();
    ~NotedWork() { if (to) to->Work(element, before + double(Mono100ns() - from) / 1e4); }
};

}  // namespace pm
