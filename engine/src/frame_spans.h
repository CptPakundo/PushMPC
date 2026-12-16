// frame_spans.h: when each stage of one source frame ran on the GPU: begin and end in one time (QPC, 100 ns) for both queues, on the one
// stage table (StageCost.h kStages). Handed out as the last block of PushCoreStats. The owner brings the timers' records
// (gpu_timers.h), the graph's samples and its command lists; each frame's closed account (logic/measure/frame_time.h) is made here.
#pragma once
#include "engine/src/gpu_timers.h"
#include "pushmpc/pushcore_abi.h"
#include "engine/src/StageCost.h"
#include "logic/measure/frame_time.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <map>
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
        bounds_.push_back(b);
        while (bounds_.size() > kBounds || (bounds_.size() > 1 && low() > high())) bounds_.pop_front();   // the clocks drift: the older spans go first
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
    static constexpr size_t kBounds = 256;   // spans kept: a few seconds of playback, all read at each publish
    struct Bound { double low, high; };
    void rate(uint64_t hz) { if (hz != hz_) { *this = {}; hz_ = hz; } }
    double ticks(uint64_t t) const { return double(t / hz_) * 1e7 + double(t % hz_) * 1e7 / double(hz_); }
    double low() const { double x = bounds_.front().low; for (auto& b : bounds_) x = std::max(x, b.low); return x; }
    double high() const { double x = bounds_.front().high; for (auto& b : bounds_) x = std::min(x, b.high); return x; }
    double offset() const { return tied_ ? offset_ : 0.5 * (low() + high()); }
    std::deque<Bound> bounds_;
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
    void arrived(uint64_t frame, int64_t at) { frames_[frame].submit = at; while (frames_.size() > kFrames) frames_.erase(frames_.begin()); }
    void given(uint64_t graphId, uint64_t frame) { graph_[graphId] = { frame, Now100() }; while (graph_.size() > kFrames) graph_.erase(graph_.begin()); }
    QueueClock& clock(stagecost::Queue q) { return clocks_[size_t(q)]; }
    void add(stagecost::Stage stage, const TickSpan& s) {
        if (stagecost::kStages[stage].queue == stagecost::Queue::Host) clock(stagecost::Queue::Host).bound(s, s.issued, s.seen);
        if (const auto it = frames_.find(s.frame); it != frames_.end()) it->second.spans.push_back({ stage, s });
    }
    // The graph's command lists: a source frame's are those with the fence values after `after` up to `last`. They are the account's alone:
    // a list crosses the stages, so it is no row of the span block.
    void submitted(uint64_t frame, uint64_t after, uint64_t last) {
        if (const auto it = frames_.find(frame); it != frames_.end()) { it->second.lastList = last; given_.push_back({ after, last, frame }); }
    }
    void addList(uint64_t fence, uint64_t begin, uint64_t end, uint64_t hz) {
        const auto g = std::find_if(given_.begin(), given_.end(), [&](const ListRange& r) { return fence > r.after && fence <= r.last; });
        if (g == given_.end()) return;   // no source frame's: a warm-up's or an open's
        if (const auto it = frames_.find(g->frame); it != frames_.end()) it->second.lists.push_back({ .begin = begin, .end = end, .hz = hz });
    }
    void listsDone(uint64_t fence) { listsDone_ = fence; while (!given_.empty() && given_.front().last <= fence) given_.pop_front(); }
    // a stage of the graph's frame graphId, and the end of its stages: the graph numbers its frames itself
    void addGraph(uint64_t graphId, stagecost::Stage stage, uint64_t begin, uint64_t end, uint64_t hz) {
        if (const auto it = graph_.find(graphId); it != graph_.end() && end >= begin) add(stage, { .frame = it->second.frame, .begin = begin, .end = end, .hz = hz, .issued = it->second.at, .seen = Now100() });
    }
    // ... and a stage of it timed on another device: its ms alone
    void beside(uint64_t graphId, double ms) {
        if (const auto it = graph_.find(graphId); it != graph_.end() && ms > 0) if (const auto f = frames_.find(it->second.frame); f != frames_.end()) f->second.beside += int64_t(ms * 1e4);
    }
    void graphDone(uint64_t graphId) {
        const auto it = graph_.find(graphId);
        if (it == graph_.end()) return;
        if (const auto f = frames_.find(it->second.frame); f != frames_.end()) f->second.graphId = graphId;
        graph_.erase(it);   // only its own: the graph's samples may come out of order, an older one behind it
    }
    // every source frame before `open` has nothing left to come (no timer holds a span of it, its outputs are out): the newest one becomes the
    // block's, and each one's account is closed: closed(the graph's frame id, its account)
    template <class Closed> void publish(uint64_t open, Closed&& closed) {
        auto it = frames_.lower_bound(open);
        while (it != frames_.begin() && !(std::prev(it)->second.graphId && std::prev(it)->second.lastList <= listsDone_)) --it;
        if (it == frames_.begin()) return;
        const auto done = std::prev(it);
        order(done->second);
        clock(stagecost::Queue::Host).tie(clock(stagecost::Queue::Graph));
        Out o; o.frame = done->first; o.submit = done->second.submit; o.published = out_.published + 1; o.outside = out_.outside;
        for (const auto& [stage, s] : done->second.spans) {
            const auto queue = stagecost::kStages[stage].queue;
            const QueueClock& c = clock(queue);
            if (!c.known() || o.spans.size() >= PUSHCORE_STAGE_SPANS) continue;
            o.spans.push_back({ .stage = uint32_t(stage), .queue = uint32_t(queue), .begin100ns = c.at(s.begin), .end100ns = c.at(s.end) });
            o.seen = std::max(o.seen, s.seen);
            o.outside += double(o.spans.back().begin100ns) < double(s.issued) - c.error100() || double(o.spans.back().end100ns) > double(s.seen) + c.error100();
        }
        std::sort(o.spans.begin(), o.spans.end(), [](const auto& a, const auto& b) { return a.begin100ns != b.begin100ns ? a.begin100ns < b.begin100ns : a.end100ns > b.end100ns; });
        out_ = std::move(o);
        for (auto f = frames_.begin(); f != it; ++f) {
            const auto a = account(f->second);
            if (a.busy) ++accounts_;   // 0: no clock was read yet; closed all the same, nobody may wait for it
            total_.span += a.span; total_.busy += a.busy; total_.graph += a.graph;
            closed(f->second.graphId, a);
        }
        frames_.erase(frames_.begin(), it);
    }
    void clear() { FrameSpans fresh; fresh.accounts_ = accounts_; fresh.total_ = total_; *this = std::move(fresh); }   // a flush starts the clocks again; the sums run from open
    void write(PushCoreStats& st, std::vector<PushCoreStageSpan>& spans) const {
        st.spanFrame = out_.frame; st.spanSubmit100ns = out_.submit; st.spanSeen100ns = out_.seen;
        st.spanFrames = out_.published; st.spanOutside = out_.outside; st.spanCount = uint32_t(out_.spans.size());
        st.spanClockTied = clocks_[size_t(stagecost::Queue::Host)].tied() ? 1u : 0u;
        for (size_t q = 0; q < clocks_.size(); ++q) st.spanClockErrorMs[q] = clocks_[q].errorMs();
        spans = out_.spans;
        st.accountFrames = accounts_; st.accountSpan100ns = total_.span; st.accountBusy100ns = total_.busy; st.accountGraphBusy100ns = total_.graph;
    }

private:
    static constexpr size_t kFrames = 256;   // only a bound on memory (frames the graph never gets): the core holds far fewer frames
    struct Raw { stagecost::Stage stage; TickSpan span; };
    struct Frame { int64_t submit = 0; uint64_t graphId = 0, lastList = 0; int64_t beside = 0; std::vector<Raw> spans; std::vector<TickSpan> lists; };   // graphId: once the graph's sample is in
    struct Given { uint64_t frame = 0; int64_t at = 0; };
    struct ListRange { uint64_t after = 0, last = 0, frame = 0; };
    // the output's curve and the source repair run on the graph's queue but are not its work
    static bool graphs(stagecost::Stage s) { return stagecost::kStages[s].queue == stagecost::Queue::Graph && s != stagecost::Curve && s != stagecost::Repair; }
    pm::measure::FrameAccount account(const Frame& f) {
        std::vector<pm::measure::WorkSpan> work;
        const auto add = [&](stagecost::Queue q, const TickSpan& s, bool graph) { if (const QueueClock& c = clock(q); c.known()) work.push_back({ c.at(s.begin), c.at(s.end), graph }); };
        for (const auto& [stage, s] : f.spans) add(stagecost::kStages[stage].queue, s, graphs(stage));
        for (const TickSpan& s : f.lists) add(stagecost::Queue::Graph, s, true);
        return pm::measure::CloseAccount(std::move(work), f.beside);
    }
    // the fences order one frame's work: the deband, then the graph, then the hold compose on its pictures (the held-frame tests are not waited for)
    void order(const Frame& f) {
        const QueueClock& graph = clock(stagecost::Queue::Graph);
        int64_t first = INT64_MAX, last = INT64_MIN;
        if (graph.known()) for (const auto& [stage, s] : f.spans) if (graphs(stage)) { first = std::min(first, graph.at(s.begin)); last = std::max(last, graph.at(s.end)); }
        if (first < last) for (const auto& [stage, s] : f.spans) if (stage == stagecost::Compose || stage == stagecost::Deband) out_.outside += !clock(stagecost::Queue::Host).bound(s, stage == stagecost::Compose ? last : s.issued, stage == stagecost::Compose ? s.seen : first);
    }
    struct Out { uint64_t frame = 0, published = 0, outside = 0; int64_t submit = 0, seen = 0; std::vector<PushCoreStageSpan> spans; } out_;
    std::array<QueueClock, 2> clocks_;
    std::map<uint64_t, Frame> frames_;
    std::map<uint64_t, Given> graph_;
    std::deque<ListRange> given_;   // the lists of the source frames given to the graph, until the last of each is done
    uint64_t listsDone_ = 0, accounts_ = 0;
    pm::measure::FrameAccount total_;
};

}  // namespace pushmpc::core
