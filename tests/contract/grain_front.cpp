// Module "grain_front": the stage in front of an engine (engines/grain/front.h), no card. With a Remover that writes down what it is asked: which picture is the
// centre at the start, in a run, after a seek and once it has failed. With the processor's reference: what comes out.
#include "logic_test.h"
#include "../../engines/grain/front.h"
#include "../../engines/grain/reference.h"
#include "../../engines/portable/portable_grain.h"
#include "../support/grain_scene.h"

LOGIC_MODULE(grain_front) {
    namespace gr = pm::grain; using Before = gr::Front::Before; using logic_test::Fmt;
    constexpr uint32_t kW = 96, kH = 64; constexpr double kSome[gr::kBands] = {5, 5, 5, 5, 5, 5}, kNone[gr::kBands] = {};
    struct Notes { std::string asked; bool fails = false; };
    struct Noting final : gr::Remover {
        Notes& n; std::string because; explicit Noting(Notes& to) : n(to) {}
        bool take(int place, gr::Raw, const Centre* c) override
        {
            n.asked += c ? Fmt(" %d(%d%d%d %s)", place, c->places[0], c->places[1], c->places[2], c->work == gr::Work::Merge ? "merge" : "quiet") : Fmt(" %d", place);
            if (n.fails) because = "the card is gone";
            return !n.fails;
        }
        bool shown(gr::Shown) override { if (n.fails) because = "the card is gone"; return !n.fails; }
        const std::string& why() const override { return because; }
    };
    const std::vector<uint8_t> flat(size_t(kW) * kH, 100); auto quiet = [](const std::string&) {};
    auto in = [&](bool restart = false) { return gr::Front::In{{flat.data(), kW, kW, kH}, restart}; };
    auto is = [](Before b) { return b == Before::None ? '-' : b == Before::AsIs ? 'o' : 'c'; };
    auto front = [&](Notes& n) { return std::make_unique<gr::Front>(kW, kH, gr::kNv12, std::make_unique<Noting>(n), quiet); };
    {   // order: the centre is the picture before; none at the start or after a seek until it has both neighbours
        for (bool grain : {true, false}) { Notes n; auto f = front(n); f->pin(grain ? kSome : kNone); std::string came; for (int i = 0; i < 8; ++i) came += is(f->next(in(i == 5)));
            CHECK_EQ(came, std::string(grain ? "-occc-oc" : "-oooo-oo"));
            CHECK_EQ(n.asked, std::string(grain ? " 0 1 2(012 merge) 0(120 merge) 1(201 merge) 0 1 2(012 merge)" : " 0 1 2(012 quiet) 0(120 quiet) 1(201 quiet) 0 1 2(012 quiet)")); }
    }
    for (bool late : {false, true}) {   // it fails at a picture, or when the cleaned one is asked for: everything goes out as it came, nothing is asked again
        Notes n; auto f = front(n); f->pin(kSome); std::string came; std::vector<uint8_t> to(flat.size());
        for (int i = 0; i < 6; ++i) { if (i == 3) n.fails = true; if (late && i == 3) { CHECK(!f->cleaned({to.data(), kW})); } came += is(f->next(in())); }
        CHECK_EQ(came, std::string("-ocooo")); CHECK(f->off() && f->why() == "the card is gone");
        CHECK_EQ(n.asked, std::string(late ? " 0 1 2(012 merge)" : " 0 1 2(012 merge) 0(120 merge)"));
    }
    {   // the film's rate is seen only while it plays: what takes longer than it leaves goes off after a second of cleaned pictures, says so once, and comes back with a film that leaves the time
        struct Slow final : gr::Remover { std::string because; bool take(int, gr::Raw, const Centre*) override { return true; } bool shown(gr::Shown) override { return true; } const std::string& why() const override { return because; } double ms() const override { return 10; } };
        std::vector<std::string> said; gr::Wish w; w.on = true; w.levels = std::array<double, gr::kBands>{5, 5, 5, 5, 5, 5}; w.log = [&](const std::string& s) { said.push_back(s); }; std::string app; w.lacks = [&](const pm::live::Lack& l) { app += "[" + pm::live::LackText(l) + "]"; }; gr::StreamFront f; f.open(kW, kH, gr::kNv12, w, [](std::string&) { return std::make_unique<Slow>(); });
        std::string came; const auto play = [&](int n) { for (int i = 0; i < n; ++i) came += is(f.next(in())); return std::exchange(came, {}); }; const auto cs = [](int n) { return std::string(size_t(n), 'c'); };
        CHECK_EQ(play(40), "-o" + cs(38)); f.may(20); CHECK_EQ(play(4), cs(4)); f.may(5); CHECK_EQ(play(3), std::string("ooo")); CHECK_EQ(f.line(), "grain removal: off, " + gr::TooSlow(10, 5)); CHECK(said.size() == 2 && f.later() == 1);   // the first line: it goes out
        f.may(8); CHECK_EQ(play(2), std::string("oo")); f.may(20); CHECK_EQ(play(4), std::string("-occ")); CHECK(said.size() == 3 && f.line().rfind("grain removal: on", 0) == 0); f.may(5); CHECK_EQ(play(24), cs(22) + "oo"); CHECK_EQ(app, std::string("[GrainRemoval][GrainRemoval slow 10.0 5.0][GrainRemoval][GrainRemoval slow 10.0 5.0]"));   // and the app hears of each change, once
        app.clear(); w.levels.reset(); f.open(960, 400, gr::kNv12, w, {}); CHECK_EQ(app, std::string("[GrainRemoval size 960.0 400.0]")); f.open(kW, kH, gr::kNv12, {}, {}); CHECK(f.lack().why.empty());
        Notes n; n.fails = true; app.clear(); w.levels = std::array<double, gr::kBands>{5}; f.open(kW, kH, gr::kNv12, w, [&](std::string&) { return std::make_unique<Noting>(n); }); f.next(in()); f.next(in()); CHECK_EQ(app, std::string("[GrainRemoval][GrainRemoval failed 0.0 0.0]"));
    }
    {   // a picture of another size than it was opened for, smaller and larger: nobody reads it, it and the one before go on as they came, that is said once, and the next one that fits begins anew
        Notes n; std::vector<std::string> said; gr::Wish w; w.on = true; w.levels = std::array<double, gr::kBands>{5, 5, 5, 5, 5, 5}; w.log = [&](const std::string& s) { said.push_back(s); }; gr::StreamFront f; f.open(kW, kH, gr::kNv12, w, [&](std::string&) { return std::make_unique<Noting>(n); });
        const std::vector<uint8_t> small(size_t(kW / 2) * (kH / 2), 100), large(size_t(kW * 2) * (kH * 2), 100); std::string came; const auto fits = [&](int k) { for (int i = 0; i < k; ++i) came += is(f.next(in())); };
        fits(4); came += is(f.next({{small.data(), kW / 2, kW / 2, kH / 2}})); fits(4); came += is(f.next({{large.data(), kW * 2, kW * 2, kH * 2}})); came += is(f.next({{small.data(), kW, kW, kH / 2}})); fits(3);
        const auto told = std::count_if(said.begin(), said.end(), [](const std::string& s) { return s.find(" goes on as it came, this began with 96x64") != s.npos; });
        CHECK_EQ(came, std::string("-occ" "o" "-occ" "oo" "-oc")); CHECK_EQ(n.asked, std::string(" 0 1 2(012 merge) 0(120 merge) 0 1 2(012 merge) 0(120 merge) 0 1 2(012 merge)"));
        CHECK_MSG(told == 1 && !f.line().rfind("grain removal: on", 0) && f.lack().why.empty(), "said %d times, %s", int(told), f.line().c_str());
    }
    // the meter's tiles out of normal memory: 8 bit as it is, the others as 10-bit codes
    for (const auto& [store, up] : {std::pair{gr::kNv12, 0}, {gr::kP010, 0}, {gr::StorageOf(10), 0}, {gr::StorageOf(12), 2}}) {
        const size_t bytes = gr::SampleBytes(store); std::vector<uint8_t> from(size_t(kW) * kH * bytes);
        for (size_t k = 0; k < size_t(kW) * kH; ++k) { const uint16_t v = uint16_t((k % 200 << up) << store.shift); std::memcpy(&from[k * bytes], &v, bytes); }
        gr::MemoryTiles t(store); pushmpc::grainmeter::Layout l{kW, kH, t.sample(), true}; t.Make(l, 2); t.picture = {from.data(), kW * bytes, kW, kH}; const pushmpc::grainmeter::Box box{8, 4, 16, 8, 2, 70}; t.Copy(1, &box, 1);
        const uint8_t* data = nullptr; size_t pitch = 0; CHECK(t.Open(1, data, pitch) == pushmpc::grainmeter::Buffers::Back::Open && pitch == kW * bytes); bool same = true;
        for (size_t y = 0; y < 8; ++y) for (size_t x = 0; x < 16; ++x) { uint16_t v = 0; std::memcpy(&v, data + (70 + y) * pitch + (2 + x) * bytes, bytes); same = same && v == ((4 + y) * kW + 8 + x) % 200; }
        CHECK(same);
    }
    // the processor behind it (engines/portable/portable_grain.h): the cleaned picture is the reference's for that centre, and the same codes stored two ways come out the same
    std::vector<uint16_t> codes[2]; std::string none;
    for (const gr::Storage& store : {gr::kP010, gr::StorageOf(10)}) {
        grain_scene::Random noise{7}; std::vector<std::vector<uint16_t>> film(4, std::vector<uint16_t>(size_t(kW) * kH)); for (auto& p : film) for (uint16_t& v : p) v = uint16_t(uint32_t(500 + 8 * noise.normal()) << store.shift);
        const size_t pitch = kW * sizeof(uint16_t); auto raw = [&](size_t i) { return gr::Raw{film[i].data(), pitch, kW, kH}; };
        gr::Front f(kW, kH, store, pmvs::portable::OpenGrain(kW, kH, store, {}, none), quiet); f.pin(kSome); std::vector<uint16_t> out(film[0].size()), want(out.size());
        for (size_t i = 0; i < film.size(); ++i) if (f.next({raw(i)}) == Before::Cleaned) CHECK(f.cleaned({out.data(), pitch}));
        gr::Reference(kW, kH, store).run({raw(1), raw(2), raw(3)}, {want.data(), pitch}, gr::MakeMergeConsts(kSome, kW, kH, store), gr::Work::Merge);
        CHECK(out == want && out != film[2]); for (uint16_t& v : out) v >>= store.shift; codes[store.shift ? 0 : 1] = out;
    }
    CHECK(codes[0] == codes[1]);
}
