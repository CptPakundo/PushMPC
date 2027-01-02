// Module "live_cost": contract of logic/measure/live_cost.h, the one place for what a portable engine's pictures cost: from a trial's figure and
// the times of films to the count DecidePortable gives at each open, and what of it other films and other processes read. Injected times: no clock, no
// engine, no GPU, no disk. Which figures of a key count is the store's contract (cost_store.cpp).
#include "logic_test.h"
#include <functional>
#include <memory>
#include <random>
#include <utility>
#include <vector>
#include "../../logic/auto/portable_k.h"
#include "../../logic/measure/live_cost.h"
#include "../../engines/gpu/gpu_cost.h"
#include "../../platform/store/engine_trial.h"   // the trial of a key

namespace {
struct Cost {
    double pair = 0, gen = 0;
    static const std::array<double Cost::*, 2> kCosts;
    enum Stage { Pair, Gen, kStages };
    static constexpr pm::measure::Work kWork[kStages] = { { pm::measure::element::Flow }, { pm::measure::element::FgNext } };
    static Cost OfStages(const std::array<double, kStages>& ms) { return { ms[Pair], ms[Gen] }; }
};
inline constexpr std::array<double Cost::*, 2> Cost::kCosts = { &Cost::pair, &Cost::gen };
struct WithHud {   // a pair of two stages, the lock's update being one
    double pair = 0, gen = 0;
    static const std::array<double WithHud::*, 2> kCosts;
    enum Stage { Pair, Gen, Hud, kStages };
    static constexpr pm::measure::Work kWork[kStages] = { { pm::measure::element::Flow }, { pm::measure::element::FgNext }, { pm::measure::element::Logo } };
    static WithHud OfStages(const std::array<double, kStages>& ms) { return { ms[Pair] + ms[Hud], ms[Gen] }; }
};
inline constexpr std::array<double WithHud::*, 2> WithHud::kCosts = { &WithHud::pair, &WithHud::gen };
using Store = pm::measure::EngineCosts<Cost>;
pm::measure::EngineKey Key(int n) { return { { "card", "test", "push.portable", std::to_string(n), 0, 1920, 1080, 1920, 1080 }, "driver 1" }; }
const pm::measure::EngineKey kKey = Key(1);

// 24 fps at 1080p on a 240 Hz screen that follows the pictures: x10 at most, 35.4 ms a source frame
pm::PortablePlan PlanOn(const pm::PortableCosts& c, int smoother = 0)
{
    pm::PortableFacts f{ smoother, 24, 240, 1080, 1, false, -1, false, c.pairMs, c.genMs }; f.guess = c.guess; f.off = c.off; f.here = c.here;
    return pm::DecidePortable({ f, pm::policy::Current().def, pm::kRouteMpvCpu });
}
pm::PortableCosts Known(Store& s) { const auto c = s.Have(kKey); return c ? pm::PortableCosts{ c->pair, c->gen } : pm::PortableCosts::Unknown(); }
int Open(Store& s) { return PlanOn(Known(s)).k; }   // what a player's open does: it reads
double Try(Store& s, const pm::measure::EngineKey& key, const Cost& c) { const auto is = s.Try(key, [&] { return std::optional(c); }); return is ? is->gen : 0; }
int64_t g_at = 0;   // the films' clock: 24 pictures a second, whoever plays
constexpr int kCold = 48;   // pictures of a film's first two seconds: they teach nothing
void Play(Store::Film& f, const Cost& c, int pictures, const std::function<double()>& noise = [] { return 1.0; }) { for (int i = 0; i < pictures; ++i) { g_at += pm::measure::kSecond / 24 + 1; f.Add(Cost::Pair, c.pair * noise(), g_at); f.Add(Cost::Gen, c.gen * noise(), g_at); } }
// a PC: its disk, its battery, and what who looks for other programs finds in each stretch (none: nobody looks); before: the first look knows what was before it
struct Pc {
    pm::measure::StoredCosts disk; uint32_t state = 0; std::vector<uint32_t> finds; bool before = false; int looks = 0; int64_t now = 0;
    struct Look : pm::measure::OtherPrograms {
        explicit Look(Pc& p) : pc(p) {}
        bool Ask(int64_t upTo) override { said = Said{ upTo, n ? pc.finds[size_t(n - 1) % pc.finds.size()] : pc.before ? pc.finds[0] : 0 }; ++n; ++pc.looks; return true; }
        std::optional<Said> Take() override { return std::exchange(said, std::nullopt); }
        Pc& pc; int n = 0; std::optional<Said> said;
    };
    pm::measure::CostHome home()
    {
        return { [this] { return disk; }, [this](const pm::measure::CostHome::Change& c) { c(disk); }, [this]() -> std::unique_ptr<pm::measure::OtherPrograms> { if (finds.empty()) return nullptr; return std::make_unique<Look>(*this); },
                 [this] { return state; }, [this] { return ++now; } };
    }
};
}  // namespace

LOGIC_MODULE(live_cost) {
    // An engine that enlarges what it shows (row_cost.h ShownMs): the film's own picture counts as the made ones do. Auto's goes where not even the film's own fit with it, or no added one
    // does; what more of them are worth against it the preset's list says (upscale.level and fg.multiplier). One chosen by hand stays, and the count makes room. 35.4 ms a picture at 24, a screen
    // that follows
    {
        const auto plan = [](const char* preset, const pm::PortableCosts& c, double hz, int smoother, bool phases) { pm::PortableFacts f{ smoother, 24, hz, 1080, 1, true, 0, phases }; f.Take(c); return pm::DecidePortable({ f, preset, pm::kRouteCapture }); };
        const auto by = [](double ms, double spare = 0, double off = 1) { return pm::ShownMs{ ms, off, off > 1, false, true, spare }; };   // Auto's
        struct Out { int k; bool on, every = false; bool operator==(const Out&) const = default; };
        const struct { const char* id; double pair, gen; pm::ShownMs e; double hz; int smoother; bool phases; Out visuals, smoothness; } rows[] = {
            { "room for all of it", 10, 2, by(3), 48, 0, false, { 2, true }, { 2, true } }, { "x2 only without it, for the film's own picture is enlarged too", 14, 4, by(11), 48, 0, false, { 2, false }, { 2, false } },
            { "... by hand it stays, and x2 goes", 14, 4, { 11 }, 48, 0, false, { 1, true }, { 1, true } }, { "no x2 either way: it costs nobody a picture", 40, 5, by(11), 48, 0, false, { 1, true }, { 1, true } },
            { "the film's own pictures do not fit", 40, 5, by(36), 48, 0, false, { 1, false }, { 1, false } }, { "a count of the user's", 14, 4, by(11), 48, 2, false, { 2, false }, { 2, false } }, { "both the user's", 14, 4, { 11 }, 48, 2, false, { 2, true }, { 2, true } },
            { "no added pictures wanted", 14, 4, by(11), 48, PM_SMOOTHER_OFF, false, { 1, true }, { 1, true } }, { "... and too slow for that", 14, 4, by(36), 48, PM_SMOOTHER_OFF, false, { 1, false }, { 1, false } },
            { "five of a picture", 5, 1, by(3), 120, 0, false, { 5, true }, { 5, true } }, { "four with it, five without", 5, 1, by(6), 120, 0, false, { 4, true }, { 5, false } }, { "... by an estimate that may be off twice", 5, 1, by(3, 0, 2), 120, 0, false, { 4, true }, { 5, false } },
            { "every refresh its own", 5, 1, by(3), 120, 0, true, { 1, true, true }, { 1, true, true } }, { "... only without it", 5, 1, by(6), 120, 0, true, { 4, true }, { 1, false, true } },
            { "at the limit", 14, 4, by(8.6), 48, 0, false, { 2, true }, { 2, true } }, { "... it went before: a tenth has to be free", 14, 4, by(8.6, 0.1), 48, 0, false, { 2, false }, { 2, false } }, { "... and is", 14, 4, by(6.9, 0.1), 48, 0, false, { 2, true }, { 2, true } } };
        for (const char* preset : { "visuals", "smoothness" }) for (const auto& r : rows) {
            const pm::PortablePlan p = plan(preset, { .pairMs = r.pair, .genMs = r.gen, .each = { r.e } }, r.hz, r.smoother, r.phases); const Out is{ p.k, p.each.enlarge.on, p.mode == pm::PortablePlan::EveryRefresh };
            CHECK_MSG(is == (preset == std::string("smoothness") ? r.smoothness : r.visuals), "enlarging, %s, %s: x%d, %s%s", r.id, preset, is.k, is.on ? "on" : "off", is.every ? ", every refresh" : "");
        }
        const auto line = plan("", { .pairMs = 10, .genMs = 2, .each = { { 3 } } }, 48, 0, false); CHECK_MSG(line.costMs == 18 && line.why.find("enlarging each of them 3.0 ms") != line.why.npos, "%.1f ms: %s", line.costMs, line.why.c_str());

        // a film at the limit whose figure moves a little: its picture changes size once and not at every seek
        pmvs::gpu::LeftOut went; const pm::measure::CostKey key{ "card", "vulkan" }; int moves = 0; bool was = true;
        for (int seek = 0; seek < 10; ++seek) {
            const bool on = plan("", { .pairMs = 14, .genMs = 4, .each = { by(seek % 2 ? 8.9 : 8.5, went.Spare(key)) } }, 48, 0, false).each.enlarge.on;
            moves += on != was; was = on; went.Now(key, !on);
        }
        CHECK_MSG(moves == 1 && went.Spare({ "another", "vulkan" }) == 0, "ten seeks, %d changes", moves);
    }
    // an engine that shows an ordinary film in HDR: as on the core it is no step of a preset. It stays, and the added pictures make room; Auto's goes where not even the film's own keep up with it,
    // one switched on by hand never; enlarging by Auto goes before it
    {
        const auto by = [](double ms, double spare = 0, double off = 1) { return pm::ShownMs{ ms, off, off > 1, false, true, spare }; }; struct Out { int k; bool on, every = false, larger = false; bool operator==(const Out&) const = default; };
        const struct { const char* id; double pair, gen; pm::ShownMs hdr; double hz; int smoother; bool phases; Out want; pm::ShownMs enlarge = {}; } rows[] = {
            { "room for all of it", 10, 2, by(3), 48, 0, false, { 2, true } }, { "the added pictures make room", 14, 4, by(11), 48, 0, false, { 1, true } }, { "four with it, five without", 5, 1, by(6), 120, 0, false, { 4, true } },
            { "an estimate that may be off twice", 5, 1, by(3, 0, 2), 120, 0, false, { 4, true } }, { "not even the film's own pictures", 14, 4, by(36), 48, 0, false, { 2, false } }, { "... by an estimate that may be off twice: a film has to say it", 14, 4, by(60, 0, 2), 48, 0, false, { 1, true } }, { "... too much by any", 14, 4, by(72, 0, 2), 48, 0, false, { 2, false } }, { "... by hand it stays", 14, 4, { 36 }, 48, 0, false, { 1, true } },
            { "a count of the user's", 14, 4, by(11), 48, 2, false, { 2, true } }, { "no added pictures wanted", 14, 4, by(11), 48, PM_SMOOTHER_OFF, false, { 1, true } }, { "... and too slow for that", 14, 4, by(36), 48, PM_SMOOTHER_OFF, false, { 1, false } },
            { "every refresh its own", 5, 1, by(3), 120, 0, true, { 1, true, true } }, { "... only without it", 5, 1, by(6), 120, 0, true, { 4, true } }, { "at the limit", 14, 4, by(33), 48, 0, false, { 1, true } }, { "... it went before: a tenth has to be free", 14, 4, by(33, 0.1), 48, 0, false, { 2, false } },
            { "enlarging goes before it", 14, 4, by(20), 48, 0, false, { 1, true }, by(20) }, { "both fit", 5, 1, by(3), 48, 0, false, { 2, true, false, true }, by(3) },
            { "beside enlarging of the user's", 14, 4, by(20), 48, 0, false, { 1, false, false, true }, { 20 } }, { "... by hand both stay", 14, 4, { 20 }, 48, 0, false, { 1, true, false, true }, { 20 } } };
        for (const char* preset : { "visuals", "smoothness" }) for (const auto& r : rows) {
            pm::PortableFacts f{ r.smoother, 24, r.hz, 1080, 1, true, 0, r.phases }; f.Take({ .pairMs = r.pair, .genMs = r.gen, .each = { r.enlarge, r.hdr } }); const pm::PortablePlan p = pm::DecidePortable({ f, preset, pm::kRouteCapture });
            const Out is{ p.k, p.each.hdr.on, p.mode == pm::PortablePlan::EveryRefresh, p.each.enlarge.on }; CHECK_MSG(is == r.want, "HDR, %s, %s: x%d, %s%s%s; %s", r.id, preset, is.k, is.on ? "on" : "off", is.every ? ", every refresh" : "", is.larger ? ", enlarged" : "", p.why.c_str());
        }
        // Colour vision assist, the user's own, over each shown picture: added pictures, enlarging by Auto and HDR by Auto go before it, in every preset; it stays where not even the film's own pictures keep up with it, and the plan says that they do not
        struct Seen { int k; bool on, hdr = false, larger = false; bool operator==(const Seen&) const = default; };
        const struct { const char* id; double ms; Seen want; pm::ShownMs hdr = {}, enlarge = {}; } assisted[] = { { "room for all of it", 3, { 2, true } }, { "the added pictures make room", 11, { 1, true } }, { "not even the film's own pictures", 36, { 1, true } },
            { "Auto's HDR goes before it", 20, { 1, true }, by(20) }, { "Auto's enlarging goes before it", 20, { 1, true }, {}, by(20) }, { "HDR by hand, room for one: both stay", 20, { 1, true, true }, { 20 } }, { "HDR by hand, room for both", 10, { 1, true, true }, { 20 } } };
        for (const char* preset : { "visuals", "smoothness" }) for (const auto& r : assisted) {
            pm::PortableFacts q{ 0, 24, 48, 1080, 1, true, 0, false }; q.Take({ .pairMs = 12, .genMs = 4, .each = { r.enlarge, r.hdr, { r.ms } } }); const pm::PortablePlan p = pm::DecidePortable({ q, preset, pm::kRouteCapture });
            const Seen is{ p.k, p.each.vision.on, p.each.hdr.on, p.each.enlarge.on }; CHECK_MSG(is == r.want && p.each.vision.fits == (r.ms + r.hdr.ms * is.hdr < 35), "the assist, %s, %s: x%d, %s%s%s; %s", r.id, preset, is.k, is.on ? "on" : "off", is.hdr ? ", HDR" : "", is.larger ? ", enlarged" : "", p.why.c_str());
        }
        pm::PortableFacts f{ 0, 24, 48, 1080, 1, true, 0, false }; f.Take({ .pairMs = 10, .genMs = 2, .each = { .hdr = { 3 } } }); const auto line = pm::DecidePortable({ f, "", pm::kRouteCapture }); CHECK_MSG(line.costMs == 18 && line.why.find("HDR for each of them 3.0 ms") != line.why.npos, "%.1f ms: %s", line.costMs, line.why.c_str());
        // what is said of it: Auto's by what the film's own picture leaves beside all of the user's own, grain put back too; of the user's own that the film does not keep up
        const auto beside = [&](const pm::PortableCosts& takes) { pm::PortableFacts q{ 0, 24, 48, 1080, 1, true, 0, false }; q.Take(takes); return pm::DecidePortable({ q, "", pm::kRouteCapture }); };
        const auto autos = beside({ .pairMs = 14, .genMs = 4, .each = { { 20 }, by(20) } }), hand = beside({ .pairMs = 14, .genMs = 4, .each = { { 20 }, { 20 } } }), grain = beside({ .pairMs = 14, .genMs = 4, .grain = { .ms = 5, .back = { 12 }, .byHand = true }, .each = { .hdr = by(20) } }), byDefault = beside({ .pairMs = 14, .genMs = 4, .grain = { .ms = 5, .back = { 12 } }, .each = { .hdr = by(20) } }), room = beside({ .pairMs = 14, .genMs = 4, .grain = { .ms = 5, .back = { 6 }, .byHand = true }, .each = { .hdr = by(20) } });
        CHECK_MSG(!autos.each.hdr.on && std::abs(autos.each.hdr.leftMs - (autos.budgetMs - 20)) < 1e-6 && hand.each.hdr.on && !hand.each.hdr.fits && !hand.each.enlarge.fits && std::abs(hand.each.hdr.leftMs - (hand.budgetMs - 20)) < 1e-6, "beside enlarging of the user's: Auto's HDR %s, %.1f ms left; by hand %s", autos.each.hdr.on ? "on" : "off", autos.each.hdr.leftMs, hand.each.hdr.fits ? "in time" : "late, and said so");
        CHECK_MSG(!grain.each.hdr.on && std::abs(grain.each.hdr.leftMs - (grain.budgetMs - 17)) < 1e-6 && room.each.hdr.on, "beside grain the user takes out and puts back: HDR %s, %.1f ms left; with less of it %s", grain.each.hdr.on ? "on" : "off", grain.each.hdr.leftMs, room.each.hdr.on ? "on" : "off");
        CHECK_MSG(byDefault.each.hdr.on && std::abs(byDefault.each.hdr.leftMs - byDefault.budgetMs) < 1e-6, "beside grain that a default takes out: HDR %s, %.1f ms left", byDefault.each.hdr.on ? "on" : "off", byDefault.each.hdr.leftMs);
        using namespace pmvs::gpu; const char* card = "NVIDIA GeForce RTX 4060"; const pm::Extent uhd{ 3840, 2160 }; const auto at = [&](bool onCard) { return FirstLast(0x10DE, card, uhd, onCard, true, false); };   // through normal memory: the way there too, in 10 bit whatever the film has
        CHECK(at(true).ms > 0 && std::abs(at(false).ms - at(true).ms - FirstCosts(0x10DE, card, 3840, 2160).genMs) < 1e-9 && at(false).guess && at(false).off >= 2);
    }
    // what enlarging takes: beside the film's own picture as much as one of the finished size; two steps: the further pass by the core's own price (methods.h SrCost); this card's own error once it made plain pictures
    {
        using namespace pmvs::gpu; const char* card = "NVIDIA GeForce RTX 4060"; const pm::Extent hd{ 1920, 1080 }, uhd{ 3840, 2160 }, sd{ 854, 480 }, out{ 3840, 2158 };
        const auto plain = FirstCosts(0x10DE, card, 1920, 1080), finished = FirstCosts(0x10DE, card, 3840, 2160); const auto e = FirstEnlarge(0x10DE, card, hd, uhd, pm::Upscaler::Nis);
        const auto by = ByThisCard(e, plain, { 3, plain.genMs / 2, true }); const auto steps = [&](pm::Extent via) { return FirstEnlarge(0x10DE, card, sd, out, pm::Upscaler::Fsr, via).ms; };
        CHECK(std::abs(plain.genMs + e.ms - finished.genMs) < 1e-9 && e.guess && e.off > 1 && !e.here && std::abs(by.ms - e.ms / 2) < 1e-9 && by.guess && by.here);
        CHECK(steps({ 1810, 1018 }) > steps({}) && std::abs((steps({ 1810, 1018 }) - steps({})) / (steps(out) - steps({})) - 1810.0 * 1018 / (3840.0 * 2158)) < 1e-6);

        // its figures: a film without added pictures leaves one; other sizes are reckoned by the finished picture; one in doubt counts for the PC as it is now, and later only where no quiet one says less
        using Larger = pm::measure::EngineCosts<EnlargeCost>; const auto at = [](int w, int h, int ow, int oh) { return pm::measure::EngineKey{ { "card", "vulkan", "nis", "8bit", 0, w, h, ow, oh }, "driver 1" }; };
        const auto film = [](Larger& s, const pm::measure::EngineKey& k, double ms) { Larger::Film f(s, k); for (int i = 0; i < 1500; ++i) { g_at += pm::measure::kSecond / 24 + 1; f.Add(EnlargeCost::Enlarge, ms, g_at); } };
        const auto says = [](Larger& s, const pm::measure::EngineKey& k) { const auto is = s.Stands(k); return is ? is->reckoned ? -is->cost.ms : is->cost.ms : 0; };   // below 0: from other sizes
        const auto big = at(1920, 1080, 3840, 2160), small = at(1280, 720, 3840, 2160); const uint32_t quiet = pm::measure::kWatched, busy = quiet | pm::measure::kLoaded;
        Pc pc; pc.finds = { quiet }; { Larger s(pc.home()); film(s, big, 8); CHECK(says(s, big) == 8); } Larger next(pc.home());
        CHECK_MSG(says(next, big) == 8 && says(next, small) == -8 && std::abs(says(next, at(1920, 1080, 2560, 1440)) + 8 / 2.25) < 1e-9 && says(next, at(720, 400, 5000, 5000)) != 0, "by size: %.2f, %.2f, %.2f", says(next, big), says(next, small), says(next, at(1920, 1080, 2560, 1440)));
        pc.finds = { busy }; { Larger s(pc.home()); film(s, small, 20); CHECK_MSG(says(s, small) == 20, "a busy PC, the same process: %.1f", says(s, small)); } Larger later(pc.home()); CHECK_MSG(says(later, small) == -8, "... another one: %.1f", says(later, small));
        // 1080 lines to 4K on one card, on a quiet PC and a full one (seen on an RTX 5090): the wrong figure never outlives the right one, whichever came first
        for (const bool wrongFirst : { false, true }) {
            Pc one; const auto tried = [&](double ms, uint32_t others) { auto h = one.home(); h.beside = [others] { return std::function<uint32_t()>([others] { return others; }); }; Larger s(h); s.Try(big, [&] { return std::optional(EnlargeCost{ ms }); }); };
            tried(wrongFirst ? 5.23 : 1.14, wrongFirst ? busy : quiet); tried(wrongFirst ? 1.14 : 5.23, wrongFirst ? quiet : busy); Larger s(one.home()); CHECK_MSG(says(s, big) == 1.14, "a busy PC's figure %s: %.2f", wrongFirst ? "first" : "last", says(s, big));
        }
        Pc blind; { Larger s(blind.home()); film(s, big, 8); film(s, small, 20); } Larger after(blind.home()); CHECK_MSG(says(after, small) == 20, "where nobody can tell its own figure stands: %.1f", says(after, small));
    }
    // an open tries nothing. An empty store: the processor makes no frames, a card's first estimate counts with its doubt above x2, and the line says so;
    // a stored figure has its own count, a slow one none; a count the user set stays
    {
        Store s, slow; const auto first = pmvs::gpu::FirstCosts(0x10DE, "NVIDIA GeForce RTX 5090", 1920, 1080), older = pmvs::gpu::FirstCosts(0x10DE, "NVIDIA GeForce RTX 3060", 3840, 2160);
        const auto has = [](const std::string& line, const char* words) { return line.find(words) != line.npos; };
        CHECK(Open(s) == 1 && has(PlanOn(Known(s)).why, "not measured on this PC yet") && PlanOn(Known(s), 4).k == 4);
        CHECK(first.guess && PlanOn(first).k == 10 && 2 * (first.pairMs + 9 * first.genMs) < 35.4 && has(PlanOn(first).why, "a first estimate, not measured on this PC yet") && PlanOn(first, 4).k == 4);
        // twice 12 + 2 (k - 1) ms in 35.4: x3, measured all ten; twice 17 + 2 fits no x2, but the last added picture stays where the plain figure fits
        CHECK(PlanOn({ 12, 2, true, 2 }).k == 3 && PlanOn({ 12, 2 }).k == 10 && PlanOn({ 17, 2, true, 2 }).k == 2);
        CHECK(older.pairMs > 5 * first.pairMs && older.genMs > 5 * first.genMs && PlanOn(older).k == 1);
        CHECK(Try(s, kKey, { 2, 2 }) == 2 && Open(s) == 10 && !has(PlanOn(Known(s)).why, "first estimate") && Try(slow, kKey, { 30, 30 }) == 30 && Open(slow) == 1);
    }
    // a trial 5 times too slow or too fast, then normal pictures: the next open has the count of the pictures
    const struct { const char* id; Cost trial, film; int first, next; } rows[] = {
        { "trial 5 times too slow", { 10, 10 }, { 2, 2 }, 3, 10 }, { "trial 5 times too fast", { 2, 2 }, { 10, 10 }, 10, 3 }, { "a busy stretch: x1 afterwards", { 6, 6 }, { 30, 30 }, 5, 1 } };
    for (const auto& r : rows) {
        Store s; Try(s, kKey, r.trial);
        const int first = Open(s);
        { Store::Film f(s, kKey); Play(f, r.film, 240); }
        const int next = Open(s);
        logic_test::Report(lt_counts_, first == r.first && next == r.next, r.id, __FILE__, __LINE__, "(x" + std::to_string(first) + ", then x" + std::to_string(next) + ")");
    }

    // 20 % noise on every time, the trials' too, at costs where a hair decides between two counts (x5 or x6, x1 or x2): from the first film on, whose
    // figure replaces the trial's, one count in all opens. Without the band it flips
    for (const double band : { pm::measure::kCostBand, 1.0 }) for (const double ms : { 5.9, 17.7 }) {
        if (band == 1.0 && ms > 10) continue;   // from x1 no film brings it back: nothing to flip
        std::mt19937 gen(12); std::uniform_real_distribution<double> d(0.8, 1.2);
        int flips = 0, files = 0;
        for (; files < 20; ++files) {
            Store s({}, { .store = { .band = band } }); const Cost film{ ms, ms }; int was = 0;
            for (int open = 0; open < 10; ++open) {
                if (!open) { std::array<double, 2> t{}; pm::measure::WarmMedian(3, [&](std::array<double, 2>& x) { x = { film.pair * d(gen), film.gen * d(gen) }; return true; }, t); Try(s, kKey, { t[0], t[1] }); }
                const int k = Open(s); flips += was && k != was; if (was) was = k;
                if (k > 1) { Store::Film f(s, kKey); Play(f, film, 2 * kCold + 12 + 100 * open, [&] { return d(gen); }); }
                if (k > 1 && !was) was = Open(s);
            }
        }
        logic_test::Report(lt_counts_, band > 1 ? flips == 0 : flips > 0, band > 1 ? "noise of 20 % flips nothing" : "without the band it flips", __FILE__, __LINE__, "(" + std::to_string(ms) + " ms a step: " + std::to_string(flips) + " flips in " + std::to_string(files) + " films' 10 opens)");
    }

    // inside a film every decision has the open's count, however long it plays; the film's end is what moves it
    for (const bool endsInside : { false, true }) {
        Store s; Try(s, kKey, { 10, 10 }); const int open = Open(s); int moved = 0;
        auto f = std::make_unique<Store::Film>(s, kKey);
        for (int part = 0; part < 20; ++part) {
            Play(*f, { 2, 2 }, 480);
            if (endsInside && part == 10) f = std::make_unique<Store::Film>(s, kKey);
            moved += Open(s) != open;
        }
        logic_test::Report(lt_counts_, (moved > 0) == endsInside, endsInside ? "a film that ends moves it" : "no change inside a film", __FILE__, __LINE__, "(" + std::to_string(moved) + " moves)");
    }

    // the Vulkan engine's rule (gpu_cost.h): a trial's three pictures and a film of the same work cost the same, whichever side is the slower one;
    // the processor's work 5 times slower raises the cost (the GPU's time alone would not), a faster processor than the GPU does not lower it
    {
        using Gpu = pmvs::gpu::GpuCalibration;
        std::mt19937 gen(12); std::uniform_real_distribution<double> d(0.8, 1.2);
        const auto cost = [&](int pictures, double host) {
            pm::measure::Account t;
            for (int i = 0; i < pictures; ++i) for (size_t k = 0; k < Gpu::kStages; ++k) t.time(Gpu::kWork[k].what, (k < Gpu::Host ? 1 : host) * d(gen), i, Gpu::kWork[k].side);
            return pm::measure::CostOf<Gpu>(t, 1, pictures).cost;
        };
        const auto alike = [](double a, double b) { return a > 0 && a <= b * pm::measure::kCostBand && b <= a * pm::measure::kCostBand; };
        const auto same = [&](const Gpu& a, const Gpu& b) { return alike(a.meMs, b.meMs) && alike(a.genMs, b.genMs); };
        for (const double host : { 0.1, 0.5, 2.5 }) {
            std::array<double, 2> t{};
            pm::measure::WarmMedian(3, [&](std::array<double, 2>& x) { const Gpu c = cost(1, host); x = { c.meMs, c.genMs }; return true; }, t);
            logic_test::Report(lt_counts_, same({ t[0], t[1], true }, cost(480, host)), "a trial costs what a film costs", __FILE__, __LINE__, "(the processor's part " + std::to_string(host) + ")");
        }
        const Gpu quick = cost(480, 0.1), even = cost(480, 0.5), slow = cost(480, 2.5);
        CHECK(same(quick, even) && slow.meMs > 2 * even.meMs && slow.genMs > 2 * even.genMs);
    }

    // a trial, for who measures beside no film: a failed one is no cost
    Store s; const auto read = [&](int key) { const auto c = s.Have(Key(key)); return c ? c->gen : 0; };
    CHECK(!s.Try(Key(1), [] { return std::optional<Cost>(); }) && Try(s, Key(1), { 0, 0 }) == 0 && read(1) == 0 && Try(s, Key(1), { 1, 1 }) == 1 && read(1) == 1 && read(2) == 0);
    // too few pictures teach nothing, nor do those of the cold seconds; a film of a key that was never tried gives its cost; a test's cost stays
    { Store::Film f(s, kKey); Play(f, { 9, 9 }, kCold + 46); } CHECK(read(1) == 1);
    { Store::Film f(s, Key(4)); Play(f, { 99, 99 }, kCold); Play(f, { 7, 7 }, 50); } CHECK(read(4) == 7);
    s.Give(Key(5), { 3, 3 }); { Store::Film f(s, Key(5)); Play(f, { 9, 9 }, 480); } CHECK(read(5) == 3 && Try(s, Key(5), { 9, 9 }) == 3);
    // a film that ends before the second look: the first one saw its cold seconds alone, which is no stretch of it
    { Pc pc; pc.finds = { pm::measure::kWatched }; pc.before = true; Store a(pc.home()); { Store::Film f(a, kKey); Play(f, { 99, 99 }, kCold); Play(f, { 3, 3 }, 60); } CHECK(Known(a).genMs == 3 && pc.looks == 1); }
    // the median of the last 20 s: a busy stretch under half of them moves nothing, what plays at the end counts
    { Store::Film f(s, Key(6)); Play(f, { 1, 1 }, 2000); Play(f, { 5, 5 }, 200); } CHECK(read(6) == 1);
    { Store::Film f(s, Key(7)); Play(f, { 1, 1 }, 2000); Play(f, { 5, 5 }, 300); } CHECK(read(7) == 5);

    // what another process reads (a Store each, one disk). Two looks round a stretch of 20 s: a film of 62 s has the cold ones, then three stretches
    const uint32_t quiet = pm::measure::kWatched, busy = quiet | pm::measure::kLoaded;
    const struct { const char* id; std::vector<uint32_t> finds; uint32_t state; std::array<double, 3> ms; double here, there; } films[] = {
        { "nobody looks: the last 20 s", {}, 0, { 9, 9, 3 }, 3, 3 }, { "a quiet stretch counts, not the busy ones round it", { busy, quiet, busy }, 0, { 9, 3, 9 }, 3, 3 },
        { "a busy PC: this process alone", { busy }, quiet, { 9, 9, 9 }, 9, 2 }, { "a busy PC, nobody looked at the trial: in doubt both, the film's counts", { busy }, 0, { 9, 9, 9 }, 9, 9 }, { "on battery: this process alone", {}, pm::measure::kBattery, { 9, 9, 9 }, 9, 0 } };
    for (const auto& x : films) {
        Pc pc; pc.finds = x.finds; pc.state = x.state;
        Store a(pc.home());
        const double tried = Try(a, kKey, { 2, 2 });
        { Store::Film f(a, kKey); Play(f, { 99, 99 }, kCold); for (const double ms : x.ms) Play(f, { ms, ms }, 482); }
        pc.state = 0;
        Store b(pc.home()); const auto at = [](Store& p) { const auto c = p.Have(kKey); return c ? c->gen : 0; };
        const double here = at(a), there = at(b);
                logic_test::Report(lt_counts_, tried == 2 && here == x.here && there == x.there && pc.looks <= 4, x.id, __FILE__, __LINE__,
                           "(here " + std::to_string(here) + ", there " + std::to_string(there) + ", " + std::to_string(pc.looks) + " looks)");
    }
    // a slow film (two pictures a second) and one that stood still for a minute: no stretch of 20 s has 48 pictures, the film has. A stage that ran and has too few
    // times: no cost, the others alone would read as a cheap engine; one that never ran is none of it
    {
        const auto film = [&](double fps, int pictures, int stillAt, int hudEvery) {
            Pc pc; pc.finds = { quiet }; { pm::measure::EngineCosts<WithHud> s(pc.home()); pm::measure::EngineCosts<WithHud>::Film f(s, kKey);
                for (int i = 0; i < pictures; ++i) { g_at += int64_t(pm::measure::kSecond / fps); if (i == stillAt) g_at += 60 * pm::measure::kSecond; f.Add(0, 4, g_at); f.Add(1, 3, g_at); if (hudEvery && i % hudEvery == 0) f.Add(2, 2, g_at); } }
            pm::measure::EngineCosts<WithHud> t(pc.home()); const auto c = t.Have(kKey); return c ? c->pair * 100 + c->gen : 0.0;
        };
        CHECK_EQ(film(24, 1500, -1, 1), 603.0); CHECK_EQ(film(2, 200, -1, 1), 603.0); CHECK_EQ(film(24, 160, 130, 1), 603.0);
        CHECK_EQ(film(24, 1500, -1, 0), 403.0); CHECK_EQ(film(24, 1500, -1, 40), 0.0); CHECK_EQ(film(2, 40, -1, 1), 0.0);
    }
    // somebody looked at the ten slow pictures at a film's begin, and at none of the 300 after them: too few of the one kind throw no cost away. It is in doubt
    {
        Pc pc; pc.finds = { quiet }; { Store s(pc.home()); Store::Film f(s, kKey); Play(f, { 99, 99 }, kCold); for (int i = 0; i < 10; ++i) { g_at += 26 * pm::measure::kSecond / 10; Play(f, { 9, 9 }, 1); } Play(f, { 3, 3 }, 300); }
        const auto is = pc.disk.of(kKey.row(Cost::kWork[Cost::Gen].what), kKey.driver, {}); CHECK_MSG(is.ms == 3 && is.doubt && pc.looks == 2, "ten looked at, 300 not: %.1f ms, doubt %d, %d looks", is.ms, int(is.doubt), pc.looks);
    }
    // an engine no trial measures: each kind of work it timed often enough under its own key; only the wall's time of it: at most; a busy film: nothing
    for (const uint32_t state : { 0u, uint32_t(pm::measure::kBattery) }) {
        namespace el = pm::measure::element;
        Pc pc; pc.state = state; const auto at = [](const char* method) { return pm::measure::CostKey{ "card", "test", method, "", 0, 1920, 1080, 1920, 1080 }; };
        { pm::measure::FilmRows f(pc.home(), "driver 1", { { { el::Flow }, at("a") }, { { el::Sr }, at("b") }, { { el::VideoHdr }, at("c") } }, true);
          for (int i = 0; i < kCold + 100; ++i) { g_at += pm::measure::kSecond / 24 + 1; f.Add(el::Flow, i < kCold ? 99 : 3, g_at); if (i % 5 == 0) f.Add(el::Sr, 7, g_at); f.Add(el::Grain, 1, g_at); } }
        const auto a = pc.disk.of(at("a"), "driver 1", {});
        CHECK(state ? pc.disk.empty() : a.ms == 3 && a.atMost && a.by == pm::measure::Taken::Film && !pc.disk.of(at("b"), "driver 1", {}) && !pc.disk.of(at("c"), "driver 1", {}));
    }
    // two films of one key in two processes, and another key of the same card: each write keeps what the other wrote; another driver's figure counts until a film replaces it
    {
        Pc pc; Store a(pc.home()), b(pc.home());
        Try(a, kKey, { 8, 8 }); Try(b, Key(2), { 6, 6 });
        { Store::Film f(a, kKey); Play(f, { 4, 4 }, 200); }
        Store c(pc.home()); auto newer = kKey; newer.driver = "driver 2";
        const auto at = [&](const pm::measure::EngineKey& k) { const auto is = c.Have(k); return is ? is->gen : 0; };
        CHECK(at(kKey) == 4 && at(newer) == 4 && at(Key(2)) == 6);
    }
    // a size nobody measured: a first estimate from those that were (Near, BySize), the film's own figure instead of it once there is one. 1080p takes 20 ms, 720p 10
    {
        Pc pc; Store s(pc.home()); const auto at = [](int w, int h) { auto k = kKey; k.at.inW = k.at.outW = w; k.at.inH = k.at.outH = h; return k; };
        const auto guessed = [&](const pm::measure::EngineKey& k) { Store open(pc.home()); const auto is = open.Near(k); return is ? is->gen : 0; };
        CHECK(guessed(kKey) == 0);
        Try(s, at(1920, 1080), { 20, 20 });
        const auto is = [](double got, double want) { return std::abs(got - want) < 1e-9; }; const double full = 1920.0 * 1080;
        CHECK(is(guessed(at(1920, 800)), 20 * 800 / 1080.0) && is(guessed(at(3840, 2160)), 80) && guessed(at(4096, 2160)) == 0);   // up to four times the pixels, no further
        Try(s, at(1280, 720), { 10, 10 });
        const auto line = [&](double p) { return 10 + 10 * (p - 1280 * 720.0) / (full - 1280 * 720.0); };   // 2 ms do not shrink with the picture
        const struct { const char* id; int w, h; double ms; } sizes[] = { { "between two: by the smaller one", 1920, 800, 10 * 1920 * 800 / (1280 * 720.0) }, { "below both: the line", 320, 180, line(320 * 180.0) },
            { "above both: by the pixels, dearer than the line", 3840, 1600, 20 * 3840 * 1600 / full }, { "too far above", 7680, 4320, 0 } };
        for (const auto& r : sizes) { const double ms = guessed(at(r.w, r.h)); logic_test::Report(lt_counts_, is(ms, r.ms), r.id, __FILE__, __LINE__, "(" + std::to_string(ms) + " ms, want " + std::to_string(r.ms) + ")"); }
        CHECK(is(pm::measure::BySize({ { 1, 1 }, { 4, 8 } }, 8), 8 + 7 / 3.0 * 4) && line(320 * 180.0) > 10 * 320 * 180 / (1280 * 720.0));   // what outgrows a cache goes on outgrowing it
        for (const auto& change : std::initializer_list<void (*)(pm::measure::EngineKey&)>{ [](auto& k) { k.at.card = "another processor"; }, [](auto& k) { k.at.card += " | 2"; }, [](auto& k) { k.at.level = "1.10bit"; }, [](auto& k) { k.at.engine = "another"; } }) {
            auto k = at(1920, 800); change(k); CHECK(guessed(k) == 0); }   // (the count of threads is a part of the processor's name: portable_engine.cpp KeyOf)
        const auto open = [&] { Store o(pc.home()); const auto k = at(1920, 800); const auto have = o.Have(k), n = o.Near(k); return PlanOn(have ? pm::PortableCosts{ have->pair, have->gen } : pm::PortableCosts{ n->pair, n->gen, true, 2, true }); };
        CHECK(open().k == 2 && open().why.find("a first estimate from other sizes measured on this PC") != std::string::npos);
        { Store::Film f(s, at(1920, 800)); Play(f, { 3, 3 }, 200); }
        CHECK(open().k == 10 && Store(pc.home()).Have(at(1920, 800))->gen == 3);
    }
    // a trial that fails refuses nothing by itself (trial.cpp has the rule of three). What is refused every process knows, and no film takes that size or a larger one before the driver, the engine or the user changes it, or a trial
    // works; a smaller size, other settings and a key that has worked with this driver stay
    {
        Pc pc; Store a(pc.home()); int runs = 0; const auto fails = [&] { ++runs; return std::optional<Cost>(); };
        Try(a, Key(2), { 6, 6 });
        for (const int n : { 1, 2 }) (void)a.Try(Key(n), fails);
        { Store none(pc.home()); CHECK(runs == 2 && !none.Out(kKey)); }
        for (const int n : { 1, 2 }) a.Refuse(Key(n), "it made no picture");
        Store b(pc.home()); const auto with = [](auto&& change) { auto k = kKey; change(k); return k; };
        CHECK_MSG(b.Out(kKey) && !b.Out(Key(2)) && !b.Out(Key(3)), "refused: out %d, want 1; one that had worked %d, want 0", int(b.Out(kKey)), int(b.Out(Key(2))));
        CHECK(b.Out(with([](auto& k) { k.at.inW = k.at.outW = 3840; k.at.inH = k.at.outH = 2160; })) && !b.Out(with([](auto& k) { k.at.inW = k.at.outW = 1280; k.at.inH = k.at.outH = 720; })));
        CHECK(!b.Out(with([](auto& k) { k.driver = "driver 2"; })) && !b.Out(with([](auto& k) { k.part = "2"; })));
        Pc same = pc; Store works(same.home()); CHECK(works.Out(kKey) && Try(works, kKey, { 5, 5 }) == 5 && !works.Out(kKey));
        pc.disk.forget("card"); Store c(pc.home()); CHECK(!c.Out(kKey));
    }
    // after an update with other shaders the figures of the version before (or of a program that wrote none) still count: the first film has the pictures it had. They are in doubt, so the PC is measured again,
    // and the first figure of this version takes their place, a higher one too. What worked with the older ones can be refused with these
    for (const char* before : { "", "1" }) {
        Pc pc; pc.finds = { pm::measure::kWatched }; auto was = kKey, now = kKey; was.part = before; now.part = "2"; const auto plays = [&](const pm::measure::EngineKey& k, const Cost& c) { Store s(pc.home()); Store::Film f(s, k); Play(f, c, 1200); };
        const auto due = [&](const pm::measure::EngineKey& k) { Store s; return !pm::trial::Of<Cost>(s, k, pc.disk, 0, {}, [](pm::trial::Tried&) { return std::optional<Cost>(); }).known(2); };
        const auto plan = [&](const pm::measure::EngineKey& k) { Store s(pc.home()); const auto c = s.Have(k); return c ? PlanOn({ c->pair, c->gen }).k : 0; };
        plays(was, { 3, 3 }); const int had = plan(was), after = plan(now); const bool quiet = !due(was), again = due(now); { Store s(pc.home()); const auto stands = s.Stands(now); CHECK(stands && !stands->reckoned && stands->cost.gen == 3); }
        CHECK_MSG(had > 1 && after == had && quiet && again, "version '%s' before: x%d, then x%d; due %d, then %d", before, had, after, int(!quiet), int(again));
        Pc broken = pc; { Store s(broken.home()); s.Refuse(now, "it made no picture"); } Store left(broken.home()); CHECK(left.Out(now) && !left.Out(was));
        plays(now, { 6, 6 }); Store s(pc.home()); const auto is = s.Have(now); CHECK_MSG(is && is->gen == 6 && !due(now), "the first film of this version: %.1f ms, due %d", is ? is->gen : 0, int(due(now)));
    }
    // two builds of one program on this PC, whose films take turns: each plans with its own figures, neither is measured again for the other's sake, and what one of them cannot run the other still does
    {
        Pc pc; pc.finds = { pm::measure::kWatched }; auto app = kKey, module = kKey; app.part = "1"; module.part = "2"; int due = 0; std::string got;
        const auto film = [&](const pm::measure::EngineKey& k, double ms) { { Store s(pc.home()); Store::Film f(s, k); Play(f, { ms, ms }, 1200); }
            for (const auto* x : { &app, &module }) { Store s; due += !pm::trial::Of<Cost>(s, *x, pc.disk, 0, {}, [](pm::trial::Tried&) { return std::optional<Cost>(); }).known(2); got += pm::Printed("%.0f ", Store(pc.home()).Have(*x)->gen); } };
        film(app, 3); film(module, 9); const int first = due; for (int turn = 0; turn < 3; ++turn) film(app, 3), film(module, 9);
        CHECK_EQ(got, std::string("3 3 3 9 3 9 3 9 3 9 3 9 3 9 3 9 ")); CHECK_MSG(first == 1 && due == first, "due once, before the module's first film: %d, then %d", first, due - first);
        { Store s(pc.home()); auto third = module; third.part = "3"; s.Refuse(third, "it made no picture"); } Store s(pc.home()); auto third = module; third.part = "3"; CHECK(s.Out(third) && !s.Out(app) && !s.Out(module));
        for (const char* next : { "4", "5" }) { auto k = kKey; k.part = next; film(k, 5); }
        const std::string text = pc.disk.text(); size_t rows = 0; for (size_t at = 0; (at = text.find("fgNext", at)) != text.npos; ++at) ++rows;
        CHECK_MSG(rows == pm::measure::kVersionsKept && pm::measure::StoredCosts::read(text).text() == text && Store(pc.home()).Have(app)->gen == 5, "versions kept: %zu", rows);   // the oldest went: the newest stands in for it
    }
    // a trial is looked at from its begin to its end: with nobody else there its figure is quiet, else in doubt, and who measures hears it
    for (const uint32_t others : { uint32_t(pm::measure::kWatched), uint32_t(pm::measure::kWatched | pm::measure::kLoaded), 0u }) {
        Pc pc; int looks = 0; auto home = pc.home(); if (others) home.beside = [&] { return std::function<uint32_t()>([&] { return looks++ ? others : 0u; }); };
        Store s(home); uint32_t heard = 99; (void)s.Try(kKey, [] { return std::optional<Cost>(Cost{ 8, 8 }); }, &heard);
        const auto k = pc.disk.of(kKey.row(Cost::kWork[0].what), kKey.driver, {});
        CHECK_MSG(heard == others && k.ms == 8 && k.doubt == (others != pm::measure::kWatched) && looks == (others ? 2 : 0), "a trial beside others %u: heard %u, %d looks, doubt %d", others, heard, looks, int(k.doubt));
    }
}
