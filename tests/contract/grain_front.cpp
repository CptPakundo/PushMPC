// Module "grain_front": the stage in front of an engine (engines/grain/front.h), no card. With a Remover that writes down what it is asked: which picture is the
// centre at the start, in a run, after a seek and once it has failed, and which scene the levels belong to. With the processor's reference: what comes out.
#include "logic_test.h"
#include "../../engines/grain/front.h"
#include "../../engines/grain/reference.h"
#include "../support/grain_scene.h"

LOGIC_MODULE(grain_front) {
    namespace gr = pm::grain; using Before = gr::Front::Before; using logic_test::Fmt;
    constexpr uint32_t kW = 96, kH = 64; constexpr double kSome[gr::kBands] = {5, 5, 5, 5, 5, 5}, kNone[gr::kBands] = {};
    struct Notes { std::string asked; uint32_t starts = 0; bool told = true, fails = false; };
    struct Noting final : gr::Remover {
        Notes& n; std::string because; explicit Noting(Notes& to) : n(to) {}
        bool take(int place, gr::Raw, const Centre* c) override
        {
            n.asked += c ? Fmt(" %d(%d%d%d %s%u)", place, c->places[0], c->places[1], c->places[2], c->work == gr::Work::Merge ? "merge" : "quiet", c->merge.epHost) : Fmt(" %d", place);
            if (n.fails) because = "the card is gone";
            return !n.fails;
        }
        bool shown(gr::Shown) override { if (n.fails) because = "the card is gone"; return !n.fails; }
        bool counted(gr::CutWords& w) override { w = {}; w.starts = n.starts; return !std::exchange(n.told, true); }
        void restart() override { n.asked += " seek"; }
        const std::string& why() const override { return because; }
    };
    const std::vector<uint8_t> flat(size_t(kW) * kH, 100); auto quiet = [](const std::string&) {};
    auto in = [&](bool restart = false) { return gr::Front::In{{flat.data(), kW}, restart}; };
    auto is = [](Before b) { return b == Before::None ? '-' : b == Before::AsIs ? 'o' : 'c'; };
    auto front = [&](Notes& n) { return std::make_unique<gr::Front>(kW, kH, gr::kNv12, std::make_unique<Noting>(n), quiet); };
    {   // order: the centre is the picture before; none at the start or after a seek until it has both neighbours
        for (bool grain : {true, false}) { Notes n; auto f = front(n); f->pin(grain ? kSome : kNone); std::string came; for (int i = 0; i < 8; ++i) came += is(f->next(in(i == 5)));
            CHECK_EQ(came, std::string(grain ? "-occc-oc" : "-oooo-oo"));
            CHECK_EQ(n.asked, std::string(grain ? " seek 0 1 2(012 merge0) 0(120 merge0) 1(201 merge0) seek 0 1 2(012 merge0)" : " seek 0 1 2(012 quiet0) 0(120 quiet0) 1(201 quiet0) seek 0 1 2(012 quiet0)")); }
    }
    {   // a scene start the card has counted belongs to the levels of the next picture, not to those read before it was known
        Notes n; auto f = front(n); for (int i = 0; i < 6; ++i) { if (i == 3) { n.starts = 1; n.told = false; } f->next(in()); }
        CHECK_EQ(n.asked, std::string(" seek 0 1 2(012 quiet0) 0(120 quiet0) 1(201 quiet1) 2(012 quiet1)"));
    }
    for (bool late : {false, true}) {   // it fails at a picture, or when the cleaned one is asked for: everything goes out as it came, nothing is asked again
        Notes n; auto f = front(n); f->pin(kSome); std::string came; std::vector<uint8_t> to(flat.size());
        for (int i = 0; i < 6; ++i) { if (i == 3) n.fails = true; if (late && i == 3) { CHECK(!f->cleaned({to.data(), kW})); } came += is(f->next(in())); }
        CHECK_EQ(came, std::string("-ocooo")); CHECK(f->off() && f->why() == "the card is gone");
        CHECK_EQ(n.asked, std::string(late ? " seek 0 1 2(012 merge0)" : " seek 0 1 2(012 merge0) 0(120 merge0)"));
    }
    // the meter's tiles out of normal memory: 8 bit as it is, the others as 10-bit codes
    for (const auto& [store, up] : {std::pair{gr::kNv12, 0}, {gr::kP010, 0}, {gr::StorageOf(10), 0}, {gr::StorageOf(12), 2}}) {
        const size_t bytes = gr::SampleBytes(store); std::vector<uint8_t> from(size_t(kW) * kH * bytes);
        for (size_t k = 0; k < size_t(kW) * kH; ++k) { const uint16_t v = uint16_t((k % 200 << up) << store.shift); std::memcpy(&from[k * bytes], &v, bytes); }
        gr::MemoryTiles t(store); pushmpc::grainmeter::Layout l{kW, kH, t.sample(), true}; t.Make(l, 2); t.picture = {from.data(), kW * bytes}; const pushmpc::grainmeter::Box box{8, 4, 16, 8, 2, 70}; t.Copy(1, &box, 1);
        const uint8_t* data = nullptr; size_t pitch = 0; CHECK(t.Open(1, data, pitch) == pushmpc::grainmeter::Buffers::Back::Open && pitch == kW * bytes); bool same = true;
        for (size_t y = 0; y < 8; ++y) for (size_t x = 0; x < 16; ++x) { uint16_t v = 0; std::memcpy(&v, data + (70 + y) * pitch + (2 + x) * bytes, bytes); same = same && v == ((4 + y) * kW + 8 + x) % 200; }
        CHECK(same);
    }
    // the processor behind it: the cleaned picture is the reference's for that centre, and the same codes stored two ways come out the same
    struct Processor final : gr::Remover {
        gr::Reference ref; gr::Storage st; std::vector<uint8_t> raw[kPlaces], out; std::string none; size_t pitch;
        Processor(uint32_t w, uint32_t h, const gr::Storage& s) : ref(w, h, s), st(s), out(size_t(w) * h * gr::SampleBytes(s)), pitch(size_t(w) * gr::SampleBytes(s)) {}
        bool take(int place, gr::Raw p, const Centre* c) override
        {
            const auto* b = static_cast<const uint8_t*>(p.data); raw[place].assign(b, b + out.size()); auto at = [&](int k) { return gr::Raw{raw[c->places[k]].data(), pitch}; };
            if (c) ref.run({at(0), at(1), at(2)}, {out.data(), pitch}, c->merge, c->work);
            return true;
        }
        bool shown(gr::Shown to) override { std::memcpy(to.data, out.data(), out.size()); return true; }
        bool counted(gr::CutWords& w) override { w = *ref.at<gr::CutWords>(ref.plan().cut); return true; }
        void restart() override { ref.clear(ref.plan().cut, sizeof(gr::CutWords) / sizeof(uint32_t)); }
        const std::string& why() const override { return none; }
    };
    std::vector<uint16_t> codes[2];
    for (const gr::Storage& store : {gr::kP010, gr::StorageOf(10)}) {
        grain_scene::Random noise{7}; std::vector<std::vector<uint16_t>> film(4, std::vector<uint16_t>(size_t(kW) * kH)); for (auto& p : film) for (uint16_t& v : p) v = uint16_t(uint32_t(500 + 8 * noise.normal()) << store.shift);
        const size_t pitch = kW * sizeof(uint16_t); auto raw = [&](size_t i) { return gr::Raw{film[i].data(), pitch}; };
        gr::Front f(kW, kH, store, std::make_unique<Processor>(kW, kH, store), quiet); f.pin(kSome); std::vector<uint16_t> out(film[0].size()), want(out.size());
        for (size_t i = 0; i < film.size(); ++i) if (f.next({raw(i)}) == Before::Cleaned) CHECK(f.cleaned({out.data(), pitch}));
        gr::Reference(kW, kH, store).run({raw(1), raw(2), raw(3)}, {want.data(), pitch}, gr::MakeMergeConsts(kSome, kW, kH, store), gr::Work::Merge);
        CHECK(out == want && out != film[2]); for (uint16_t& v : out) v >>= store.shift; codes[store.shift ? 0 : 1] = out;
    }
    CHECK(codes[0] == codes[1]);
}
