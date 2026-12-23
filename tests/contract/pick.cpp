// Module "pick": contract of logic/auto/pick.h (Auto's one search) and logic/auto/quality.h (its classes). Every cost is given, so no row depends on a card.
#include "logic_test.h"
#include <map>
#include <sstream>
#include <string>
#include <vector>
#include "../../logic/auto/pick.h"
#include "../../logic/auto/policy_set.h"
#include "../../platform/store/own_root.h"
#include "../../platform/store/policy_files.h"
#include <filesystem>
#include <fstream>

namespace pk = pm::pick;
namespace ql = pm::quality;

namespace {
// "nvidia.vfg/high@2", "nvidia.vsr/4", "anime/on", "none" (no made frames)
pk::Way WayOf(const std::string& word, int& frames)
{
    const size_t at = word.find('@'), slash = word.find('/');
    const std::string method = word.substr(0, std::min(at, slash)), level = slash == word.npos ? "" : word.substr(slash + 1, at == word.npos ? at : at - slash - 1);
    frames = at == word.npos ? 1 : std::atoi(word.c_str() + at + 1);
    if (method == "none") return { "fg.method" };
    if (at != word.npos) return { "fg.method", method, level, 16 };
    if (method == "anime") return { "upscale.anime", level == "on" ? "push.anime" : "", "", 1, { { "upscale.anime", level } } };
    return { "upscale.method", method, level, 1 };
}
struct Part { pk::Way way; int frames; double share; };
// `first` wins over `then`: both fit, nothing better does. A plan is "<what it wins by> <what it gives for that>"; share: of the time Auto may use
std::vector<Part> PartsOf(const std::string& first, const std::string& then)
{
    std::vector<Part> out;
    const auto add = [&](const std::string& plan, double lead, double rest) {
        std::istringstream in(plan); std::string word; int n = 0;
        while (in >> word) { int k = 1; pk::Way w = WayOf(word, k); out.push_back({ std::move(w), k, n++ ? rest : lead }); }
    };
    add(first, 0.8, 0.1); add(then, 0.45, 0.45);
    return out;
}
std::string Say(const pk::Plan& p)
{
    std::string out;
    for (const pk::Way& w : p.ways) {
        const bool made = w.most > 1, anime = w.feature == "upscale.anime";
        out += (out.empty() ? "" : " ") + (anime ? "anime/" + w.sets.at("upscale.anime") : w.method.empty() ? std::string("none") : ql::WayId(w.method, w.level)) + (made ? "@" + std::to_string(p.frames) : "");
    }
    return out;
}
pk::Pick Run(const char* preset, const ql::File& quality, const std::vector<Part>& parts, bool guess = false)
{
    pk::Ask a; a.preset = &pm::policy::OrderOf(preset); a.quality = &quality; a.film = "game"; a.fps = 24; a.screen = { 480, true }; a.sizes = { { 1920, 1080 }, { 3840, 2160 } };
    const double budget = 1000.0 / a.fps * pm::policy::NumberOf(a.preset->policy, pm::policy::Num::Share);
    for (const Part& p : parts) if (std::none_of(a.ways.begin(), a.ways.end(), [&](const pk::Way& w) { return w.is(p.way); })) a.ways.push_back(p.way);
    a.cost = [&](const pk::Way& w, int frames, const pk::Sizes&) -> pk::Ms {
        if (w.feature.empty()) return { 0 };
        for (const Part& p : parts) if (p.way.is(w) && (w.most == 1 || p.frames == frames)) return { p.share * budget, 1, false, false, guess };
        return { -1 };
    };
    return pk::Best(a);
}

// the user's rulings: what each preset takes where not everything fits
struct Ruling { const char *id, *first, *then; };
const std::map<const char*, std::vector<Ruling>> kRulings = {
    { "visuals", {
        { "better frames before more frames", "nvidia.vfg/high@2", "nvidia.vfg/medium@6" },
        { "the upscaler comes down for the best frames", "nvidia.vfg/high@2 nvidia.vsr/1", "nvidia.vfg/medium@4 nvidia.vsr/4" },
        { "the upscaler comes down before the frames' quality", "nvidia.vfg/medium@2 nvidia.vsr/1", "nvidia.vfg/low@2 nvidia.vsr/4" },
        { "low frames before none", "nvidia.vfg/low@2 nvidia.vsr/1", "none nvidia.vsr/4" },
        { "the upscaler before one step of frames", "nvidia.vsr/4 nvidia.vfg/high@3", "nvidia.vsr/1 nvidia.vfg/high@4" },
        { "any frames before the upscaler's level", "push.flow/balanced@2 nvidia.vsr/1", "none nvidia.vsr/4" },
        { "a learned upscaler before any frames", "nvidia.vsr/4 none", "push.flow/balanced@2 amd.fsr" },
        { "the anime upscaler before one step of frames", "anime/on nvidia.vfg/medium@9", "anime/off nvidia.vfg/medium@10" },
        { "the anime upscaler alone before any frames", "anime/on none", "anime/off nvidia.vfg/medium@2" },
        { "more frames at equal quality", "nvidia.vfg/medium@6", "nvidia.vfg/medium@5" },
    } },
    { "smoothness", {
        { "smooth: more frames before better ones", "nvidia.vfg/medium@8", "nvidia.vfg/high@3" },
        { "smooth: low where it makes more", "nvidia.vfg/low@5 nvidia.vsr/1", "nvidia.vfg/medium@3 nvidia.vsr/1" },
        { "smooth: a faster level where it makes more", "push.flow/fast@3", "push.flow/balanced@2" },
        { "smooth: frames before the upscaler's level", "nvidia.vfg/medium@3 nvidia.vsr/1", "nvidia.vfg/medium@2 nvidia.vsr/4" },
        { "smooth: a learned upscaler before more frames", "nvidia.vsr/1 nvidia.vfg/medium@2", "nvidia.vfg/medium@3 pushfps.nis" },
        { "smooth: any frames before a learned upscaler", "push.flow/fast@2 amd.fsr", "none nvidia.vsr/4" },
        { "smooth: frames before the anime upscaler", "nvidia.vfg/medium@10 anime/off", "nvidia.vfg/medium@9 anime/on" },
        { "smooth: the best quality at equal frames", "nvidia.vfg/high@4", "nvidia.vfg/medium@4" },
    } },
};
// a card as its costs alone: how many times slower its networks and its shaders are than the fastest here (ms at 4K, given)
struct Card { double networks = 1, shaders = 1; };
struct Given { const char* way; double first, next; bool network; };   // next: each further made picture
constexpr Given kGiven[] = {
    { "nvidia.vfg/high", 9.4, 9.4, true }, { "nvidia.vfg/medium", 4.2, 2.8, true }, { "nvidia.vfg/low", 1.7, 1.1, true }, { "push.flow/quality", 12, 11.4, true }, { "push.flow/balanced", 5.7, 3.9, true },
    { "push.flow/fast", 4.5, 3.2, true }, { "amd.fsrfg", 4.2, 0, false }, { "nvidia.vsr/4", 4.4, 0, true }, { "nvidia.vsr/3", 2.7, 0, true }, { "nvidia.vsr/2", 1.8, 0, true }, { "nvidia.vsr/1", 1.2, 0, true },
    { "amd.fsr", 0.65, 0, false }, { "pushfps.nis", 0.19, 0, false } };
constexpr double kRestMs = 1.0;
pk::Ask AskFor(const char* preset, const ql::File& quality, const Card& card, double fps = 24, pk::Screen screen = { 240, true })
{
    pk::Ask a; a.preset = &pm::policy::OrderOf(preset); a.quality = &quality; a.fps = fps; a.screen = screen; a.sizes = { { 1920, 1080 }, { 3840, 2160 } };
    a.ways.push_back({ "fg.method" });
    for (const Given& g : kGiven) { int k = 1; pk::Way w = WayOf(g.way, k); if (w.method == "amd.fsrfg" || g.next > 0) w.feature = "fg.method", w.most = g.next > 0 ? 16 : 2; a.ways.push_back(std::move(w)); }
    a.cost = [card](const pk::Way& w, int k, const pk::Sizes&) -> pk::Ms {
        if (w.feature.empty()) return { kRestMs * card.shaders };
        for (const Given& g : kGiven) if (ql::WayId(w.method, w.level) == g.way) return { (g.first + g.next * std::max(0, k - 2)) * (g.network ? card.networks : card.shaders) };
        return { 0 };
    };
    return a;
}
// is `b` at least as good as `a`, read in the preset's order?
bool NotWorse(const pk::Plan& a, const pk::Plan& b) { return std::lexicographical_compare(a.place.begin(), a.place.end(), b.place.begin(), b.place.end()) || a.place == b.place; }
ql::File Own(const std::string& rows) { return ql::Over(ql::Read(), ql::Read("{\"format\": 1, \"rows\": [" + rows + "]}")); }
constexpr const char* kFsrBetter = R"({"way": "amd.fsrfg", "kind": "frames", "above": [{"way": "nvidia.vfg/high"}]})";
// upscalers scored for compressed games at twice the size: "near" (restless times the plain filter's, and nothing like the truth at four times the size), "like" (as
// near, its dB given), "soft" (the best dB, but fine detail is missing), and "new" without a score, which stands before soft
std::string Scored(double restless, double dB, const char* source = "a row of this test")
{
    const auto way = [](int scale, double gmsd, double db, double moves) { return logic_test::Fmt(R"({"film": "game", "scale": %d, "bitrate": "low", "score": {"gmsd": %g, "dB": %g, "restless": %g}})", scale, gmsd, db, moves); };
    const auto row = [](const char* id, const std::string& scores) { return logic_test::Fmt(R"({"way": "%s", "kind": "upscale", "scores": [%s]}, )", id, scores.c_str()); };
    return logic_test::Fmt(R"({"format": 1, "kinds": [{"kind": "upscale", "block": "upscale.level", "complete": ["game/2/low"], "measures": [{"read": "gmsd", "better": "lower", "step": 0.001, "source": "%s"},
        {"read": "dB", "better": "higher", "step": 0.1, "source": "%s"}], "limits": [{"read": "restless", "better": "lower", "from": 1, "step": 0.1, "source": "%s"}]}], "rows": [)", source, source, source)
        + row("near", way(2, 0.070, 35.0, restless) + ", " + way(4, 0.2, 20, 9)) + row("like", way(2, 0.0705, dB, 1)) + row("soft", way(2, 0.075, 36, 1)) + R"({"way": "new", "kind": "upscale", "before": "soft"}]})";
}
}  // namespace

LOGIC_MODULE(pick)
{
    const ql::File quality = ql::Read();   // the shipped one
    CHECK_EQ(quality.err, std::string());
    for (const auto& [preset, rulings] : kRulings) for (const Ruling& r : rulings) {
        const pk::Pick got = Run(preset, quality, PartsOf(r.first, r.then));
        CHECK_MSG(got.plan.fits && Say(got.plan) == r.first, "%s: %s", r.id, got.why.c_str());
        // the plan it beat could run too: alone it fits
        const std::vector<Part> all = PartsOf(r.first, r.then), other(all.end() - std::ptrdiff_t(all.size() / 2), all.end());
        CHECK_MSG(Run(preset, quality, other).plan.fits, "%s: the other plan does not fit", r.id);
    }
    // the line says where nothing measured stands behind a figure
    for (const bool guess : { false, true }) CHECK_EQ(Run("visuals", quality, PartsOf("nvidia.vfg/high@2", "nvidia.vfg/medium@6"), guess).why.find("a first estimate") != std::string::npos, guess);
    // a cheaper cost never gives a worse plan, also where nothing fits at first; and leaving branches early changes no answer
    for (const char* preset : { "visuals", "smoothness" }) for (const double networks : { 0.5, 1.0, 2.0, 5.0, 12.0, 60.0 }) for (const double shaders : { 0.5, 1.0, 4.0, 40.0 }) for (const double fps : { 24.0, 60.0 })
        for (const pk::Screen screen : { pk::Screen{ 240, true }, pk::Screen{ 240, false }, pk::Screen{ 60, false } }) for (const double cheaper : { 0.9, 0.75, 0.5 }) {
            const pk::Pick whole = pk::Best(AskFor(preset, quality, { networks * cheaper, shaders * cheaper }, fps, screen), false), cut = pk::Best(AskFor(preset, quality, { networks * cheaper, shaders * cheaper }, fps, screen));
            CHECK_MSG(cut.why == whole.why && cut.plan.place == whole.plan.place && cut.tried <= whole.tried, "the cuts change the answer: %s / %s", cut.why.c_str(), whole.why.c_str());
            const pk::Plan dear = pk::Best(AskFor(preset, quality, { networks, shaders }, fps, screen)).plan, less = pk::Best(AskFor(preset, quality, { networks * cheaper, shaders * cheaper }, fps, screen)).plan;
            CHECK_MSG(dear && less && (dear.fits ? less.fits && NotWorse(dear, less) : less.fits || less.ms <= dear.ms), "%s networks %g shaders %g at %g on %g, costs x %g: %s -> %s", preset, networks, shaders, fps, screen.hz, cheaper, Say(dear).c_str(), Say(less).c_str());
        }
    // a card is what it costs: bad at networks, bad at shaders, an unknown fast one
    const auto of = [&](const Card& card) { return pk::Best(AskFor("visuals", quality, card)).plan; };
    CHECK_EQ(Say(of({ 60, 1 })), std::string("amd.fsrfg@2 amd.fsr"));
    CHECK_EQ(Say(of({ 1, 1 })), std::string("nvidia.vfg/high@4 nvidia.vsr/4"));
    CHECK_EQ(Say(of({ 1, 20 })), std::string("nvidia.vfg/high@2 nvidia.vsr/4"));
    CHECK_EQ(Say(of({ 0.5, 0.5 })), std::string("nvidia.vfg/high@7 nvidia.vsr/4"));
    // one score edited in the user's own file moves the plan, no code; a way of one class with it goes by frames, then cost
    const Card slow{ 8, 1 };
    CHECK_EQ(of(slow).of("fg.method")->method, std::string("nvidia.vfg"));
    const ql::File own = Own(kFsrBetter);   // here the user's eye; a score below
    CHECK_EQ(Say(pk::Best(AskFor("visuals", own, slow)).plan), std::string("amd.fsrfg@2 nvidia.vsr/3"));
    CHECK(Own("{").err != "" && Own("{").rows.size() == quality.rows.size());   // a broken one changes nothing
    {   // and so it does from the disk
        const pm::test::OwnRoot mine(L"quality"); const std::filesystem::path folder = std::filesystem::path(mine.data) / "quality";
        std::filesystem::create_directories(folder);
        std::ofstream(folder / "user.json", std::ios::binary) << "{\"format\": 1, \"rows\": [" << kFsrBetter << "]}";
        CHECK_EQ(Say(pk::Best(AskFor("visuals", pm::policy_files::Quality(pm::policy_files::OwnQuality(folder.wstring()), L""), slow)).plan), std::string("amd.fsrfg@2 nvidia.vsr/3"));
    }
    // upscalers go by the file's measures in their order, and a limit takes a class for each whole step over it; a score counts in its own case alone, and one that is
    // not marked complete counts nothing: the stand-in rows do
    const auto classes = [](double restless, double dB, const char* is = "game/2/low") { return ql::ClassesOf(ql::Read(Scored(restless, dB)), "upscale.level", is); };
    CHECK(classes(1.05, 35.04) == (ql::Classes{ { "near", 3 }, { "like", 3 }, { "new", 2 }, { "soft", 1 } }));
    CHECK(classes(1.05, 35.3) == (ql::Classes{ { "like", 4 }, { "near", 3 }, { "new", 2 }, { "soft", 1 } }));
    CHECK(classes(1.15, 35.04) == (ql::Classes{ { "like", 3 }, { "new", 2 }, { "near", 1 }, { "soft", 1 } }));
    CHECK(classes(1.25, 35.04) == (ql::Classes{ { "like", 4 }, { "new", 3 }, { "soft", 2 }, { "near", 1 } }));
    CHECK(classes(1.05, 35.04, "game") == classes(1.05, 35.04));   // size and bitrate not known yet
    for (const char* other : { "game/4/low", "game/2/high", "game/2/medium", "drawn/2/low" }) CHECK(classes(1.05, 35.04, other) == (ql::Classes{ { "new", 2 }, { "soft", 1 } }));
    CHECK(!ql::Read(Scored(1, 35, "")).err.empty());   // a step nobody can trace
    CHECK(ql::Larger(1600.0 / 804) == "2" && ql::Larger(1.5) == "1.5" && ql::CaseOf("game", "", "") == "game" && ql::CaseOf("", "2", "low") == "/2/low");
    // one method's styles are scored apart: level 4 is the better one in one style, level 1 in the other; without a score for the style the method's own rows count
    const auto styled = [](const char* way, double gmsd) { return logic_test::Fmt(R"({"way": "%s", "kind": "upscale", "scores": [{"film": "game", "scale": 2, "bitrate": "low", "score": {"gmsd": %g}}]})", way, gmsd); };
    const ql::File styles = ql::Over(quality, ql::Read(R"({"format": 1, "kinds": [{"kind": "upscale", "block": "upscale.level", "complete": ["game/2/low"], "measures": [{"read": "gmsd", "better": "lower", "step": 0.001, "source": "a row of this test"}]}], "rows": [)"
        + styled("nvidia.vsr.high/4", 0.05) + ", " + styled("nvidia.vsr.high/1", 0.07) + ", " + styled("nvidia.vsr.standard/4", 0.08) + ", " + styled("nvidia.vsr.standard/1", 0.06) + "]}"));
    const auto level = [&](const char* style, const char* is) { pk::Ask a = AskFor("visuals", styles, {}); a.film = is; for (pk::Way& w : a.ways) if (w.method == "nvidia.vsr") w.style = style; return pk::Best(a).plan.of("upscale.method")->level; };
    CHECK_EQ(level("nvidia.vsr.high", "game/2/low"), std::string("4"));
    CHECK_EQ(level("nvidia.vsr.standard", "game/2/low"), std::string("1"));
    CHECK_EQ(level("nvidia.vsr.standard", "game/4/low"), std::string("4"));
    CHECK_EQ(level("", "game/2/low"), std::string("4"));
    // what is computer-drawn has a name of its own and shows the faults of what is drawn; a filmed picture does not
    for (const char* way : { "", "lite" }) CHECK(ql::Faulty(quality, "nvidia.dlssg", way, "cg/2/low") && ql::Faulty(quality, "nvidia.dlssg", way, "drawn/2/low") && !ql::Faulty(quality, "nvidia.dlssg", way, "camera/2/low"));
    // a way that only the user takes: on every film, or on the kinds its mark names; the person's own file drops the mark and sets it on any other way
    for (const char* is : { "", "game", "camera/2/low", "drawn" }) CHECK(ql::ByHand(quality, "nvidia.dlssg", "lite", is) && !ql::ByHand(quality, "nvidia.dlssg", "", is));
    const ql::File other = ql::Over(quality, ql::Read(R"({"format": 1, "rows": [{"way": "nvidia.dlssg/lite", "kind": "frames"}, {"way": "amd.frc", "kind": "frames", "byHand": [{"film": "game", "source": "a row of this test"}]}]})"));
    CHECK(!ql::ByHand(other, "nvidia.dlssg", "lite", "game") && ql::ByHand(other, "amd.frc", "", "game/2") && !ql::ByHand(other, "amd.frc", "", "camera"));
    // a method without a score or a stand-in runs only where nothing scored can; the user's pin wins over both
    const auto with = [&](const char* preset, const Card& card, auto change) { pk::Ask a = AskFor(preset, quality, card); change(a); return pk::Best(a); };
    const auto unscored = [](pk::Ask& a) { a.ways.push_back({ "fg.method", "new.fg", "", 16 }); };
    CHECK_EQ(with("smoothness", { 60, 1 }, unscored).plan.of("fg.method")->method, std::string("amd.fsrfg"));
    CHECK_EQ(with("smoothness", { 60, 1 }, [&](pk::Ask& a) { unscored(a); for (pk::Way& w : a.ways) if (w.feature == "fg.method" && w.method != "new.fg" && w.most > 1) w.why = "no"; }).plan.of("fg.method")->method, std::string("new.fg"));
    CHECK_EQ(with("smoothness", { 60, 1 }, [&](pk::Ask& a) { unscored(a); a.pins = { { "fg.method", "new.fg", "", 4 } }; }).plan.frames, 4);
    // a method before another one, but with frames first not where that one makes more of them: the start list says it, no mark of its own
    const auto both = [&](const char* preset, int most) { return pk::Best([&] { pk::Ask a = AskFor(preset, quality, {}); a.ways = { { "fg.method" }, { "fg.method", "amd.fsrfg", "4", 2 }, { "fg.method", "push.flow", "balanced", most }, { "upscale.method" } };
        a.cost = [](const pk::Way& w, int k, const pk::Sizes&) { return pk::Ms{ w.method == "push.flow" ? 5.0 * k : w.method.empty() ? 0.0 : 8.0 }; }; return a; }()).plan; };
    CHECK_EQ(both("smoothness", 2).of("fg.method")->method, std::string("amd.fsrfg"));
    CHECK_EQ(both("smoothness", 5).of("fg.method")->method, std::string("push.flow"));
    CHECK_EQ(both("visuals", 5).of("fg.method")->method, std::string("amd.fsrfg"));
    // counts whose longest time on screen is the same: the even rhythm, then more pictures, whatever they cost
    const auto count = [&](double hz, int most, double each) { return pk::Best([&] { pk::Ask a = AskFor("visuals", quality, {}, 24, { hz, false }); a.ways = { { "fg.method" }, { "fg.method", "push.flow", "balanced", most } };
        a.cost = [each](const pk::Way& w, int k, const pk::Sizes&) { return pk::Ms{ w.method.empty() ? 0.0 : 10 + each * k }; }; return a; }()).plan.frames; };
    CHECK_EQ(count(120, 4, 1), 4);    // 3x and 4x: both uneven
    CHECK_EQ(count(144, 5, -1), 3);   // 3x stands two refreshes each time, 5x is cheaper here and uneven
    CHECK_EQ(count(144, 6, 1), 6);    // one refresh each
    int made = 1;
    // a fault that shows: frames that have it only where no others can be made, or where the preset does not mind; any other way that has it gives way to one without
    const auto drawn = [&](const char* film, double flowMs, bool avoid) {
        pm::LadderOrder order = pm::policy::OrderOf("smoothness"); order.policy.avoidVisible = avoid;
        pk::Ask a = AskFor("smoothness", quality, {}); a.preset = &order; a.film = film; a.ways = { { "fg.method" }, { "fg.method", "nvidia.dlssg", "", 4 }, { "fg.method", "push.flow", "fast", 2 } };
        a.cost = [flowMs](const pk::Way& w, int, const pk::Sizes&) { return pk::Ms{ w.method.empty() ? 0.0 : w.method == "push.flow" ? flowMs : 5.0 }; };
        return pk::Best(a).plan.of("fg.method")->method;
    };
    CHECK_EQ(drawn("drawn", 20, true), std::string("push.flow"));
    CHECK_EQ(drawn("drawn", 99, true), std::string("nvidia.dlssg"));   // PushFlow would not fit: better than none
    CHECK_EQ(drawn("drawn", 20, false), std::string("nvidia.dlssg"));
    CHECK_EQ(drawn("camera", 20, true), std::string("nvidia.dlssg"));
    const ql::File smears = Own(R"({"way": "nvidia.vsr/4", "kind": "upscale", "is": "learned", "before": "nvidia.vsr/3", "fault": [{"source": "a row of this test"}]})");
    CHECK_EQ(Say(pk::Best(AskFor("visuals", smears, {})).plan), std::string("nvidia.vfg/high@4 nvidia.vsr/3"));
    // ... before every block: frames that have it are taken only where no others fit, also where the learned upscaler goes for it
    const auto smear = [&](double flowMs) { return pk::Best([&] { pk::Ask a = AskFor("visuals", quality, {}); a.film = "drawn";
        a.ways = { { "fg.method" }, { "fg.method", "nvidia.dlssg", "", 2 }, { "fg.method", "push.flow", "fast", 2 }, WayOf("nvidia.vsr/1", made), WayOf("amd.fsr", made) };
        a.cost = [flowMs](const pk::Way& w, int, const pk::Sizes&) { return pk::Ms{ w.method == "push.flow" ? flowMs : w.method == "nvidia.vsr" ? 20.0 : w.method == "nvidia.dlssg" ? 5.0 : 0.0 }; }; return a; }()).plan; };
    CHECK_EQ(Say(smear(25)), std::string("push.flow/fast@2 amd.fsr"));
    CHECK_EQ(Say(smear(99)), std::string("nvidia.dlssg@2 nvidia.vsr/1"));
    // a figure nobody measured here may be off: it takes fewer frames, never the last ones; a measured one counts as it is
    const auto doubt = [&](double off, bool guess, double each) { return pk::Best([&] { pk::Ask a = AskFor("smoothness", quality, {}); a.ways = { { "fg.method" }, { "fg.method", "push.flow", "fast", 16 } };
        a.cost = [=](const pk::Way& w, int k, const pk::Sizes&) { return pk::Ms{ w.method.empty() ? 0.0 : each * k, off, false, false, guess }; }; return a; }()).plan.frames; };
    CHECK_EQ(doubt(1, false, 4), 8);
    CHECK_EQ(doubt(2, false, 4), 8);
    CHECK_EQ(doubt(2, true, 4), 4);
    CHECK_EQ(doubt(2, true, 12), 2);
    CHECK_EQ(doubt(2, true, 18), 1);   // the plain estimate does not fit either
    // the upper sort of upscaler is the user's word (RTX VSR): Intel VSR and XeSS stand with the filters until they have scores, in that order before FSR
    { const ql::Classes sort = ql::ClassesOf(quality, "upscale.method", ""), level = ql::ClassesOf(quality, "upscale.level", ""); const auto in = [](const ql::Classes& c, const char* w) { const auto i = c.find(w); return i == c.end() ? 0 : i->second; };
      const auto at = [&](const char* w) { return in(sort, w); }; const auto best = [&](const char* w) { return in(level, w); };
      CHECK(at("intel.xess") == at("amd.fsr") && at("intel.vsr") == at("intel.xess") && at("nvidia.vsr/1") > at("intel.vsr") && at("intel.xess") > 0 && best("intel.vsr") > best("intel.xess") && best("intel.xess") > best("amd.fsr")); }
    // the HDR curve stands before RTX Video HDR, as Auto has it, though it is dearer here
    CHECK_EQ(with("visuals", {}, [](pk::Ask& a) { a.ways.push_back({ "hdr.method", "nvidia.rtxhdr" }); a.ways.push_back({ "hdr.method", "hdrcurve" });
        a.cost = [was = a.cost](const pk::Way& w, int k, const pk::Sizes& z) { return w.feature == "hdr.method" ? pk::Ms{ w.method == "hdrcurve" ? 0.3 : 0.1 } : was(w, k, z); }; }).plan.of("hdr.method")->method, std::string("hdrcurve"));
    // what cannot run says why, also when pinned; Neural Rendering that was not asked for never runs, whatever its score
    const pk::Pick off = with("visuals", {}, [](pk::Ask& a) { a.ways.push_back({ "nr.engine" }); a.ways.push_back({ "nr.engine", "nvidia.nr" }); a.ways.back().why = "not turned on"; a.pins = { { "nr.engine", "nvidia.nr" } }; });
    CHECK(off.plan.of("nr.engine")->method.empty() && off.why.find("nvidia.nr cannot run here (not turned on)") != std::string::npos);
    // who measures the motion: at equal quality the frame generator's own maker, though the other is cheaper; a better score wins over both. A block no code
    // knows (here: of the user's file) is compared like any other
    const auto motion = [](pk::Ask& a) {
        for (const int tie : { 0, 1 }) for (const std::string maker : { "nvidia", "amd" }) {
            pk::Way w{ "motion.source", maker == "amd" ? "amd.fidelityfx" : "nvidia.of" }; w.tie = tie;
            if (!tie) w.with = maker == "amd" ? std::vector<std::string>{ "amd.fsrfg" } : std::vector<std::string>{ "nvidia.vfg" };
            a.ways.push_back(std::move(w));
        }
        a.cost = [was = a.cost](const pk::Way& w, int k, const pk::Sizes& s) { return w.feature == "motion.source" ? pk::Ms{ w.method == "nvidia.of" ? 0.3 : 0.1 } : was(w, k, s); };
    };
    CHECK_EQ(with("visuals", {}, motion).plan.of("motion.source")->method, std::string("nvidia.of"));
    CHECK_EQ(with("visuals", { 60, 1 }, motion).plan.of("motion.source")->method, std::string("amd.fidelityfx"));
    const ql::File better = ql::Over(ql::Read(), ql::Read(R"({"format": 1, "kinds": [{"kind": "motion", "block": "a.new.block", "complete": [], "measures": []}], "rows": [
        {"way": "amd.fidelityfx", "kind": "motion", "before": "nvidia.of"}]})"));
    CHECK_EQ(with("visuals", {}, [&](pk::Ask& a) { motion(a); a.quality = &better; }).plan.of("motion.source")->method, std::string("amd.fidelityfx"));
}
