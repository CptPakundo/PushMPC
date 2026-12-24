// Module "stage_cost": contract check of the core's GPU cost account (engine/src/StageCost.h: the window, a frame's stages, the log line and its
// reader) and of its span block (frame_spans.h: one time for both queues). Synthetic times only; every answer is a row named by its id. The D3D11
// timer that feeds them needs a device: held_test.
#include "logic_test.h"
#include <cmath>
#include "engine/src/frame_spans.h"

namespace sc = pushmpc::stagecost;
using namespace pushmpc::core;
static constexpr int64_t kNow = 1000 * pm::measure::kSecond;
static std::string Us(double ms) { return ms < 0 ? "-" : !std::isfinite(ms) ? "inf" : std::to_string(std::llround(ms * 1000)); }
// every sample of the named stages in microseconds, sorted: "<stage> <a>/<b>" (- none)
static std::string Costs(sc::Set& s, std::initializer_list<sc::Stage> stages) {
    std::string out;
    for (const sc::Stage i : stages) {
        sc::Set::Window::Room v; const size_t n = s.of(i).window(kNow, v); std::sort(v.begin(), v.begin() + n); std::string o;
        for (size_t k = 0; k < n; ++k) if (const double x = v[k]; true) o += (o.empty() ? "" : "/") + Us(x);
        out += (out.empty() ? "" : " ") + std::string(sc::Name(i)) + " " + (o.empty() ? "-" : o);
    }
    return out;
}

LOGIC_MODULE(stage_cost) {
    const auto row = [&](const char* id, const std::string& got, const std::string& want) { logic_test::Eq(lt_counts_, got, want, id, __FILE__, __LINE__); };
    sc::Set::Window w;
    w.add(500, kNow - 25 * pm::measure::kSecond);   // older than the window's 20 s
    for (int i = 1; i <= 100; ++i) w.add(i, kNow);
    for (double no : { 0.0, -1.0, std::nan("") }) w.add(no, kNow);   // not measurements
    row("window/count-p50-p95-empty", std::to_string(w.count(kNow)) + " " + Us(w.pct(0.5, kNow)) + " " + Us(w.pct(0.95, kNow)) + " " + Us(sc::Set::Window().pct(0.5, kNow)), "100 50000 95000 -");
    sc::Set s;
    s.pushTest(1.0, 0.4, kNow); s.pushTest(0.5, -1.0, kNow); s.pushTest(0.3, 0.9, kNow);   // no mid point; one after the end: the held-frame test alone
    row("test/mid-point-splits", Costs(s, { sc::HeldTest, sc::FlashTest }), "heldTest 300/400/500 flashTest 600");
    s.pushCompose(2.0, sc::kLine | sc::kMask, kNow); s.pushCompose(1.0, sc::kWhole, kNow); s.pushCompose(0.5, 0, kNow);
    row("compose/by-what-it-carried", Costs(s, { sc::Compose, sc::ComposeLine, sc::ComposeFlash, sc::ComposeMask }), "compose 500/1000/2000 composeLine 2000 composeFlash 1000 composeMask 2000");
    row("unstaged/rest-no-span-overfull", Us(sc::Set::UnstagedMs(10, { 2, 3, -1 })) + " " + Us(sc::Set::UnstagedMs(-1, { 1 })) + " " + Us(sc::Set::UnstagedMs(4, { 3, 3 })), "5000 - 0");
    const double inside = sc::InsideMs(100, 7000, 1000, 1300, 1000000);
    row("inside/covered-apart-no-clock", Us(inside) + " " + Us(sc::InsideMs(100, 7000, 50, 80, 1000000)) + " " + Us(sc::InsideMs(100, 7000, 1000, 1300, 0)), "300 0 0");
    const sc::GuardSpan guard{ true, 1000, 1300, 1000000 };   // a cut guard of 0.3 ms inside frame generation's span
    s.pushGraph(0.12, 1.5, -1, 6.3 - inside, 0.9, -1, -1, guard, 9.0, kNow);
    s.pushGraph(0.10, 1.7, 0.2, 6.2, 1.0, -1, -1, {}, 7.0, kNow);   // the stages fill the span: 0 is a measurement
    s.pushNext({ 1.1, 1.3, -1, -1, -1, -1 }, kNow);                  // a 3x group
    row("graph/stages-rest-and-guard", std::to_string(s.graphFrames(kNow)) + " " + Costs(s, { sc::Flow, sc::FgBatch, sc::FgNext, sc::VideoHdr, sc::Unstaged, sc::CutGuard }),
        "2 flow 200 fgBatch 6000/6200 fgNext 1100/1300 videoHdr - unstaged 0/1080 cutGuard 300");
    sc::Set nofg; nofg.pushGraph(0.1, 1.5, -1, -1, -1, -1, -1, guard, 3.0, kNow);
    row("graph/guard-without-fg", Costs(nofg, { sc::Unstaged, sc::CutGuard }), "unstaged 1100 cutGuard 300");
    // the passes that hold a logo or a subtitle: one before frame generation (1000 .. 7000), two inside it, one on a clock that is not its own
    sc::Set held; sc::HoldSpans holds; holds.at.push({ sc::Subtitle, 100, 600, 1000000 }); holds.at.push({ sc::Logo, 2000, 2200, 1000000 }); holds.at.push({ sc::Subtitle, 2200, 2500, 1000000 });
    held.pushGraph(-1, 1.0, -1, 6.0 - holds.inside(1000, 7000, 1000000), -1, -1, -1, {}, 8.0, kNow, holds);
    row("graph/holds-apart", Costs(held, { sc::FgBatch, sc::Logo, sc::Subtitle, sc::Unstaged }) + " " + Us(holds.inside(1000, 7000, 999)), "fgBatch 5500 logo 200 subtitle 800 unstaged 500 0");
    const std::string line = s.line("every 5 s", 0.31, 0.42, 64, kNow);   // the harness parses this text
    row("line/text", line, "stage cost (every 5 s; GPU ms per event over the last 20 s, p50/p95/n): color 0.100/0.120/2, sr 1.500/1.700/2, flow 0.200/0.200/1, fgBatch 6.000/6.200/2,"
        " fg1 0.900/1.000/2, videoHdr -/-/0, unstaged 0.000/1.080/2, heldTest 0.400/0.500/3, flashTest 0.600/0.600/1, compose 1.000/2.000/3, composeLine 2.000/2.000/1,"
        " composeFlash 1.000/1.000/1, composeMask 2.000/2.000/1, repair -/-/0, fgNext 1.100/1.300/2, curve -/-/0, deband 0.310/0.420/64, cutGuard 0.300/0.300/1, grainBack -/-/0");
    std::string back; for (const auto& [name, p] : sc::ParseLine(line)) back += name + " " + Us(p.p50) + "/" + Us(p.p95) + "/" + std::to_string(p.n) + " ";
    row("line/read-back", back, "color 100/120/2 compose 1000/2000/3 composeFlash 1000/1000/1 composeLine 2000/2000/1 composeMask 2000/2000/1 cutGuard 300/300/1 deband 310/420/64 fg1 900/1000/2"
        " fgBatch 6000/6200/2 fgNext 1100/1300/2 flashTest 600/600/1 flow 200/200/1 heldTest 400/500/3 sr 1500/1700/2 unstaged 0/1080/2 ");
    {
        sc::GroupCosts run; sc::Set live; std::deque<double> hand; sc::ParkByK park;
        const auto swap = [&](sc::Parked& p) { std::swap(run, p.costs); std::swap(live, p.stage); std::swap(hand, p.handout); };
        const auto say = [&](int64_t now) { return std::to_string(run.costReduced.count(now)) + " " + Us(run.costReduced.pct(0.5, now)) + " " + std::to_string(live.of(sc::Sr).count(now)) + " " + std::to_string(hand.size()) + " | "; };
        for (int i = 0; i < 6; ++i) { run.costReduced.add(4, kNow); live.time(sc::Sr, 1, kNow); }
        hand.assign(3, 1.0); constexpr int64_t kS = pm::measure::kSecond; std::string got;
        park.Flip(2, 3, kNow + 5 * kS, swap); got += say(kNow + 5 * kS); run.costReduced.add(9, kNow + 6 * kS);
        park.Flip(3, 2, kNow + 60 * kS, swap); got += say(kNow + 74 * kS) + say(kNow + 76 * kS);   // 5 s old when set aside: 19 s, then 21 s
        park.Flip(2, 3, kNow + 76 * kS, swap); got += say(kNow + 76 * kS);
        row("parked/keeps-its-age", got, "0 - 0 0 | 6 4000 6 3 | 4 4000 0 3 | 1 9000 0 0 | ");
    }
    s.clear();
    row("clear/and-another-line", std::to_string(s.graphFrames(kNow)) + " " + Costs(s, { sc::Color }) + " " + std::to_string(sc::ParseLine("hold compose (3 pairs): color 0.1/0.2/3").size()), "0 color - 0");
    // one frame's spans: a part inside its stage (or that stage's stage) and another queue's work may overlap
    const PushCoreStageSpan ok[] = { { .stage = sc::Color, .queue = 0, .begin100ns = 10, .end100ns = 20 }, { .stage = sc::FgBatch, .queue = 0, .begin100ns = 20, .end100ns = 60 }, { .stage = sc::Fg1, .queue = 0, .begin100ns = 20, .end100ns = 30 }, { .stage = sc::FgNext, .queue = 0, .begin100ns = 30, .end100ns = 60 }, { .stage = sc::Compose, .queue = 1, .begin100ns = 25, .end100ns = 70 }, { .stage = sc::CutGuard, .queue = 0, .begin100ns = 21, .end100ns = 23 } };
    PushCoreStageSpan bad[6]; std::copy(std::begin(ok), std::end(ok), bad); bad[1].begin100ns = 19;
    row("spans/fits", SpanFault(ok, 6, 0, 70, 0), "");
    row("spans/cross-on-one-queue", SpanFault(bad, 6, 0, 70, 0), "two spans cross on one queue");
    row("spans/before-the-submit", SpanFault(ok, 6, 11, 70, 0), "outside the frame's time");
    row("spans/after-it-was-seen", SpanFault(ok, 6, 0, 69, 0), "outside the frame's time");
    // two queues of one GPU at 1 MHz, the host's offset known only from the CPU's times: deband on the host, colour on the graph, frame 7
    const auto clocks = [](int64_t hostOffset) {
        FrameSpans f; pm::measure::Account account; PushCoreStats st{}; std::vector<PushCoreStageSpan> spans;
        f.clock(sc::Queue::Graph).calibrated(1000, 1000000, 50000);   // QPC = tick x 10 + 40000
        f.arrived(7, 49000); f.given(1, 7);
        f.add(sc::Deband, { .frame = 7, .begin = 1000, .end = 1100, .hz = 1000000, .issued = 10000 + hostOffset - 300, .seen = 11000 + hostOffset + 5000 });
        const uint64_t at = uint64_t(hostOffset - 28500) / 10;   // the graph's colour stage: 150 ticks
        f.addGraph(1, sc::Color, at, at + 150, 1000000); f.submitted(7, 4, 6); f.beside(1, 0.03); f.graphDone(1);
        std::string closed; const auto close = [&](uint64_t id, const pm::measure::FrameAccount& a) { closed += " account " + std::to_string(id) + " " + std::to_string(a.graph) + "/" + std::to_string(a.busy); };
        f.publish(7, account, close); f.write(st, spans); std::string out = std::to_string(st.spanCount);   // published too early: a timer still holds something of frame 7
        f.addList(4, at, at + 9000, 1000000); f.addList(5, at, at + 200, 1000000); f.listsDone(5);   // fence 4: the frame before, not this one's
        f.publish(8, account, close); f.write(st, spans); out += " " + std::to_string(st.spanCount) + closed;   // its last list is still to come
        f.addList(6, at + 300, at + 320, 1000000); f.listsDone(6); f.publish(8, account, close); f.write(st, spans); out += " " + std::to_string(st.spanFrame) + (st.spanClockTied ? " tied" : " apart") + " error " + Us(st.spanClockErrorMs[1]);
        for (const PushCoreStageSpan& s : spans) out += std::string(" ") + sc::Name(int(s.stage)) + " " + std::to_string(s.begin100ns) + "-" + std::to_string(s.end100ns);
        return out + closed;
    };
    row("clocks/one-offset-fits", clocks(40000), "0 0 7 tied error 50 deband 50000-51000 color 51500-53000 account 1 2500/3500");
    row("clocks/outside-the-bounds", clocks(90000), "0 0 7 apart error 40 deband 100100-101100 color 101500-103000 account 1 2500/3500");   // the middle of the bounds, half their gap as the error
    // no clock was ever read, and the graph's samples come out of order: both frames close, in order, so their timing samples go
    // out: an empty account, also where another device's ms alone is known
    FrameSpans blind; pm::measure::Account account; std::string out;
    for (uint64_t i : { 1, 2 }) { blind.arrived(6 + i, 49000); blind.given(i, 6 + i); }
    for (uint64_t i : { 2, 1 }) { blind.addGraph(i, sc::Color, 10 * i, 10 * i + 5, 1000000); if (i == 2) blind.beside(i, 0.002); blind.graphDone(i); }
    blind.publish(9, account, [&](uint64_t id, const pm::measure::FrameAccount& a) { out += std::to_string(id) + " " + std::to_string(a.busy) + " "; });
    row("account/no-clock-out-of-order", out, "1 0 2 0 ");
    // more passes than a frame can hold: it closes without an account and is counted, and the frame after it is measured
    FrameSpans many; out.clear(); many.clock(sc::Queue::Graph).calibrated(1000, 1000000, 50000);
    for (uint64_t i : { 1, 2 }) { many.arrived(i, 0); many.given(i, i); for (uint64_t k = 0; k < (i == 1 ? 200 : 3); ++k) many.addGraph(i, sc::Color, 10 * k, 10 * k + 5, 1000000); many.graphDone(i); }
    many.publish(3, account, [&](uint64_t id, const pm::measure::FrameAccount& a) { out += std::to_string(id) + " " + std::to_string(a.busy) + " "; });
    row("account/too-many-passes", out + std::to_string(account.untimedPasses()), "1 0 2 150 1");
}
