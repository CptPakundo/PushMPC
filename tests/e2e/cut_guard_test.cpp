// module cut_guard of egress_contract_test: the core's scene-cut guard (veyra::pipeline::CutGuard with its compiled shaders, what every frame generation method asks) on WARP.
// Films whose shots differ in the drawing and not in the light: a moving drawing, its negative, the drawing again; or two drawings of one palette, where neither light nor colour
// moves at the cut. The promise: at a cut every made picture, at 2x and at 3x, is the whole picture before the cut, also when another cut was just before; at any other pair none
// is touched, however fast the picture moves, and however little of a drawing there is in it.
#include "../contract/logic_test.h"
#include "../support/pass_gpu.h"
#include "veyra/pipeline/PushMpcCutGuard.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

using namespace pass_gpu;
namespace {
constexpr UINT W = 640, H = 360, kSize = W * 4 * H;
constexpr int kFirst = 12;       // the first cut: the guard's memory is full of the shot's own pairs by then
constexpr uint8_t kMade = 128;   // what the generator made: one grey, no picture of the film
struct Slot { int multiplier, sub; } constexpr kSlots[] = {{2, 1}, {3, 1}, {3, 2}};

// a drawing with no two places alike, so that no shift or zoom of it is its negative: soft patches of 96 pixels (16: a detailed picture), moving by three pixels a picture. As much of it lies above the
// middle grey as below, so its negative has the same light; its warm tint turns cool there
double Patch(int column, int row) { uint32_t v = uint32_t(column) * 374761393u + uint32_t(row) * 668265263u; v = (v ^ (v >> 13)) * 1274126177u; return double((v ^ (v >> 16)) & 255u); }
enum class Flat { No, Disc, Lines };   // instead of the drawing a plain ground, on it one bright disc going to and fro, or lines of words rolling up (a disc is too little drawing for a likeness)
struct Picture { int at; bool negative = false; double light = 1; int shot = 0, patch = 96; Flat flat = Flat::No; int ground = 0; double left = 0; uint32_t ahead = 0; bool told = true; };   // at: how far the drawing has moved; shot: which drawing of the palette; patch: also the disc's radius; left: the share of the picture, from its left edge, that still shows drawing 0
void Draw(const Picture& p, uint8_t* rgba) {
    if (p.flat != Flat::No) {
        const int way = 3 * p.at % (2 * int(W)), cx = way < int(W) ? way : 2 * int(W) - way, cy = 100 + p.at % 160;
        for (int y = 0; y < int(H); ++y) for (int x = 0; x < int(W); ++x, rgba += 4) {
            const int v = y + 3 * p.at;
            const bool on = p.flat == Flat::Disc ? (x - cx) * (x - cx) + (y - cy) * (y - cy) < p.patch * p.patch : v % 40 < 12 && x > 160 && x < 480 && x % 12 < 8 && Patch(x / 12, v / 40) > 90;
            rgba[0] = rgba[1] = rgba[2] = uint8_t(on ? 235 : p.ground); rgba[3] = 255;
        }
        return;
    }
    constexpr int kTint = 20; const int kPatch = p.patch;
    for (int y = 0; y < int(H); ++y) for (int x = 0; x < int(W); ++x, rgba += 4) {
        const int u = x + 3 * p.at, c = u / kPatch, r = y / kPatch + (x < p.left * W ? 0 : 100 * p.shot); const double fx = double(u % kPatch) / kPatch, fy = double(y % kPatch) / kPatch;
        const double v = std::lerp(std::lerp(Patch(c, r), Patch(c + 1, r), fx), std::lerp(Patch(c, r + 1), Patch(c + 1, r + 1), fx), fy);
        const double warm = 28 + 0.78 * v, luma = p.negative ? 255 - warm : warm, tint = p.negative ? -kTint : kTint;
        rgba[0] = uint8_t(p.light * (luma + tint)); rgba[1] = uint8_t(p.light * luma); rgba[2] = uint8_t(p.light * (luma - tint)); rgba[3] = 255;
    }
}

struct Film {   // the guard run over a film as a graph runs it: each real picture tested against the one before, then the hold over every slot of the pair
    Gpu g; Buffer in, made, out[std::size(kSlots)], kept; ComPtr<ID3D12Resource> real[2], slot[std::size(kSlots)];
    bool ok = false; std::vector<uint8_t> memory;   // what the guard remembered after each pair of the last film: its state but for the flags, the count of cuts and the trace
    Film() {
        ok = g.create() && in.create(g.device.Get(), W, H, true) && made.create(g.device.Get(), W, H, true);
        const auto texture = [&] { auto t = ok ? veyra::pipeline::makeTexture(g.device.Get(), W, H, DXGI_FORMAT_R8G8B8A8_UNORM, false) : nullptr; ok = ok && t; return t; };
        for (auto& t : real) t = texture();
        for (auto& t : slot) t = texture();
        for (auto& b : out) ok = ok && b.create(g.device.Get(), W, H, false);
        ok = ok && kept.create(g.device.Get(), 512, 1, false);
        if (ok) std::memset(made.mem, kMade, kSize);
    }
    // cuts: the pictures before which the guard must see one. The faults, "" = none
    std::string run(const std::vector<Picture>& pictures, std::initializer_list<int> cuts) {
        veyra::pipeline::CutGuard guard;
        if (!ok || !guard.initialize(g.device.Get(), W, H, DXGI_FORMAT_R8G8B8A8_UNORM, true, "cut_guard")) return "no WARP device, or the guard did not start";
        std::string faults; std::vector<uint8_t> before(kSize); memory.clear(); size_t measured = 0;
        for (int k = 0; k < int(pictures.size()); ++k) {
            const unsigned parity = unsigned(k) & 1u;
            const bool cut = std::find(cuts.begin(), cuts.end(), k) != cuts.end();
            ID3D12GraphicsCommandList* const list = g.list.Get(); ID3D12Resource *const a = real[1 - parity].Get(), *const b = real[parity].Get();
            std::vector<uint8_t> now(kSize); Draw(pictures[size_t(k)], now.data()); std::memcpy(in.mem, now.data(), kSize);
            if (!g.begin()) return "the device is gone";
            Copy(g, in, b, true);
            g.states.transition(list, a, D3D12_RESOURCE_STATE_COPY_SOURCE); g.states.transition(list, b, D3D12_RESOURCE_STATE_COPY_SOURCE);
            if (pictures[size_t(k)].told) guard.next({pictures[size_t(k)].ahead, 1000 + k});
            guard.captureAndTest(list, b, parity, k > 0);
            D3D12_RESOURCE_BARRIER state{}; state.Transition = {guard.results(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_PREDICATION, D3D12_RESOURCE_STATE_COPY_SOURCE};
            list->ResourceBarrier(1, &state); list->CopyBufferRegion(kept.r.Get(), 0, guard.results(), 0, guard.kResultBytes); std::swap(state.Transition.StateBefore, state.Transition.StateAfter); list->ResourceBarrier(1, &state);
            for (size_t s = 0; s < std::size(kSlots); ++s) {
                Copy(g, made, slot[s].Get(), true); g.states.transition(list, slot[s].Get(), D3D12_RESOURCE_STATE_COPY_DEST);
                guard.holdOnCut(list, slot[s].Get(), a, parity);
                Copy(g, out[s], slot[s].Get(), false);
            }
            g.states.transition(list, a, D3D12_RESOURCE_STATE_COMMON); g.states.transition(list, b, D3D12_RESOURCE_STATE_COMMON);
            if (!g.run()) return "the device is gone";
            guard.submitted(g.fence.Get(), g.value, uint64_t(k) + 1);
            if (k && guard.answer(uint64_t(k) + 1) != int(cut)) faults += "; picture " + std::to_string(k) + (cut ? ": its cut not held" : ": held");
            for (size_t s = 0; k && s < std::size(kSlots); ++s)
                if (std::memcmp(out[s].mem, cut ? before.data() : made.mem, kSize))
                    faults += "; picture " + std::to_string(k) + " at " + std::to_string(kSlots[s].multiplier) + "x, slot " + std::to_string(kSlots[s].sub) + (cut ? ": not the picture before the cut" : ": touched");
            for (const auto& [from, to] : {std::pair{64, 928}, std::pair{1152, int(guard.kResultBytes)}}) memory.insert(memory.end(), kept.mem + from, kept.mem + to);
            for (const auto& s : guard.takeSeen(8)) {   // B's own mean light (the guard looks at single places, between which thin lines slip), and no pair twice or under another's time
                double sum = 0; for (size_t i = 0; i < now.size(); i += 4) sum += 54 * now[i] + 183 * now[i + 1] + 19 * now[i + 2];
                ++measured; if (s.time != 1000 + k || (pictures[size_t(k)].flat == Flat::No && std::fabs(s.light - sum / 256 / (W * H) / 255) > 0.02)) faults += "; picture " + std::to_string(k) + ": measured as " + std::to_string(s.time) + ", light " + std::to_string(s.light);
            }
            before = std::move(now);
        }
        if (measured != size_t(std::count_if(pictures.begin() + 1, pictures.end(), [](const Picture& p) { return p.told; }))) faults += "; " + std::to_string(measured) + " pairs measured";
        return faults;
    }
};
}  // namespace

LOGIC_MODULE(cut_guard) {
    if (!logic_test::Option("part").empty()) return logic_test::Skip(lt_counts_, "the guard is the base's, which this build leaves out");
    Film film;
    struct { int apart; bool still, seen; const char* what; } const kRows[] = {
        {1, false, false, "nothing of the new shot is known yet: read as a cut, lasting fast motion would be held again and again"},
        {2, false, true, "the new shot has moved once"}, {4, false, true, "a short shot"}, {6, false, true, "as long as the guard remembers"}, {12, false, true, "longer"},
        {3, true, true, "a drawing shown three times"}, {12, true, true, "a still shot"},
    };
    for (const auto& row : kRows) {
        std::vector<Picture> shown;
        for (int k = 0; k < kFirst + row.apart + 8; ++k) { const bool between = k >= kFirst && k < kFirst + row.apart; shown.push_back({between && row.still ? kFirst : k, between}); }
        const std::string faults = row.seen ? film.run(shown, {kFirst, kFirst + row.apart}) : film.run(shown, {kFirst});
        CHECK_MSG(faults.empty(), "two cuts %d pictures apart, %s (%s)%s", row.apart, row.still ? "a held picture between them" : "a moving shot between them", row.what, faults.c_str());
    }
    std::vector<Picture> fade;   // into black and out of it: a pair with a black picture has no drawing to compare, so it is measured against the cut just before, as ever
    for (int k = 0; k < kFirst; ++k) fade.push_back({k});
    for (const double light : {1.0, 1.0, 0.3, 0.1, 0.0, 0.0, 0.0, 0.0, 0.05, 0.12, 0.2, 0.3}) fade.push_back({int(fade.size()), fade.size() < size_t(kFirst) + 6, light});
    const std::string faults = film.run(fade, {kFirst});
    CHECK_MSG(faults.empty(), "a fade into black and out of it soon after a cut%s", faults.c_str());
    // two drawings of one palette, and what must not be taken for them: 42 of 640 columns a picture is more than the likeness looks for, so it falls there as at a cut
    struct { double light; int step; bool cut; const char* what; } const kLike[] = {
        {1.0, 1, true, "two shots of one palette, bright"}, {0.2, 1, true, "two shots of one palette, dark"}, {1.0, 14, false, "a slow picture that starts to race"}, {0.2, 14, false, "the same in the dark"},
    };
    for (const auto& row : kLike) {
        std::vector<Picture> shown;
        for (int k = 0; k < kFirst + 10; ++k) shown.push_back({k < kFirst ? k : kFirst + (k - kFirst + 1) * row.step, false, row.light, row.cut && k >= kFirst, 16});
        const std::string wrong = row.cut ? film.run(shown, {kFirst}) : film.run(shown, {});
        CHECK_MSG(wrong.empty(), "%s%s", row.what, wrong.c_str());
    }
    // the light falls and a part of the drawing stays: the same shot in another light from a likeness of 0.40 on, a cut below it. Where the film was read ahead (1) 0.30 is enough, and a pair it is
    // sure of (2) is a cut however much stays; that word is for its own pair alone (at: which one has it, the others 1), and the guard remembers what it would have without one
    struct { double left; uint32_t word; int at; bool cut; const char* what; } const kLights[] = {
        {0.37, 0, 0, true, "a little less than the same shot has in common"}, {0.41, 0, 0, false, "a little more"},
        {0.37, 1, 0, false, "a little less, read ahead"}, {0.27, 1, 0, true, "less than is enough there"}, {0.37, 2, 0, true, "a little less, surely a cut"}, {0.6, 2, 0, true, "much more, surely a cut"},
        {0.27, 2, 0, true, "a cut in any case"}, {0.37, 2, -1, false, "the word is for the pair before"}, {0.37, 2, 1, false, "the word is for the pair after"}, {0.6, 2, 5, false, "the word is for a moving pair"},
        {0.6, 3, -1, false, "the word is for the pair before, and of this one nothing is said"} };   // 3: the word 2, and the guard is told of no other pair
    for (const auto& row : kLights) {
        std::vector<Picture> shown;
        for (int k = 0; k < kFirst + 10; ++k) { Picture one{k}; one.patch = 16; if (k >= kFirst) one.light = 0.4, one.shot = 1, one.left = row.left; const bool its = k == kFirst + row.at; if (row.word) one.ahead = its ? std::min(row.word, 2u) : row.word == 3 ? 0 : 1, one.told = its || row.word != 3; shown.push_back(one); }
        const std::string wrong = row.cut ? film.run(shown, {kFirst}) : film.run(shown, {});
        CHECK_MSG(wrong.empty(), "another light, %s%s", row.what, wrong.c_str());
        if (!row.word) continue;
        const auto with = film.memory; for (Picture& one : shown) one.ahead = 0;
        film.run(shown, {kFirst}); CHECK_MSG(with == film.memory && !with.empty(), "another light, %s: the guard remembers the word", row.what);
    }
    // something small that moves on a plain ground: little to go by, and no cut. The fast lines go 9 of 360 rows a picture, 0.6 screens a second: from 0.8 on lines that
    // enter and leave at the edge read as bars that come and go, and the bar rule holds some of those pairs, as it did before the score had likeness
    struct { Flat flat; int ground, radius, step, rest; const char* what; } const kFlats[] = {
        {Flat::Disc, 0, 14, 4, 0, "a small light crossing black"}, {Flat::Disc, 0, 60, 14, 0, "a large one, fast"}, {Flat::Disc, 0, 60, 14, kFirst, "one that starts up out of stillness"},
        {Flat::Disc, 128, 60, 14, 0, "the same on grey"}, {Flat::Lines, 0, 0, 1, 0, "credits rolling on black"}, {Flat::Lines, 0, 0, 3, 0, "credits, far faster than real ones"},
    };
    for (const auto& row : kFlats) {
        std::vector<Picture> shown;
        for (int k = 0; k < 2 * kFirst; ++k) { Picture one{std::max(0, k - row.rest) * row.step}; one.patch = row.radius; one.flat = row.flat; one.ground = row.ground; shown.push_back(one); }
        const std::string wrong = film.run(shown, {});
        CHECK_MSG(wrong.empty(), "%s%s", row.what, wrong.c_str());
    }
}
