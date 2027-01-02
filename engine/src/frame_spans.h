// frame_spans.h: when each stage of one source frame ran on the GPU: begin and end in one time (QPC, 100 ns) for both queues, on the one
// stage table (StageCost.h kStages). Handed out as the last block of PushCoreStats. The owner brings the timers' records
// (gpu_timers.h), the graph's samples and its command lists; each frame goes to the account (logic/measure/account.h) when nothing of it is left to
// come. Its memory is taken once, with the core: nothing is allocated per frame.
#pragma once
#include "engine/src/gpu_timers.h"
#include "pushmpc/pushcore_abi.h"
#include "engine/src/StageCost.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

namespace pushmpc::core {

// One queue's ticks in QPC time: time = ticks / hz + offset. Two ways to know the offset. A calibration (D3D12) is both clocks at one moment;
// its error is how far the one before was off by then. Without one (D3D11) each timed span bounds it: a command cannot run before the CPU issued
// it, nor end after the CPU saw its result; and the fences order it against the other queue's work on the same frame, which is the closer bound
// (FrameSpans::publish). The error is half of what the bounds leave, or, with the other queue's offset, the farther bound.
class QueueClock {
public:
    // s began no earlier than `from` and ended no later than `to` (QPC)
    // false = it cannot have: there is no such offset
    bool bound(const TickSpan& s, int64_t from, int64_t to) {
        rate(s.hz);
        const Bound b{ double(from) - ticks(s.begin), double(to) - ticks(s.end) };
        if (b.low > b.high) return false;
        bounds_.push(b);
        while (bounds_.size() > 1 && low() > high()) bounds_.pop();   // the clocks drift: the older spans go first
        return true;
    }
    void calibrated(uint64_t tick, uint64_t hz, int64_t at) {
        rate(hz);
        const double now = double(at) - ticks(tick);
        if (tied_) drift_ = std::max(drift_, std::fabs(now - offset_));
        offset_ = now; tied_ = true;
    }
    // the offset of another queue of the same GPU, taken only when the ticks run at one rate and every bound allows it
    void tie(const QueueClock& q) {
        tied_ = q.tied_ && q.hz_ == hz_ && !bounds_.empty() && low() <= q.offset_ && q.offset_ <= high();
        if (tied_) offset_ = q.offset_;
    }
    bool known() const { return tied_ || !bounds_.empty(); }
    bool tied() const { return tied_; }
    int64_t at(uint64_t tick) const { return std::llround(ticks(tick) + offset()); }
    double error100() const { return bounds_.empty() ? drift_ : std::max(offset() - low(), high() - offset()); }
    double errorMs() const { return known() ? error100() / 1e4 : -1.0; }

private:
    struct Bound { double low, high; };
    void rate(uint64_t hz) { if (hz != hz_) { *this = {}; hz_ = hz; } }
    double ticks(uint64_t t) const { return double(t / hz_) * 1e7 + double(t % hz_) * 1e7 / double(hz_); }
    double low() const { double x = bounds_.front().low; for (auto& b : bounds_) x = std::max(x, b.low); return x; }
    double high() const { double x = bounds_.front().high; for (auto& b : bounds_) x = std::min(x, b.high); return x; }
    double offset() const { return tied_ ? offset_ : 0.5 * (low() + high()); }
    pm::Ring<Bound, 256> bounds_;   // a few seconds of playback, all read at each publish
    uint64_t hz_ = 0;
    double offset_ = 0, drift_ = 0;
    bool tied_ = false;
};

// What is wrong with one frame's spans ("" = nothing): each lies inside the frame's time, and two on one queue follow each other
// unless one is the other's parent (or its parent's parent...) in the table and holds it. Spans of different queues may overlap: that is the GPU at work twice.
inline const char* SpanFault(const PushCoreStageSpan* s, uint32_t n, int64_t submit, int64_t seen, double error100) {
    const auto inside = [](const PushCoreStageSpan& child, const PushCoreStageSpan& parent) {
        int p = stagecost::kStages[child.stage].parent;
        while (p >= 0 && p != int(parent.stage)) p = stagecost::kStages[p].parent;
        return p >= 0 && child.begin100ns >= parent.begin100ns && child.end100ns <= parent.end100ns;
    };
    for (uint32_t i = 0; i < n; ++i) {
        if (s[i].stage >= uint32_t(stagecost::Count) || s[i].end100ns < s[i].begin100ns) return "no span";
        if (double(s[i].begin100ns) < double(submit) - error100 || double(s[i].end100ns) > double(seen) + error100) return "outside the frame's time";
        for (uint32_t k = 0; k < i; ++k)
            if (s[i].queue == s[k].queue && s[i].begin100ns < s[k].end100ns && s[k].begin100ns < s[i].end100ns && !inside(s[i], s[k]) && !inside(s[k], s[i]))
                return "two spans cross on one queue";
    }
    return "";
}

class FrameSpans {
public:
    void arrived(uint64_t frame, int64_t at) { if (Frame* f = find(frame)) f->submit = at; else { Frame& n = frames_.push({}); n.id = frame; n.submit = at; } }
    void given(uint64_t graphId, uint64_t frame) { graph_.push({ graphId, frame, Now100() }); }
    QueueClock& clock(stagecost::Queue q) { return clocks_[size_t(q)]; }
    void add(stagecost::Stage stage, const TickSpan& s) {
        if (stagecost::kStages[stage].queue == stagecost::Queue::Host) clock(stagecost::Queue::Host).bound(s, s.issued, s.seen);
        if (Frame* f = find(s.frame)) { if (f->spanCount < f->spans.size()) f->spans[f->spanCount++] = { stage, s }; else f->whole = false; }
    }
    // The graph's command lists: a source frame's are those with the fence values after `after` up to `last`. They are the account's alone:
    // a list crosses the stages, so it is no row of the span block.
    void submitted(uint64_t frame, uint64_t after, uint64_t last) {
        Frame* f = find(frame);
        if (!f) return;
        if (given_.full()) if (Frame* lost = find(given_.front().frame)) lost->whole = false;   // its lists will belong to nobody
        f->lastList = last; given_.push({ after, last, frame });
    }
    void addList(uint64_t fence, uint64_t begin, uint64_t end, uint64_t hz) {
        const ListRange* g = given_.find([&](const ListRange& r) { return fence > r.after && fence <= r.last; });
        Frame* f = g ? find(g->frame) : nullptr;   // no source frame's: a warm-up's or an open's
        if (f) { if (f->listCount < f->lists.size()) f->lists[f->listCount++] = { begin, end, hz }; else f->whole = false; }
    }
    void listsDone(uint64_t fence) { listsDone_ = fence; while (!given_.empty() && given_.front().last <= fence) given_.pop(); }
    // a stage of the graph's frame graphId, and the end of its stages: the graph numbers its frames itself
    void addGraph(uint64_t graphId, stagecost::Stage stage, uint64_t begin, uint64_t end, uint64_t hz) {
        if (const Given* g = givenAs(graphId); g && end >= begin) add(stage, { .frame = g->frame, .begin = begin, .end = end, .hz = hz, .issued = g->at, .seen = Now100() });
    }
    // ... and a stage of it timed on another device: its ms alone
    void beside(uint64_t graphId, double ms) {
        if (const Given* g = givenAs(graphId); g && ms > 0) if (Frame* f = find(g->frame)) f->beside += ms;
    }
    void graphDone(uint64_t graphId) {
        Given* g = givenAs(graphId);
        if (!g) return;
        if (Frame* f = find(g->frame)) f->graphId = graphId;
        g->graphId = 0;   // only its own: the graph's samples may come out of order, an older one behind it
        while (!graph_.empty() && !graph_.front().graphId) graph_.pop();
    }
    // every source frame before `open` has nothing left to come (no timer holds a span of it, its outputs are out): the newest one becomes the
    // block's, and each one's account is closed: closed(the graph's frame id, its account). Returns how many closed
    template <class Closed> size_t publish(uint64_t open, pm::measure::Account& account, Closed&& closed) {
        size_t n = 0;
        while (n < frames_.size() && frames_[n].id < open) ++n;
        while (n && !(frames_[n - 1].graphId && frames_[n - 1].lastList <= listsDone_)) --n;
        if (!n) return 0;
        const Frame& done = frames_[n - 1];
        order(done);
        clock(stagecost::Queue::Host).tie(clock(stagecost::Queue::Graph));
        Out o; o.frame = done.id; o.submit = done.submit; o.published = out_.published + 1; o.outside = out_.outside;
        for (size_t i = 0; i < done.spanCount; ++i) {
            const auto& [stage, s] = done.spans[i];
            const auto queue = stagecost::kStages[stage].queue;
            const QueueClock& c = clock(queue);
            if (!c.known() || o.count >= o.spans.size()) continue;
            PushCoreStageSpan& x = o.spans[o.count++];
            x = { .stage = uint32_t(stage), .queue = uint32_t(queue), .begin100ns = c.at(s.begin), .end100ns = c.at(s.end) };
            o.seen = std::max(o.seen, s.seen);
            o.outside += double(x.begin100ns) < double(s.issued) - c.error100() || double(x.end100ns) > double(s.seen) + c.error100();
        }
        std::sort(o.spans.begin(), o.spans.begin() + o.count, [](const auto& a, const auto& b) { return a.begin100ns != b.begin100ns ? a.begin100ns < b.begin100ns : a.end100ns > b.end100ns; });
        out_ = o;
        for (size_t i = 0; i < n; ++i) {
            const uint64_t graphId = frames_.front().graphId;
            const auto a = close(frames_.front(), account);
            if (a.busy) ++accounts_;   // 0: no clock was read yet, or not all of it was timed; closed all the same, nobody may wait for it
            total_.span += a.span; total_.busy += a.busy; total_.graph += a.graph;
            frames_.pop();
            closed(graphId, a);
        }
        return n;
    }
    void clear() {   // a flush starts the clocks again; the sums run from open
        frames_.clear(); graph_.clear(); given_.clear(); clocks_ = {}; out_ = {}; listsDone_ = 0;
    }
    void write(PushCoreStats& st, std::vector<PushCoreStageSpan>& spans) const {
        st.spanFrame = out_.frame; st.spanSubmit100ns = out_.submit; st.spanSeen100ns = out_.seen;
        st.spanFrames = out_.published; st.spanOutside = out_.outside; st.spanCount = uint32_t(out_.count);
        st.spanClockTied = clocks_[size_t(stagecost::Queue::Host)].tied() ? 1u : 0u;
        for (size_t q = 0; q < clocks_.size(); ++q) st.spanClockErrorMs[q] = clocks_[q].errorMs();
        spans.assign(out_.spans.begin(), out_.spans.begin() + out_.count);
        st.accountFrames = accounts_; st.accountSpan100ns = total_.span; st.accountBusy100ns = total_.busy; st.accountGraphBusy100ns = total_.graph;
    }

private:
    // only bounds on memory: frames the graph never gets, the passes and the command lists of one (the most made pictures with every stage on need
    // about half); a frame with more is not measured, and the account counts it
    static constexpr size_t kFrames = 64, kOfFrame = pm::measure::Account::kSpans / 2;
    struct Raw { stagecost::Stage stage; TickSpan span; };
    struct List { uint64_t begin, end, hz; };
    struct Frame {   // graphId: once the graph's sample is in
        uint64_t id = 0; int64_t submit = 0; uint64_t graphId = 0, lastList = 0; double beside = 0; bool whole = true;
        size_t spanCount = 0, listCount = 0; std::array<Raw, kOfFrame> spans; std::array<List, kOfFrame> lists;
    };
    struct Given { uint64_t graphId = 0, frame = 0; int64_t at = 0; };
    struct ListRange { uint64_t after = 0, last = 0, frame = 0; };
    Frame* find(uint64_t id) { return frames_.find([&](const Frame& f) { return f.id == id; }); }
    Given* givenAs(uint64_t graphId) { return graph_.find([&](const Given& g) { return g.graphId == graphId; }); }
    // the output's passes and the source repair run on the graph's queue but are not its work
    static bool graphs(stagecost::Stage s) { return stagecost::kStages[s].queue == stagecost::Queue::Graph && s != stagecost::Curve && s != stagecost::GrainBack && s != stagecost::Vision && s != stagecost::Repair; }
    pm::measure::FrameAccount close(const Frame& f, pm::measure::Account& to) {
        if (!f.whole) { to.untimed(); return {}; }
        int64_t ready = 0;
        const auto add = [&](stagecost::Queue q, uint64_t begin, uint64_t end, bool graph) {
            if (const QueueClock& c = clock(q); c.known()) { to.work(f.id, { c.at(begin), c.at(end), graph }); ready = std::max(ready, c.at(end)); }
        };
        for (size_t i = 0; i < f.spanCount; ++i) add(stagecost::kStages[f.spans[i].stage].queue, f.spans[i].span.begin, f.spans[i].span.end, graphs(f.spans[i].stage));
        for (size_t i = 0; i < f.listCount; ++i) add(stagecost::Queue::Graph, f.lists[i].begin, f.lists[i].end, true);
        if (ready) to.beside(f.id, f.beside);   // no clock was read yet: not measured, whatever ran beside
        return to.close(f.id, Now100(), { .ready = ready });
    }
    // the fences order one frame's work: the deband, then the graph, then the hold compose on its pictures (the held-frame tests are not waited for)
    void order(const Frame& f) {
        const QueueClock& graph = clock(stagecost::Queue::Graph);
        int64_t first = INT64_MAX, last = INT64_MIN;
        const auto each = [&](auto&& use) { for (size_t i = 0; i < f.spanCount; ++i) use(f.spans[i].stage, f.spans[i].span); };
        if (graph.known()) each([&](stagecost::Stage stage, const TickSpan& s) { if (graphs(stage)) { first = std::min(first, graph.at(s.begin)); last = std::max(last, graph.at(s.end)); } });
        if (first < last) each([&](stagecost::Stage stage, const TickSpan& s) { if (stage == stagecost::Compose || stage == stagecost::Deband) out_.outside += !clock(stagecost::Queue::Host).bound(s, stage == stagecost::Compose ? last : s.issued, stage == stagecost::Compose ? s.seen : first); });
    }
    struct Out { uint64_t frame = 0, published = 0, outside = 0; int64_t submit = 0, seen = 0; size_t count = 0; std::array<PushCoreStageSpan, PUSHCORE_STAGE_SPANS> spans{}; } out_;
    std::array<QueueClock, 2> clocks_;
    std::unique_ptr<pm::Ring<Frame, kFrames>> mem_ = std::make_unique<pm::Ring<Frame, kFrames>>();
    pm::Ring<Frame, kFrames>& frames_ = *mem_;
    pm::Ring<Given, kFrames> graph_;
    pm::Ring<ListRange, kFrames> given_;   // the lists of the source frames given to the graph, until the last of each is done
    uint64_t listsDone_ = 0, accounts_ = 0;
    pm::measure::FrameAccount total_;
};

}  // namespace pushmpc::core
