// Module "grain_stage": grain removal in front of an engine whose pictures lie in normal memory (engines/grain/stage.h), as the two kinds of host have it: behind the
// VapourSynth pipeline (cleaned.h) and behind mpv's module (grain_backend.h). A made-up engine writes down which picture it gets, with which number, date and planes,
// and a made-up Remover adds one code to the luma of the centre: so a picture cleaned shows by its luma, and one that came too late, twice or not at all by its number.
#include "logic_test.h"
#include <deque>
#include <map>
#include "../../routes/mpv/engine/forward_backend.h"
#include "../../routes/mpv/engine/grain_backend.h"
#include "../../routes/vapoursynth/src/cleaned.h"

namespace {
namespace gr = pm::grain; using logic_test::Fmt;
constexpr int kW = 64, kH = 32;

// the centre's luma, one code up; fails from the given take on
struct Marker final : gr::Remover {
    int& failAt; int taken = 0; std::vector<uint8_t> raw[kPlaces], made; std::string because;
    explicit Marker(int& at) : failAt(at) {}
    bool take(int place, gr::Raw p, const Centre* c) override
    {
        if (++taken > failAt) { because = "the card is gone"; return false; }
        raw[place].resize(size_t(kW) * kH); for (int y = 0; y < kH; ++y) std::memcpy(&raw[place][size_t(y) * kW], static_cast<const uint8_t*>(p.data) + size_t(y) * p.pitch, kW);
        if (c) { made = raw[c->places[1]]; for (uint8_t& v : made) ++v; }
        return true;
    }
    bool shown(gr::Shown to) override { for (int y = 0; y < kH; ++y) std::memcpy(static_cast<uint8_t*>(to.data) + size_t(y) * to.pitch, &made[size_t(y) * kW], kW); return true; }
    const std::string& why() const override { return because; }
};
template <class Stage> void Open(Stage& stage, int& failAt, bool clean = false)
{
    gr::Wish wish; wish.on = true; wish.levels.emplace(); wish.levels->fill(clean ? 0 : 5);
    stage.size(kW, kH, gr::kNv12); stage.front.open(kW, kH, gr::kNv12, wish, [&](std::string&) { return std::make_unique<Marker>(failAt); });
}
uint8_t Luma(int64_t s) { return uint8_t(10 + 2 * s); }   // even: an odd one is a cleaned one
uint8_t Chroma(int64_t s) { return uint8_t(100 + s); }

// ---- behind the pipeline: x2, room for one source picture's outputs, as NVIDIA's engine has it
struct View { const uint8_t* data[3] = {}; ptrdiff_t stride[3] = {}; int width = 0, height = 0, bits = 8; };
struct Rig {
    struct Engine final : pmvs::Backend<int> {
        Rig& r; std::vector<pmvs::Out<int>> made; int64_t last = -9;
        explicit Engine(Rig& rig) : r(rig) {}
        bool CanSubmit() override { return made.empty(); }
        bool Submit(int64_t s, int64_t pts, bool disc, std::string& err) override
        {
            View v; if (!CanSubmit()) { err = "no room"; return false; } if (!r.clean.Picture(s, v)) { err = "no picture"; return false; }
            const uint8_t y = v.data[0][size_t(v.stride[0]) * (kH - 1) + kW - 1];
            r.got += Fmt(" %d%s%s", int(s), y == Luma(s) ? "" : y == Luma(s) + 1 ? "c" : "?", v.data[1][0] == Chroma(s) && v.data[0][0] == y ? "" : "!");
            if (!disc && last == s - 1) made.push_back({ r.pipe.GridOf().Pts(s - 1, 1), true, 0 });
            made.push_back({ pts, false, y }); last = s; return true;
        }
        bool Poll(uint32_t, std::vector<pmvs::Out<int>>& out, std::string&) override { out.insert(out.end(), made.begin(), made.end()); made.clear(); return true; }
        bool Flush(std::string&) override { made.clear(); last = -9; return true; }
        void Release(int) override {}
    } engine{ *this };
    pmvs::Cleaned<int, View> clean; pmvs::Pipeline<int> pipe; std::map<int64_t, std::vector<uint8_t>> film; std::string got, shown; int failAt = 1 << 30;
    Rig(int64_t frames, int64_t known, bool on)
    {
        clean.engine = &engine; pipe.Init(2, known, 400000); pipe.Reset();
        clean.source = [this, frames](int64_t s, View& v) {
            if (s >= frames) return false;
            auto& p = film[s]; p.assign(size_t(kW) * kH * 3 / 2, Chroma(s)); std::fill_n(p.begin(), size_t(kW) * kH, Luma(s));
            v = { { p.data(), p.data() + kW * kH, p.data() + kW * kH * 5 / 4 }, { kW, kW / 2, kW / 2 }, kW, kH, 8 }; return true; };
        if (on) Open(clean.stage, failAt);
        std::string e; pipe.SetLookahead(clean.stage.later()); clean.End(known, e);
    }
    void ask(int64_t n)   // output n: a generated one says g, a real one what its luma is
    {
        int64_t from, to; pipe.Requests(n, from, to); const auto r = pipe.Produce(n, from, clean, 200);
        const int64_t s = pipe.GridOf().Map(n).src; shown += !r.ok ? " (" + r.err + ")" : r.repeated ? " =" : n % 2 ? " g" : r.frame == Luma(s) ? " o" : r.frame == Luma(s) + 1 ? " c" : " ?";
        while (!film.empty() && film.begin()->first < clean.Oldest()) film.erase(film.begin());   // as a host lets its frames go
    }
};
}  // namespace

LOGIC_MODULE(grain_stage) {
    {   // a film from its start to its end, x2: every picture once and in order, its own colour, cleaned where it has both neighbours; the outputs' places as without
        for (const bool on : { false, true }) { Rig r(6, 6, on); for (int n = 0; n < 12; ++n) r.ask(n);
            CHECK_EQ(r.got, std::string(on ? " 0 1c 2c 3c 4c 5" : " 0 1 2 3 4 5")); CHECK_EQ(r.shown, std::string(on ? " o g c g c g c g c g o =" : " o g o g o g o g o g o =")); CHECK_EQ(r.pipe.Count().offGrid, uint64_t(0)); }
    }
    {   // the end learnt while playing (an unknown length): before its last picture is asked for, and once that waits already
        Rig early(5, 1000, true); for (int n = 0; n < 5; ++n) early.ask(n); std::string e; early.pipe.SetEnd(5); CHECK(early.clean.End(5, e)); for (int n = 5; n < 10; ++n) early.ask(n);
        CHECK_EQ(early.got, std::string(" 0 1c 2c 3c 4")); CHECK_EQ(early.shown, std::string(" o g c g c g c g o ="));
        Rig late(5, 1000, true); for (int n = 0; n < 7; ++n) late.ask(n); CHECK_EQ(late.got, std::string(" 0 1c 2c 3c")); late.pipe.SetEnd(5); CHECK(late.clean.End(5, e)); for (int n = 7; n < 10; ++n) late.ask(n);
        CHECK_EQ(late.got, std::string(" 0 1c 2c 3c 4")); CHECK_EQ(late.shown, std::string(" o g c g c g c g o ="));
    }
    {   // a seek: what waited is gone, and the first picture after it has nothing before it
        Rig r(40, 40, true); for (int n = 0; n < 6; ++n) r.ask(n); for (int n = 40; n < 46; ++n) r.ask(n);
        CHECK_EQ(r.got, std::string(" 0 1c 2c 3c 20 21c 22c 23c")); CHECK_EQ(r.shown, std::string(" o g c g c g o g c g c g"));
    }
    {   // the card goes: the film goes on, one picture later as before, and the line says why
        Rig r(6, 6, true); r.failAt = 3; for (int n = 0; n < 12; ++n) r.ask(n);
        CHECK_EQ(r.got, std::string(" 0 1c 2 3 4 5")); CHECK_EQ(r.clean.stage.front.line(), std::string("grain removal: off, the card is gone")); CHECK_EQ(r.clean.stage.later(), 1);
    }
    {   // off, or it cannot be had: nothing waits and the planes are the source's own; both are said
        gr::Stage<int> s; CHECK(s.later() == 0 && s.front.line() == "grain removal: off"); gr::Wish on; on.on = true;
        on.fps = 0.01; pmvs::gpu::OpenGrainStage(s, 1280, 720, gr::kNv12, { 1280, 720, pm::grain::ShownAs::Films() }, on); CHECK_EQ(s.front.line(), std::string("grain removal: on, strength 0.50, on the processor, still measuring the film's grain")); CHECK_EQ(s.later(), 1);   // no Vulkan in this program; a film whose rate nobody knows is not judged
        on.fps = 1e6; pmvs::gpu::OpenGrainStage(s, 1280, 720, gr::kNv12, { 1280, 720, pm::grain::ShownAs::Films() }, on); CHECK_MSG(s.front.line().rfind("grain removal: off, too slow here: ", 0) == 0 && !s.later() && pmvs::gpu::GrainBeside(on, { 1280, 720 }, { 1280, 720, pm::grain::ShownAs::Films() }).ms == 0, "%s", s.front.line().c_str()); on.fps = 0;
        pmvs::gpu::OpenGrainStage(s, 160, 90, gr::kNv12, { 160, 90, pm::grain::ShownAs::Films() }, on); CHECK_EQ(s.front.line(), std::string("grain removal: off, the grain of a picture of 160x90 cannot be measured"));
        // the host has no picture to give for it: nobody is asked who could, nothing waits, and both hear its reason
        on.back = true; std::string app; on.lacks = [&](const pm::live::Lack& l) { app += "[" + pm::live::LackText(l) + "]"; }; const gr::Wish cannot = gr::Without(on, "onCard", "they stay there"); gr::StreamFront asked; bool asks = false; asked.open(1280, 720, gr::kNv12, cannot, [&](std::string&) { asks = true; return nullptr; });
        const auto ask = pmvs::gpu::AskGrain(cannot, { 1280, 720 }, { 1280, 720, pm::grain::ShownAs::Films() }); app.clear(); pmvs::gpu::OpenGrainStage(s, 1280, 720, gr::kNv12, { 1280, 720, pm::grain::ShownAs::Films() }, cannot);
        CHECK_MSG(!asks && !s.later() && !s.front.putsBack() && app == "[GrainRemoval onCard 0.0 0.0]" && s.front.line() == "grain removal: off, they stay there" && ask.takes.ms == 0 && std::string(ask.no.kind) == "onCard" && ask.why == "they stay there", "%s; %s; asked first: %s", app.c_str(), s.front.line().c_str(), ask.why.c_str());
        Rig r(2, 2, false); View v; CHECK(r.clean.Picture(1, v) && v.data[0] == r.film[1].data());
    }
    // ---- behind mpv's module: an engine that takes no picture while an output of the one before is there (PushFlow's, Apple's), and one that has room for two (NVIDIA's)
    struct Engine final : pme::EngineBackend {
        size_t room; std::string& got; std::deque<pmeng_out_info> q; uint64_t seq = 0; std::string& ends;
        int fails = 1 << 30; bool* gone = nullptr;   // it fails from this picture on; whether it heard that it failed when it went
        Engine(size_t n, std::string& g, std::string& e) : room(n), got(g), ends(e) {}
        ~Engine() override { if (gone) *gone = failed; }
        int Submit(const pmeng_image& im, int64_t pts, uint32_t flags) override
        {
            if (q.size() >= room) return PMENG_BUSY;
            const int s = int(pts / 1000); if (s >= fails) { err = "planted"; return PMENG_ERROR; } const uint8_t y = im.data[0][im.linesize[0] * (kH - 1) + kW - 1]; const bool semi = im.fmt == PMENG_FMT_NV12;
            const bool colour = im.data[1][0] == Chroma(s) && (semi ? im.data[1][1] : im.data[2][0]) == Chroma(s) + 50;
            got += Fmt(" %s%d%s%s", flags & PMENG_SUBMIT_DISCONTINUITY ? "/" : "", s, y == Luma(s) ? "" : y == Luma(s) + 1 ? "c" : "?", colour ? "" : "!");
            q.push_back(pme::OutOf(seq++, 0, 1, 0)); return PMENG_OK;
        }
        int Peek(pmeng_out_info& i, uint32_t) override { if (q.empty()) return 0; i = q.front(); return 1; }
        int Write(const pmeng_image&) override { q.pop_front(); return PMENG_OK; }
        int Skip() override { q.pop_front(); return PMENG_OK; }
        uint32_t Pending() override { return uint32_t(q.size()); }
        int Flush() override { q.clear(); got += " flush"; return PMENG_OK; }
        int most = 0; bool Takes(int n) override { most = n; return true; }
        std::string Stats() override { return "made up"; }
        std::optional<pm::grain::ShownAs> InFront() const override { return pm::grain::ShownAs::Films(); }
        pme::Watched Film() override { return {}; }
        int Finish() override { ends += got.substr(got.rfind(' ')); return PMENG_OK; }
    };
    for (const size_t room : { size_t(1), size_t(2) }) for (const uint32_t fmt : { PMENG_FMT_YUV420P, PMENG_FMT_NV12 }) {
        std::string got, ends, outs; int failAt = 1 << 30, want = PMENG_OK; pme::GrainBackend b; b.engine = std::make_unique<Engine>(room, got, ends); Open(b.stage, failAt); pme::GrainBackend* at = &b;
        auto drain = [&] { pmeng_out_info i{}; while (at->Peek(i, 0) == 1) { outs += Fmt(" %d", int(i.source)); at->Write({}); } };
        auto put = [&](int s, uint32_t flags = 0, bool take = true) {
            constexpr int kPad = 16; std::vector<uint8_t> y(size_t(kW + kPad) * kH, Luma(s)), c(size_t(kW + kPad) * kH / 2); const bool semi = fmt == PMENG_FMT_NV12; const size_t half = c.size() / 2;
            for (size_t k = 0; k < c.size(); ++k) c[k] = uint8_t(Chroma(s) + ((semi ? k % 2 : k / half) ? 50 : 0));
            pmeng_image im{}; im.mem = PMENG_MEM_CPU; im.fmt = fmt; im.width = kW; im.height = kH; im.data[0] = y.data(); im.linesize[0] = kW + kPad; im.data[1] = c.data(); im.linesize[1] = semi ? kW + kPad : kW / 2;
            if (!semi) { im.data[2] = c.data() + half; im.linesize[2] = kW / 2; }
            int r; for (int tries = 0; (r = at->Submit(im, s * 1000, flags)) == PMENG_BUSY && tries < 3; ++tries) drain();
            CHECK_EQ(r, want); if (take && r == PMENG_OK) drain(); };
        put(0, PMENG_SUBMIT_DISCONTINUITY); for (int s = 1; s < 5; ++s) put(s, 0, s != 3);   // once the host does not look for outputs: nothing is lost
        put(8, PMENG_SUBMIT_DISCONTINUITY); put(9); put(10);                                  // a gap: the picture before it goes on as it came
        CHECK_EQ(b.Finish(), PMENG_OK); drain();
        CHECK_EQ(got, std::string(" /0 1c 2c 3c 4 /8 9c 10")); CHECK_EQ(outs, std::string(" 0 1 2 3 4 5 6 7")); CHECK_EQ(ends, std::string(" 10")); CHECK_EQ(b.Pending(), 0u);
        got.clear(); put(20, PMENG_SUBMIT_DISCONTINUITY); put(21); CHECK_EQ(b.Flush(), PMENG_OK); put(30); put(31); put(32); CHECK_EQ(got, std::string(" /20 flush 30 31c"));
        CHECK(b.Stats().find("made up; grain removal: on, strength 0.50, taken out of 5 pictures") == 0);
        // the engine behind it fails: its words come through, so the film goes on without both (pmeng.h without), it is told that it failed, and the removal of the next one starts anew
        bool gone = false; auto* const e = static_cast<Engine*>(b.engine.get()); CHECK(b.Takes(3) && e->most == 3);   // what a late film still takes reaches the engine
        e->fails = 41; e->gone = &gone; got.clear();
        put(40, PMENG_SUBMIT_DISCONTINUITY); put(41); want = PMENG_ERROR; put(42); CHECK_EQ(got, std::string(" 32 /40")); CHECK_EQ(b.err, std::string("planted"));
        { pme::GrainBackend goes; goes.engine = std::move(b.engine); goes.failed = true; } CHECK(gone);
        pme::GrainBackend next; next.engine = std::make_unique<Engine>(room, got, ends); Open(next.stage, failAt); at = &next; got.clear(); want = PMENG_OK;
        put(50); put(51); put(52); CHECK_EQ(got, std::string(" 50 51c"));
        // the removal fails in the film: who asks what the module gives hears why it does not run beside what it opened with, also where that is a side engine's module
        next.opened.multiplier = 2; std::snprintf(next.opened.lacks, sizeof(next.opened.lacks), "%s", pm::live::LackText(next.stage.front.lack()).c_str()); pmeng_output says{}; const int before = next.Describe(says); failAt = 0; put(53); put(54);
        pmeng_api side{}; side.describe = [](void* h, pmeng_output* o) { pmeng_output full = pmSized<pmeng_output>(); const int r = static_cast<pme::GrainBackend*>(h)->Describe(full); if (r == 1) pmGive(o, &full, sizeof(full)); return r; }; side.close = [](void*) {}; side.last_error = [](void*) { return ""; };
        pmeng_output over{}; const int behind = next.Describe(says), there = pme::ForwardBackend(&side, &next).Describe(over);
        CHECK_MSG(before == 0 && behind == 1 && there == 1 && says.multiplier == 2 && over.multiplier == 2 && std::string(says.lacks) == "GrainRemoval failed 0.0 0.0" && std::string(over.lacks) == says.lacks, "described %d, then %d x%u '%s', and %d x%u '%s' over there", before, behind, says.multiplier, says.lacks, there, over.multiplier, over.lacks);
    }
    {   // nobody can take it out: the app hears why, by what there is of a card, and with the figures of the one that came nearest
        using pmvs::gpu::LackOf; const pm::GrainMs none{}, long60{ .wants = 60, .left = 24 }, long30{ .wants = 30, .left = 24 }; const auto kind = [&](bool card, bool library) { return std::string(LackOf({ long60, false, card, library }).kind); };
        CHECK(kind(true, true) == "slow" && kind(false, true) == "noCard" && kind(false, false) == "noLibrary" && std::string(LackOf({ none, false, false, false }).kind) == "other");
        CHECK(pmvs::gpu::Nearer(long60, long30).wants == 30 && pmvs::gpu::Nearer(long30, long60).wants == 30 && pmvs::gpu::Nearer(none, long60).wants == 60 && pmvs::gpu::Nearer(long60, none).wants == 60);
        gr::StreamFront front; gr::Wish w; w.on = true; w.fps = 1000; std::vector<pm::live::Lack> app; w.lacks = [&](const pm::live::Lack& l) { app.push_back(l); }; pmvs::gpu::OpenGrainFront(front, 1920, 1080, gr::kNv12, { 1920, 1080, pm::grain::ShownAs::Films() }, w);
        CHECK_MSG(!front.later() && app.back().why == "slow" && app.back().takes > app.back().left && app.back().left > 0 && app.back().left <= 1, "a film of 1000 a second: %s", pm::live::LackText(app.back()).c_str());
    }
}
