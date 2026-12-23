// The grain plan on a card: the shaders the core runs, through the core's executor (engine/src/stages/grain_exec.h), on Windows' software device.
//  grain_seed: the whole shift the plan finds for a neighbour = the reference in doubles (grain_meter.h phasecorr), on drawn pairs (clean stripes: as often right) and, where
//              PUSHMPC_TEST_GRAIN_TILES names them, on the reference tiles (grain.cpp: 12 pictures x 16 tiles of 512 x 512, 16-bit codes);
//              and with every level 0 the shown picture is the centre, sample for sample
//  grain_run:  what the three ways through a plan show and count, that the processor's reference (engines/grain/reference.h) shows the same within one code, and that every
//              pass of the alignment, given the same, gives the same bits. On this PC's card, at any size, with what differs: --tool grain_steps (tests/support/grain_steps.h)
// Modules of egress_contract_test.
#include "engine/tools/warp_adapter.h"
#include "engine/src/stages/grain_exec.h"
#include "logic/picture/grain_meter.h"
#include "../contract/logic_test.h"
#include "../support/grain_steps.h"
#include <cstdlib>
#include <fstream>
#include <random>

namespace {
namespace fe = pushmpc::grainmeter::ref::fe; namespace gr = pm::grain;
using pushmpc::core::GrainExec; using Microsoft::WRL::ComPtr;
constexpr int kTile = 512, kHigh = 640, kTop = std::min<int>(gr::kSeedY, kHigh - kTile);   // a picture too tall to be small (grain_tiles.h IsSd: those have no seed); its seed tile is its last kTile rows
constexpr size_t kAll = size_t(kTile) * kHigh;
using Shift = std::pair<int, int>;

// a plan for such pictures on the software device, 10-bit codes stored as P010 stores them
class Card {
public:
    explicit Card(bool share = false) {
        const auto a = WarpAdapter(); HRESULT hr = S_OK; const D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_1;
        ok = a && SUCCEEDED(D3D11CreateDevice(a.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, &fl, 1, D3D11_SDK_VERSION, &d, nullptr, &c)) && !exec.shaders(d.Get(), hr) && !exec.make(d.Get(), gr::MakePlan(kTile, kHigh, gr::kP010, share), hr);
        for (auto& h : luma) { ComPtr<ID3D11Texture2D> t; const D3D11_TEXTURE2D_DESC td{kTile, kHigh, 1, 1, DXGI_FORMAT_R16_UINT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS};
            ok = ok && SUCCEEDED(d->CreateTexture2D(&td, nullptr, &t)) && SUCCEEDED(d->CreateShaderResourceView(t.Get(), nullptr, &h.s)) && SUCCEEDED(d->CreateUnorderedAccessView(t.Get(), nullptr, &h.u)); h.r = t; }
    }
    void Run(const fe::Img& before, const fe::Img& centre, const fe::Img& after, double level, GrainExec::Work work) {
        const fe::Img* in[] = {&before, &centre, &after}; std::vector<uint16_t> v(kAll);
        for (int k = 0; k < 3; ++k) { for (size_t i = 0; i < kAll; ++i) v[i] = uint16_t(int(in[k]->v[i]) << 6); c->UpdateSubresource(luma[k].r.Get(), 0, nullptr, v.data(), kTile * 2, 0); }
        double sd[gr::kBands]; std::fill_n(sd, gr::kBands, level);
        exec.run(c.Get(), {&luma[0], &luma[1], &luma[2], &luma[3]}, gr::MakeMergeConsts(sd, kTile, kHigh, gr::kP010), work);
    }
    fe::Img Shown() {
        D3D11_TEXTURE2D_DESC td{kTile, kHigh, 1, 1, DXGI_FORMAT_R16_UINT, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ}; ComPtr<ID3D11Texture2D> t; D3D11_MAPPED_SUBRESOURCE m{}; fe::Img p{kHigh, kTile, std::vector<float>(kAll, -1.0f)};
        ok = ok && SUCCEEDED(d->CreateTexture2D(&td, nullptr, &t)); if (!ok) return p; c->CopyResource(t.Get(), luma[3].r.Get());
        ok = SUCCEEDED(c->Map(t.Get(), 0, D3D11_MAP_READ, 0, &m)); if (!ok) return p;
        for (int y = 0; y < kHigh; ++y) for (int x = 0; x < kTile; ++x) p.v[size_t(y) * kTile + x] = reinterpret_cast<const uint16_t*>(static_cast<const char*>(m.pData) + size_t(y) * m.RowPitch)[x] / 64.0f;
        c->Unmap(t.Get(), 0); return p;
    }
    template <class T> T Data(uint16_t id) {
        const D3D11_BUFFER_DESC b{sizeof(T), D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ}; ComPtr<ID3D11Buffer> t; D3D11_MAPPED_SUBRESOURCE m{}; T v{};
        ok = ok && SUCCEEDED(d->CreateBuffer(&b, nullptr, &t)); if (!ok) return v; c->CopyResource(t.Get(), exec.at(id));
        ok = SUCCEEDED(c->Map(t.Get(), 0, D3D11_MAP_READ, 0, &m)); if (ok) { std::memcpy(&v, m.pData, sizeof v); c->Unmap(t.Get(), 0); } return v;
    }
    Shift Seed(int neighbour) { const auto v = Data<std::array<int, 4>>(exec.plan().seed[neighbour]); return {v[0], v[1]}; }
    gr::ShareWords Share() { return Data<gr::ShareWords>(exec.plan().share); }
    gr::CutWords Cut() { return Data<gr::CutWords>(exec.plan().cut); }
    bool ok = false;
private:
    ComPtr<ID3D11Device> d; ComPtr<ID3D11DeviceContext> c; GrainExec exec; GrainExec::Held luma[gr::kOwn];
};

// what a pair shows: waves of every size (amplitude of the whole), grain, the step of a code, black rows above and below, waves down the picture only
struct Kind { const char* name; double waves, grain; int step, bars; bool stripes; };
constexpr Kind kKinds[] = {{"textured, 10 bit", 90, 0, 1, 0, false}, {"textured, grain, 8 bit", 90, 8, 4, 0, false}, {"weak, strong grain", 4, 8, 1, 0, false}, {"one code, light grain", 1, 2, 1, 0, false},
    {"grain alone", 0, 8, 1, 0, false}, {"clean and flat, 8-bit steps", 1.2, 0, 4, 0, false}, {"black bars, grain", 60, 5, 1, 64, false}, {"stripes, clean", 90, 0, 1, 0, true}, {"one even colour", 0, 0, 1, 0, false}};

struct Scene {
    const Kind& k; grain_scene::Waves waves;
    Scene(const Kind& kind, std::mt19937& rng) : k(kind), waves(kind.waves, kind.stripes, [&, u = std::uniform_real_distribution<double>(0, 1)]() mutable { return u(rng); }) {}
    fe::Img At(double dy, double dx, double grain, std::mt19937& rng) const {
        fe::Img p{kHigh, kTile, std::vector<float>(kAll)}; std::vector<double> v(kAll, 400.0);
        if (k.waves > 0) waves.add(v, kTile, kHigh, dy, dx);
        std::normal_distribution<double> g(0, 1);
        for (int y = 0; y < kHigh; ++y) for (int x = 0; x < kTile; ++x) { double& z = v[size_t(y) * kTile + x]; if (grain > 0) z += grain * g(rng);
            if (k.bars && (y < kTop + k.bars || y >= kHigh - k.bars)) z = 64; p.v[size_t(y) * kTile + x] = float(std::clamp(std::round(z / k.step) * k.step, 0.0, 1023.0)); }
        return p;
    }
};
// the tile the plan looks for the shift in
fe::Img SeedTile(const fe::Img& p) { return {kTile, kTile, std::vector<float>(p.v.begin() + ptrdiff_t(kTop) * kTile, p.v.begin() + ptrdiff_t(kTop + kTile) * kTile)}; }
// the processor's reference on the same three pictures: the most codes a sample is off
float FromReference(const fe::Img& before, const fe::Img& centre, const fe::Img& after, double level, const fe::Img& shown, gr::ShareWords* share = nullptr)
{
    const fe::Img* in[] = {&before, &centre, &after}; std::vector<uint16_t> v[gr::kOwn]; for (auto& p : v) p.resize(kAll);
    for (int k = 0; k < 3; ++k) for (size_t i = 0; i < kAll; ++i) v[k][i] = uint16_t(int(in[k]->v[i]) << gr::kP010.shift);
    double sd[gr::kBands]; std::fill_n(sd, gr::kBands, level); gr::Reference ref(gr::MakePlan(kTile, kHigh, gr::kP010, true), gr::kP010, 4);
    ref.run({{{v[0].data(), kTile * 2}, {v[1].data(), kTile * 2}, {v[2].data(), kTile * 2}}}, {v[3].data(), kTile * 2}, gr::MakeMergeConsts(sd, kTile, kHigh, gr::kP010), gr::Work::Merge);
    if (share) *share = *ref.at<gr::ShareWords>(ref.plan().share);
    float most = 0; for (size_t i = 0; i < kAll; ++i) most = std::max(most, std::abs(float(v[3][i] >> gr::kP010.shift) - shown.v[i])); return most;
}
// one centre of the drawn set on a device (an adapter, or null: this PC's card), step by step beside the reference, which runs `plan`; "" or what did not work
std::string Walk(IDXGIAdapter* on, const grain_scene::Scene& scene, int centre, const gr::Plan& plan, int argc, char** argv, bool silent, std::vector<grain_scene::Steps::Row>& rows)
{
    ComPtr<ID3D11Device> d; ComPtr<ID3D11DeviceContext> c; const D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_1; GrainExec exec; GrainExec::Held luma[gr::kOwn]; HRESULT hr = S_OK; const UINT w = UINT(scene.width()), h = UINT(scene.height());
    if (FAILED(D3D11CreateDevice(on, on ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &fl, 1, D3D11_SDK_VERSION, &d, nullptr, &c)) || exec.shaders(d.Get(), hr) || exec.make(d.Get(), gr::MakePlan(w, h, scene.store()), hr)) return "no device or no room";
    const DXGI_FORMAT f = gr::SampleBytes(scene.store()) == sizeof(uint16_t) ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R8_UINT;
    for (int k = 0; k < gr::kOwn; ++k) { const D3D11_TEXTURE2D_DESC td{w, h, 1, 1, f, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS}; ComPtr<ID3D11Texture2D> t; const D3D11_SUBRESOURCE_DATA from{scene.drawn(centre - 1 + std::min<int>(k, gr::kAfter)), UINT(scene.pitch()), 0};
        if (FAILED(d->CreateTexture2D(&td, &from, &t)) || FAILED(d->CreateShaderResourceView(t.Get(), nullptr, &luma[k].s)) || FAILED(d->CreateUnorderedAccessView(t.Get(), nullptr, &luma[k].u))) return "no room"; luma[k].r = t; }
    auto own = [&](uint16_t id) { return id < gr::kOwn ? luma[id].r.Get() : exec.at(id); }; const auto& res = exec.plan().res; grain_scene::Steps* all = nullptr;
    auto lines = [&](uint16_t id) { return size_t(res[id].form == gr::Form::Data ? 1 : res[id].h); };
    auto out = [&](uint16_t id, uint8_t* to) {
        ComPtr<ID3D11Resource> t; D3D11_MAPPED_SUBRESOURCE m{};
        if (res[id].form == gr::Form::Data) { const D3D11_BUFFER_DESC b{UINT(all->bytes(id)), D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ}; ComPtr<ID3D11Buffer> x; if (FAILED(d->CreateBuffer(&b, nullptr, &x))) return false; t = x; }
        else { ComPtr<ID3D11Texture2D> x, from; D3D11_TEXTURE2D_DESC td; if (FAILED(own(id)->QueryInterface(IID_PPV_ARGS(&from)))) return false; from->GetDesc(&td); td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; if (FAILED(d->CreateTexture2D(&td, nullptr, &x))) return false; t = x; }
        c->CopyResource(t.Get(), own(id)); if (FAILED(c->Map(t.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
        const size_t line = all->bytes(id) / lines(id); for (size_t y = 0; y < lines(id); ++y) std::memcpy(to + y * line, static_cast<const uint8_t*>(m.pData) + y * m.RowPitch, line);
        c->Unmap(t.Get(), 0); return true; };
    auto in = [&](uint16_t id, const uint8_t* from) { c->UpdateSubresource(own(id), 0, nullptr, from, UINT(all->bytes(id) / lines(id)), 0); return true; };
    grain_scene::Steps steps(scene, centre, plan, out, in); all = &steps; steps.options(argc, argv); steps.silent = silent; bool ok = true;
    exec.run(c.Get(), {&luma[0], &luma[1], &luma[2], &luma[3]}, scene.merge(), scene.work(), [&](const gr::Step& s) { ok = ok && steps.after(s); });
    rows = steps.rows(); if (!silent) std::printf("%s", steps.text().c_str()); return ok && steps.taken() == gr::StepsOf(plan, scene.work()).size() ? "" : "a resource could not be read back";
}
double Error(const fe::Img& a, const fe::Img& b) { double s = 0; for (size_t i = 0; i < kAll; ++i) s += double(a.v[i] - b.v[i]) * (a.v[i] - b.v[i]); return s / kAll; }
}  // namespace

LOGIC_MODULE(grain_seed) {
    Card card; CHECK(card.ok); if (!card.ok) return;
    auto same = [&](const fe::Img& before, const fe::Img& centre, const fe::Img& after) {
        card.Run(before, centre, after, 0, GrainExec::Work::Quiet); double least = 1;
        for (int n : {0, 1}) { double gap = 0; const Shift want = fe::phasecorr(SeedTile(centre), SeedTile(n ? after : before), &gap), got = card.Seed(n); least = std::min(least, gap);
            CHECK_MSG(card.ok && got == want, "the seed is %d %d, the reference %d %d (gap %.3g)", got.first, got.second, want.first, want.second, gap); }
        return least; };
    std::mt19937 rng(7); std::uniform_real_distribution<double> wide(-100, 100), close(-3, 3); using By = std::pair<double, double>;
    for (const Kind& k : kKinds) { double least = 1; bool copy = true; int right = 0, reference = 0;
        for (int i = 0; i < 6; ++i) { const Scene s(k, rng); auto& narrow = i % 2 ? close : wide; By by[2]; for (int n : {0, 1}) { by[n].first = (n ? wide : narrow)(rng); by[n].second = (n ? wide : narrow)(rng); }
            const fe::Img centre = s.At(0, 0, k.grain, rng), beside[2] = {s.At(by[0].first, by[0].second, k.grain, rng), s.At(by[1].first, by[1].second, k.grain, rng)};
            if (!k.stripes) least = std::min(least, same(beside[0], centre, beside[1]));
            // a clean picture that changes down only: most frequencies are empty but for rounding, and doubles miss the shift as well (1 pair in 100): right as often as they are
            else { card.Run(beside[0], centre, beside[1], 0, GrainExec::Work::Quiet);
                for (int n : {0, 1}) { auto hit = [&](Shift v) { return std::abs(v.first + by[n].first) <= 4 && v.second == 0; }; double gap = 0; right += hit(card.Seed(n)); reference += hit(fe::phasecorr(SeedTile(centre), SeedTile(beside[n]), &gap)); least = std::min(least, gap); } }
            copy = copy && card.Shown().v == centre.v; }
        CHECK_MSG(right >= reference, "%s: %d right, the reference %d", k.name, right, reference);
        CHECK_MSG(copy && card.ok, "%s: with every level 0 the shown picture is not the centre", k.name);
        std::printf("  %s: 12 pairs, smallest gap between the two highest peaks %.3g\n", k.name, least); }
    const char* at = std::getenv("PUSHMPC_TEST_GRAIN_TILES");
    if (!at) { logic_test::Skip(lt_counts_, "the grain seed on the reference tiles: PUSHMPC_TEST_GRAIN_TILES unset", 128); return; }
    std::ifstream f(at, std::ios::binary); constexpr size_t kOne = size_t(kTile) * kTile; std::vector<uint16_t> raw(12 * 16 * kOne); CHECK(f.read(reinterpret_cast<char*>(raw.data()), std::streamsize(raw.size() * 2)));
    auto tile = [&](int picture, int j) { const uint16_t* p = raw.data() + (size_t(picture) * 16 + j) * kOne; fe::Img all{kHigh, kTile, std::vector<float>(kAll)}; std::copy_n(p, kOne, all.v.begin() + ptrdiff_t(kTop) * kTile); return all; };
    double least = 1; for (int t = 0; t < 4; ++t) for (int j = 0; j < 16; ++j) least = std::min(least, same(tile(3 * t, j), tile(3 * t + 1, j), tile(3 * t + 2, j)));
    std::printf("  the reference tiles: 128 pairs, smallest gap %.3g\n", least);
}

LOGIC_MODULE(grain_run) {
    Card card; CHECK(card.ok); if (!card.ok) return;
    std::mt19937 rng(11); const Kind &k = kKinds[0]; const Scene s(k, rng), other(k, rng); constexpr double kGrain = 8, kPan = 5.3; constexpr uint32_t kBlocks = kTile / 16 * (kHigh / 16);
    const fe::Img clean = s.At(0, 0, 0, rng), centre = s.At(0, 0, kGrain, rng), still = s.At(0, 0, kGrain, rng), before = s.At(-1, -kPan, kGrain, rng), after = s.At(1, kPan, kGrain, rng); fe::Img cut = other.At(0, 0, kGrain, rng); for (float& v : cut.v) v = std::min(v + 200, 1023.0f);
    card.Run(before, centre, after, kGrain, GrainExec::Work::Merge); const double was = Error(centre, clean), is = Error(card.Shown(), clean);
    CHECK_MSG(is < was / 2, "a slow pan under grain of %g codes: the error against the clean picture is %.1f, was %.1f", kGrain, is, was);
    CHECK(card.Cut().active == kBlocks && card.Cut().starts == 0);
    gr::ShareWords want{}; const fe::Img merged = card.Shown(); const float most = FromReference(before, centre, after, kGrain, merged, &want); CHECK_MSG(most <= 1, "the processor's reference is %g codes off", most);
    Card counts(true); counts.Run(before, centre, after, kGrain, GrainExec::Work::Merge); const gr::ShareWords share = counts.Share(); CHECK(counts.ok && counts.Shown().v == merged.v); double level[gr::kBands], is_[gr::kBands], want_[gr::kBands];   // the share is counted beside the merge
    std::fill_n(level, gr::kBands, kGrain); gr::Amounts(level, share, 1, is_); gr::Amounts(level, want, 1, want_); uint32_t seen = 0; for (int b = 0; b < gr::kBands; ++b) { seen += share.band[b].seen;
        CHECK_MSG(std::abs(int(share.band[b].seen - want.band[b].seen)) <= 2 && std::abs(is_[b] - want_[b]) <= 1e-3 * kGrain, "share, band %d: %.4f of %u pixels, the reference %.4f of %u", b, is_[b], share.band[b].seen, want_[b], want.band[b].seen); }
    CHECK_EQ(seen, uint32_t(kAll) / (gr::math::SHARE_STEP * gr::math::SHARE_STEP));
    card.Run(cut, centre, still, kGrain, GrainExec::Work::Watch); const gr::CutWords w = card.Cut();   // nobody waits for this one: the cut counts, the shown picture stays
    CHECK_MSG(w.active == kBlocks && gr::CutTrip(w.active, w.before) && !gr::CutTrip(w.active, w.after) && w.starts == 1 && !w.open, "a cut before the centre: active %u before %u after %u, %u starts", w.active, w.before, w.after, w.starts);
    CHECK(card.Shown().v == merged.v);
    card.Run(cut, centre, still, kGrain, GrainExec::Work::Merge); CHECK(card.Shown().v == centre.v && card.Cut().starts == 2);   // at a cut the centre stays as it is
    CHECK(FromReference(cut, centre, still, kGrain, centre) == 0);
    card.Run(before, centre, after, 0, GrainExec::Work::Quiet); CHECK(card.Shown().v == centre.v && card.Cut().starts == 2);    // the count is kept from centre to centre
    CHECK(card.ok);
    // every pass alone; the control: a reference whose search has another price for a step away
    const grain_scene::Scene drawn(kTile, kHigh, gr::kP010, 5), little(720, 576, gr::kP010, 5); const gr::Plan right = gr::MakePlan(kTile, kHigh, gr::kP010), without = gr::MakePlan(720, 576, gr::kP010); gr::Plan wrong = right; const auto a = WarpAdapter();
    for (auto& b : wrong.consts) if (gr::AlignConsts g; b.size() == sizeof g) { std::memcpy(&g, b.data(), sizeof g); g.PEN *= 2; std::memcpy(b.data(), &g, sizeof g); }
    struct Case { const char* name; const grain_scene::Scene& scene; const gr::Plan& plan; size_t align, seed; bool same; };   // align, seed: so many kinds of passes run
    for (const Case& k : {Case{"the plan", drawn, right, 16, 5, true}, Case{"a small picture, no seed", little, without, 15, 0, true}, Case{"another price", drawn, wrong, 16, 5, false}}) {
        std::vector<grain_scene::Steps::Row> rows; const std::string why = Walk(a.Get(), k.scene, 2, k.plan, 0, nullptr, true, rows); CHECK_MSG(why.empty(), "%s: %s", k.name, why.c_str()); size_t ran = 0, seed = 0, off = 0; std::string names;
        for (const auto& r : rows) { seed += !std::strncmp(r.name, "Pc", 2) && r.steps > 0; if (!std::strncmp(r.name, "Ga", 2)) { ran += r.steps > 0; if (r.differ) { ++off; names += std::string(" ") + r.name; } } }
        CHECK_MSG(ran == k.align && seed == k.seed && k.same == (off == 0), "%s: %zu passes of the alignment and %zu of the seed ran, not the reference's bits:%s", k.name, ran, seed, names.c_str()); }
}

LOGIC_TOOL(grain_steps)
{
    if (argc < grain_scene::Steps::kWords) { std::printf("egress_contract_test %s\n", grain_scene::Steps::kUse); return 2; }
    const grain_scene::Scene scene(std::atoi(argv[0]), std::atoi(argv[1]), gr::StorageOf(uint32_t(std::atoi(argv[2]))), std::atof(argv[3])); std::vector<grain_scene::Steps::Row> rows;
    const std::string why = Walk(nullptr, scene, std::atoi(argv[4]), gr::MakePlan(uint32_t(scene.width()), uint32_t(scene.height()), scene.store()), argc, argv, false, rows); std::printf("%s\n", why.c_str()); return !why.empty();
}
