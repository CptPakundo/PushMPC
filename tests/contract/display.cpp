// Module "display": contract check of the pure display model (logic/display/identity.h) over synthetic display lists:
// no OS calls. Three tables (lists -> kind/identity/features/rate; window -> screen; before/after -> events); one row per
// situation. Generic names only ("ScreenA", maker "AAA").
#include "logic_test.h"
#include "../../logic/display/identity.h"
#include <functional>

using namespace pm::display;

namespace {
constexpr int64_t kW = 1920, kH = 1080;                        // one synthetic screen's desktop size
constexpr uint32_t kHz60 = 60, kHz120 = 120, kHz144 = 144, kHz240 = 240;
constexpr double kPeak = 1000;                                 // any reported peak
DisplayFacts S(const std::string& session, const std::string& name, uint32_t serial, int64_t col, uint32_t hz,
               Transport t = Transport::Dp, const std::function<void(DisplayFacts&)>& mod = {})
{
    DisplayFacts f;
    f.session = session; f.attachment = "port-" + session; f.transport = t;
    if (!name.empty()) { f.edidValid = true; f.edid = {"AAA", name, "", serial, 0}; }
    f.desktop = {col * kW, 0, (col + 1) * kW, kH}; f.refresh = {hz, 1};
    if (mod) mod(f);
    return f;
}
const std::vector<DisplayFacts> kThree = {S("1", "ScreenA", 1, 0, kHz60), S("2", "ScreenB", 1, 1, kHz144), S("3", "ScreenC", 1, 2, kHz240)};
auto Clone(bool src) { return [src](DisplayFacts& f) { f.mirrorGroup = "g"; f.syncSource = src; f.desktop = {0, 0, kW, kH}; }; }
}  // namespace

LOGIC_MODULE(display)
{
    // kinds P/V/R/U; ids U(nique)/A(mbiguous)/N(one); keys: same letter = same key, '-' = no key; y/n per display for
    // HDR pin / peak; rate: the presentation rate, -1 = not known.
    struct Row { const char* label; std::vector<DisplayFacts> live; const char *kinds, *ids, *keys, *pin, *peak; std::vector<int> rate;
                 std::vector<std::vector<ScreenId>> alias = {}; };
    const auto noPort = [](DisplayFacts& f) { f.attachment.clear(); };
    const auto peak = [](DisplayFacts& f) { f.osPeak = kPeak; };
    const Row rows[] = {
        {"no displays", {}, "", "", "", "", "", {}},
        {"one screen", {S("1", "ScreenA", 1, 0, kHz60, Transport::Hdmi, peak)}, "P", "U", "a", "y", "y", {kHz60}},
        {"three extended", kThree, "PPP", "UUU", "abc", "yyy", "nnn", {kHz60, kHz144, kHz240}},
        {"two identical models, same serial", {S("1", "ScreenA", 0, 0, kHz60), S("2", "ScreenA", 0, 1, kHz60)}, "PP", "AA", "ab", "yy", "nn", {kHz60, kHz60}},
        {"two identical models, connection unknown", {S("1", "ScreenA", 0, 0, kHz60, Transport::Dp, noPort), S("2", "ScreenA", 0, 1, kHz60, Transport::Dp, noPort)}, "PP", "NN", "--", "nn", "nn", {kHz60, kHz60}},
        {"two live members of one alias set", {kThree[0], kThree[1]}, "PP", "AA", "ab", "yy", "nn", {kHz60, kHz144}, {{kThree[0].edid, kThree[1].edid}}},
        {"USB dock with a real sink", {S("1", "ScreenA", 1, 0, kHz60, Transport::IndirectWired)}, "P", "U", "a", "y", "n", {kHz60}},
        {"two virtual screens, canned EDID", {S("1", "ScreenV", 0, 0, kHz60, Transport::IndirectVirtual, peak), S("2", "ScreenV", 0, 1, kHz60, Transport::IndirectVirtual)}, "VV", "AA", "ab", "nn", "nn", {kHz60, kHz60}},
        {"wireless, no EDID", {S("1", "", 0, 0, kHz60, Transport::Wireless)}, "V", "N", "-", "n", "n", {kHz60}},
        {"no EDID, transport unknown", {S("1", "", 0, 0, 0, Transport::Unknown)}, "U", "N", "-", "n", "n", {-1}},
        {"remote session", {S("1", "ScreenA", 1, 0, kHz60, Transport::Dp, [](DisplayFacts& f) { f.remoteSession = true; })}, "R", "U", "a", "n", "n", {kHz60}},
        {"clone, sync source known", {S("1", "ScreenA", 1, 0, kHz240, Transport::Dp, Clone(true)), S("2", "ScreenB", 1, 0, kHz60, Transport::Hdmi, Clone(false))}, "PP", "UU", "ab", "nn", "nn", {kHz240, kHz240}},
        {"clone, sync source unknown", {S("1", "ScreenA", 1, 0, kHz240, Transport::Dp, Clone(false)), S("2", "ScreenB", 1, 0, kHz60, Transport::Hdmi, Clone(false))}, "PP", "UU", "ab", "nn", "nn", {-1, -1}},
    };
    const char kindCh[] = {'P', 'V', 'R', 'U'}, idCh[] = {'U', 'A', 'N'};
    for (const Row& r : rows) {
        const auto d = Resolve(r.live, r.alias);
        std::string kinds, ids, keys, pin, pk;
        std::vector<std::string> seen; std::vector<int> rate;
        for (size_t i = 0; i < d.size(); ++i) {
            kinds += kindCh[int(d[i].kind)]; ids += idCh[int(d[i].id)];
            size_t k = 0; while (k < seen.size() && seen[k] != d[i].key) ++k;
            if (k == seen.size()) seen.push_back(d[i].key);
            keys += d[i].key.empty() ? '-' : char('a' + k);
            pin += Eligible(Feature::HdrPin, d[i]) ? 'y' : 'n';
            pk += Eligible(Feature::Peak, d[i]) ? 'y' : 'n';
            const auto pr = PresentRate(i, r.live);
            rate.push_back(pr ? int(pr->num / pr->den) : -1);
        }
        CHECK_EQ(r.label + std::string(": ") + kinds + " " + ids + " " + keys + " " + pin + " " + pk,
                 r.label + std::string(": ") + r.kinds + " " + r.ids + " " + r.keys + " " + r.pin + " " + r.peak);
        CHECK(rate == r.rate);
    }
    // identity over time: the same screen on another connector with another product code is one screen; a stored alias
    // set (TV inputs, receiver) makes its members one screen
    const auto later = S("9", "ScreenA", 1, 0, kHz60, Transport::Hdmi, [](DisplayFacts& f) { f.edid.product = 1; });
    CHECK_EQ(Resolve({later})[0].key, Resolve({kThree[0]})[0].key);
    CHECK_EQ(Resolve({kThree[1]}, {{kThree[0].edid, kThree[1].edid}})[0].key, Resolve({kThree[0]})[0].key);

    // window -> screen over the three extended screens (screen 0 | 1 | 2 side by side); -1 = not known
    struct Win { const char* label; std::optional<Rect> w; const std::vector<DisplayFacts>* live; int want; };
    const std::vector<DisplayFacts> none;
    const std::vector<DisplayFacts> clone = {S("1", "ScreenA", 1, 0, kHz60, Transport::Hdmi, Clone(false)), S("2", "ScreenB", 1, 0, kHz240, Transport::Dp, Clone(true))};
    const std::vector<DisplayFacts> cloneNoSrc = {clone[0], S("2", "ScreenB", 1, 0, kHz240, Transport::Dp, Clone(false))};
    const int64_t kWin = 1000, kMost = 600, kHalf = kWin / 2;  // a 1000-wide window, 60/40 and 50/50 splits
    const Win wins[] = {
        {"inside screen 0", Rect{0, 0, kWin, kWin}, &kThree, 0},
        {"spanning 60/40", Rect{kW - kMost, 0, kW - kMost + kWin, kWin}, &kThree, 0},
        {"spanning 40/60 (moved)", Rect{kW - (kWin - kMost), 0, kW + kMost, kWin}, &kThree, 1},
        {"equal halves: centre's screen", Rect{kW - kHalf, 0, kW + kHalf, kWin}, &kThree, 1},
        {"off every screen", Rect{-kWin, -kWin, -kHalf, -kHalf}, &kThree, -1},
        {"window unknown", std::nullopt, &kThree, -1},
        {"no displays", Rect{0, 0, kWin, kWin}, &none, -1},
        {"clone group: its sync source", Rect{0, 0, kWin, kWin}, &clone, 1},
        {"clone group, source unknown", Rect{0, 0, kWin, kWin}, &cloneNoSrc, -1},
    };
    for (const Win& w : wins) {
        const auto s = ScreenOf(w.w, *w.live);
        CHECK_EQ(w.label + std::string(" ") + std::to_string(s ? int(*s) : -1), w.label + std::string(" ") + std::to_string(w.want));
    }

    // before/after -> events (A added, R removed, M mode, H HDR, V player moved), the session handle after each letter
    struct Ch { const char* label; std::function<void(std::vector<DisplayFacts>&)> edit; const char *pBefore, *pAfter, *want; };
    const Ch chs[] = {
        {"no change", [](auto&) {}, "1", "1", ""},
        {"unplug", [](auto& l) { l.erase(l.begin() + 1); }, "1", "1", "R2"},
        {"hot-plug", [](auto& l) { l.push_back(S("4", "ScreenD", 1, 3, kHz60)); }, "1", "1", "A4"},
        {"mode change", [](auto& l) { l[0].refresh = {kHz120, 1}; }, "1", "1", "M1"},
        {"HDR toggle", [](auto& l) { l[2].hdrOn = true; }, "1", "1", "H3"},
        {"player moved", [](auto&) {}, "1", "2", "V2"},
    };
    for (const Ch& c : chs) {
        auto after = kThree; c.edit(after);
        std::string got;
        for (const Event& e : Diff(kThree, after, c.pBefore, c.pAfter)) got += "ARMHV"[int(e.what)] + e.session;
        CHECK_EQ(c.label + std::string(" ") + got, c.label + std::string(" ") + c.want);
    }
}
