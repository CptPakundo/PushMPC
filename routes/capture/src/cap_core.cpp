// SPDX-License-Identifier: GPL-3.0-or-later
// PushMPC capture mode: the shared parts (cap_core.h).
#include "cap_core.h"
#include <algorithm>
#include "../../../base/clock.h"   // the one monotonic clock
#include "../../../logic/number.h"
#include "../../../logic/picture/out_yuv.h"   // LumaShareOf
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <csignal>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <utility>
#include "../../../platform/store/ini.h"   // Text, Replace: a file replaced at once
#ifdef __APPLE__
#include <mach/mach_time.h>
#endif

namespace pmc {

double Now()
{
#ifdef __APPLE__
    static const double scale = [] { mach_timebase_info_data_t tb; mach_timebase_info(&tb); return double(tb.numer) / double(tb.denom) * 1e-9; }();
    return double(mach_absolute_time()) * scale;
#else
    return pm::MonoS();
#endif
}

// ------------------------------------------------------------------------------------------------ frames
void I420::Resize(int width, int height, int depth)
{
    w = width; h = height; bits = depth;
    if (bits <= 8) {
        pq = false;
        y.assign(size_t(w) * size_t(h), 16);
        u.assign(size_t(cw()) * size_t(ch()), 128);
        v.assign(size_t(cw()) * size_t(ch()), 128);
        return;
    }
    auto fill = [](std::vector<uint8_t>& p, size_t n, int value) {
        p.resize(n * 2);
        for (size_t i = 0; i < n; ++i) { p[2 * i] = uint8_t(value & 255); p[2 * i + 1] = uint8_t(value >> 8); }
    };
    fill(y, size_t(w) * size_t(h), 16 << (bits - 8));
    fill(u, size_t(cw()) * size_t(ch()), 128 << (bits - 8));
    fill(v, size_t(cw()) * size_t(ch()), 128 << (bits - 8));
}

namespace {
inline void Rgb(const uint8_t* p, PixFmt f, int& r, int& g, int& b)
{
    if (f == PixFmt::BGRX) { b = p[0]; g = p[1]; r = p[2]; }
    else { r = p[0]; g = p[1]; b = p[2]; }
}
inline uint8_t Clip(int v) { return uint8_t(v < 0 ? 0 : v > 255 ? 255 : v); }
// BT.709 limited range, 16-bit fixed point
constexpr int kYr = 11966, kYg = 40254, kYb = 4064;          // 0.1826 0.6142 0.0620
constexpr int kUr = -6596, kUg = -22189, kUb = 28785;        // -0.1006 -0.3386 0.4392
constexpr int kVr = 28785, kVg = -26145, kVb = -2640;        // 0.4392 -0.3989 -0.0403

void RowsToI420(const uint8_t* px, ptrdiff_t pitch, int w, int h, PixFmt f, I420& o, int cy0, int cy1)
{
    const int cw = o.cw();
    for (int cy = cy0; cy < cy1; ++cy) {
        for (int dy = 0; dy < 2; ++dy) {
            const int y = std::min(h - 1, cy * 2 + dy);
            if (cy * 2 + dy >= h) break;
            const uint8_t* row = px + ptrdiff_t(y) * pitch;
            uint8_t* yo = &o.y[size_t(y) * size_t(w)];
            for (int x = 0; x < w; ++x) {
                int r, g, b;
                Rgb(row + 4 * x, f, r, g, b);
                yo[x] = Clip(16 + ((kYr * r + kYg * g + kYb * b + 32768) >> 16));
            }
        }
        const uint8_t* r0 = px + ptrdiff_t(cy * 2) * pitch;
        const uint8_t* r1 = px + ptrdiff_t(std::min(h - 1, cy * 2 + 1)) * pitch;
        uint8_t* uo = &o.u[size_t(cy) * size_t(cw)];
        uint8_t* vo = &o.v[size_t(cy) * size_t(cw)];
        for (int cx = 0; cx < cw; ++cx) {
            const int x0 = cx * 2, x1 = std::min(w - 1, cx * 2 + 1);
            int sr = 0, sg = 0, sb = 0, r, g, b;
            Rgb(r0 + 4 * x0, f, r, g, b); sr += r; sg += g; sb += b;
            Rgb(r0 + 4 * x1, f, r, g, b); sr += r; sg += g; sb += b;
            Rgb(r1 + 4 * x0, f, r, g, b); sr += r; sg += g; sb += b;
            Rgb(r1 + 4 * x1, f, r, g, b); sr += r; sg += g; sb += b;
            // sums of four: the products are four times too large, so shift by 18 (+ rounding)
            uo[cx] = Clip(128 + ((kUr * sr + kUg * sg + kUb * sb + (1 << 17)) >> 18));
            vo[cx] = Clip(128 + ((kVr * sr + kVg * sg + kVb * sb + (1 << 17)) >> 18));
        }
    }
}
// RGB10 (BT.2020 PQ R'G'B', 10 bit) -> 10-bit limited YUV, BT.2020 NCL: Cb = 512 + 896 (B - Y) / (2 (1 - Kb)), Cr alike (R, G, B and Y in 0..1)
constexpr pm::LumaShare k2020 = pm::LumaShareOf(pm::YuvColour::kBt2020);
inline double Luma2020(double r, double g, double b) { return k2020.r * r + (1.0 - k2020.r - k2020.b) * g + k2020.b * b; }
inline void Rgb10(const uint8_t* p, double& r, double& g, double& b, bool rLow = false)
{
    uint32_t v;
    std::memcpy(&v, p, 4);
    b = double(v & 1023u) / 1023.0; g = double((v >> 10) & 1023u) / 1023.0; r = double((v >> 20) & 1023u) / 1023.0;
    if (rLow) std::swap(r, b);
}
inline void Put16(std::vector<uint8_t>& p, size_t i, double v)
{
    const int c = int(std::lround(std::clamp(v, 0.0, 1023.0)));
    p[2 * i] = uint8_t(c & 255); p[2 * i + 1] = uint8_t(c >> 8);
}
void RowsToI420_10(const uint8_t* px, ptrdiff_t pitch, int w, int h, I420& o, int cy0, int cy1, bool rLow)
{
    const int cw = o.cw();
    for (int cy = cy0; cy < cy1; ++cy) {
        for (int dy = 0; dy < 2 && cy * 2 + dy < h; ++dy) {
            const int y = cy * 2 + dy;
            const uint8_t* row = px + ptrdiff_t(y) * pitch;
            for (int x = 0; x < w; ++x) {
                double r, g, b;
                Rgb10(row + 4 * x, r, g, b, rLow);
                Put16(o.y, size_t(y) * size_t(w) + size_t(x), 64.0 + 876.0 * Luma2020(r, g, b));
            }
        }
        const uint8_t* r0 = px + ptrdiff_t(cy * 2) * pitch;
        const uint8_t* r1 = px + ptrdiff_t(std::min(h - 1, cy * 2 + 1)) * pitch;
        for (int cx = 0; cx < cw; ++cx) {
            const int x0 = cx * 2, x1 = std::min(w - 1, cx * 2 + 1);
            double sr = 0, sg = 0, sb = 0, r, g, b;
            for (const uint8_t* q : { r0 + 4 * x0, r0 + 4 * x1, r1 + 4 * x0, r1 + 4 * x1 }) { Rgb10(q, r, g, b, rLow); sr += r; sg += g; sb += b; }
            sr *= 0.25; sg *= 0.25; sb *= 0.25;
            const double Y = Luma2020(sr, sg, sb);
            Put16(o.u, size_t(cy) * size_t(cw) + size_t(cx), 512.0 + 896.0 * (sb - Y) / (2.0 * (1.0 - k2020.b)));
            Put16(o.v, size_t(cy) * size_t(cw) + size_t(cx), 512.0 + 896.0 * (sr - Y) / (2.0 * (1.0 - k2020.r)));
        }
    }
}
} // namespace

void ToI420(const uint8_t* px, ptrdiff_t pitch, int w, int h, PixFmt f, I420& out, pm::RowCrew& crew)
{
    const int depth = IsHdr10(f) ? 10 : 8;
    if (!out.Same(w, h, depth)) out.Resize(w, h, depth);
    out.pq = IsHdr10(f);
    constexpr int kLeast = 16;   // fewer chroma rows than this are not worth a share
    crew(out.ch(), kLeast, [&](int a, int b) {
        if (IsHdr10(f)) RowsToI420_10(px, pitch, w, h, out, a, b, f == PixFmt::XBGR10);
        else RowsToI420(px, pitch, w, h, f, out, a, b);
    });
}

void FromI420(const I420& in, uint8_t* px, ptrdiff_t pitch, PixFmt f)
{
    const int cw = in.cw();
    for (int y = 0; y < in.h; ++y) {
        uint8_t* row = px + ptrdiff_t(y) * pitch;
        for (int x = 0; x < in.w; ++x) {
            const double Y = 1.16438 * (in.y[size_t(y) * size_t(in.w) + size_t(x)] - 16);
            const double U = in.u[size_t(y / 2) * size_t(cw) + size_t(x / 2)] - 128.0, V = in.v[size_t(y / 2) * size_t(cw) + size_t(x / 2)] - 128.0;
            const uint8_t r = Clip(int(std::lround(Y + 1.79274 * V))), g = Clip(int(std::lround(Y - 0.21325 * U - 0.53291 * V))), b = Clip(int(std::lround(Y + 2.11240 * U)));
            uint8_t* p = row + 4 * x;
            if (f == PixFmt::BGRX) { p[0] = b; p[1] = g; p[2] = r; } else { p[0] = r; p[1] = g; p[2] = b; }
            p[3] = 255;
        }
    }
}

uint64_t Fingerprint(const uint8_t* px, ptrdiff_t pitch, int w, int h)
{
    uint64_t hsh = 1469598103934665603ull;
    const int gx = std::min(w, 96), gy = std::min(h, 54);
    for (int j = 0; j < gy; ++j) {
        const uint8_t* row = px + ptrdiff_t((int64_t(j) * 2 + 1) * h / (2 * gy)) * pitch;
        for (int i = 0; i < gx; ++i) {
            uint32_t v;
            std::memcpy(&v, row + 4 * ((int64_t(i) * 2 + 1) * w / (2 * gx)), 4);
            hsh = (hsh ^ (v & 0xffffffu)) * 1099511628211ull;
        }
    }
    return hsh;
}

// ------------------------------------------------------------------------------------------------ the timeline
constexpr size_t kFitPoints = 3;   // the fewest points the least-squares line takes (fewer: through two, or one)
uint64_t Timeline::Add(double t, bool& discontinuity, double arrival)
{
    discontinuity = false;
    uint64_t idx = 0;
    if (n_ == 0) {
        discontinuity = true;
        pts_.clear(); arrivals_.clear();
    } else {
        const double gap = t - lastTime_;
        if (gap > std::max(pauseSeconds, pauseIntervals * d_)) {
            // a pause or a seek: the line starts again at this frame (the interval is kept)
            idx = lastIdx_ + 1;
            pts_.clear(); arrivals_.clear();
            discontinuity = true;
        } else {
            // every step is 1 until one measures one interval: rounding against the fraction of the interval a start-up burst
            // fits kept the fit there (cloud capture runs: 48 fps from a 24 fps source, 5 of 29, GUARD-8 g19); steps of 1 walk
            // the fit out of it. Held drawings round to 2 or 3 on the measured interval, never a restart (GUARD-9 g23)
            const long r = std::lround(gap / d_), step = measured_ ? std::max(1L, r) : 1L;
            measured_ |= n_ >= int(kFitPoints) && r == 1;
            idx = lastIdx_ + uint64_t(std::min(step, 8L));
        }
    }
    if (discontinuity) lastPos_ = -1e18;
    pts_.emplace_back(double(idx), t);
    arrivals_.push_back(arrival >= t ? arrival : t);
    while (int(pts_.size()) > window) { pts_.pop_front(); arrivals_.pop_front(); }
    lastIdx_ = idx; lastTime_ = t; ++n_;
    Fit();
    return idx;
}

void Timeline::Fit()
{
    const size_t n = pts_.size();
    if (n >= kFitPoints) {
        double mi = 0, mt = 0;
        for (auto& p : pts_) { mi += p.first; mt += p.second; }
        mi /= double(n); mt /= double(n);
        double c = 0, v = 0;
        for (auto& p : pts_) { c += (p.first - mi) * (p.second - mt); v += (p.first - mi) * (p.first - mi); }
        if (v > 0) d_ = std::clamp(c / v, minInterval, maxInterval);
        a_ = mt - d_ * mi;
    } else if (n == 2) {
        const double di = pts_[1].first - pts_[0].first;
        if (di > 0) d_ = std::clamp((pts_[1].second - pts_[0].second) / di, minInterval, maxInterval);
        a_ = pts_[1].second - d_ * pts_[1].first;
    } else if (n == 1) {
        a_ = pts_[0].second - d_ * pts_[0].first;
    }
    late_ = 0;   // the latest arrival above the line: a frame's time, or when it reached the engine when that was later
    for (size_t i = 0; i < pts_.size(); ++i) late_ = std::max(late_, std::max(pts_[i].second, arrivals_[i]) - (a_ + d_ * pts_[i].first));
    delay_ = d_ * (1 + later) + late_ + margin;
}

double Timeline::Position(double T)
{
    // the fit moves a little with every frame; the shown position follows it through a gentle clock (it runs at the
    // fitted rate and takes a few percent of the error per refresh), so the steps stay even. A jump of more than a
    // frame (a restart, a rate change) is taken at once.
    const double target = (T - delay_ - a_) / d_;
    double p = target;
    if (lastPos_ > -1e17) {
        const double pred = lastPos_ + (T - lastT_) / d_;
        const double e = target - pred;
        p = std::fabs(e) > 1.0 ? target : pred + follow * e;
    }
    if (p < lastPos_) p = lastPos_;
    lastPos_ = p; lastT_ = T;
    return p;
}

// ------------------------------------------------------------------------------------------------ pacing
Pick Choose(double pos, int smoother, const std::vector<uint64_t>& frames, const std::vector<uint64_t>& discontinuities)
{
    Pick k;
    if (frames.empty()) return k;
    k.valid = true;
    size_t ia = 0;
    bool found = false;
    for (size_t i = 0; i < frames.size(); ++i) if (double(frames[i]) <= pos) { ia = i; found = true; }
    if (!found) { k.a = k.b = frames.front(); return k; }   // before the first frame: the first one
    k.a = k.b = frames[ia];
    if (ia + 1 >= frames.size()) return k;                  // the newest frame: held until the next arrives
    const uint64_t b = frames[ia + 1];
    if (std::find(discontinuities.begin(), discontinuities.end(), b) != discontinuities.end()) return k;   // no pair across a restart
    double t = (pos - double(k.a)) / double(b - k.a);
    t = std::clamp(t, 0.0, 0.999);
    if (smoother == PM_SMOOTHER_OFF) t = 0;
    else if (smoother >= 2) t = std::floor(t * smoother) / smoother;
    k.b = b;
    k.t = float(t);
    if (k.t <= 0.f) k.b = k.a;
    return k;
}

// ------------------------------------------------------------------------------------------------ does the engine keep up with the screen?
pm::PortableAsk FilmAsk(const pm::PortableCosts& costs, int h, int vrr, const std::string& preset, bool gpu)
{
    pm::PortableFacts f = pm::PortableFactsFor(true, PM_SMOOTHER_AUTO, 0, 0, h, -1, gpu, -1, costs, [vrr](int) { return vrr; });
    f.anyPhasePerRefresh = true;
    return { f, preset, pm::kRouteCapture };
}
std::optional<pm::PortableAsk> PlanAsk(const pm::PortableCosts& costs, int h, int vrr, const std::string& preset, bool gpu)
{
    return (gpu && costs.guess) || costs.genMs <= 0 ? std::nullopt : std::optional(FilmAsk(costs, h, vrr, preset, gpu));
}
void Keeping::Open(const std::string& preset, double hz, bool ours, double now, pm::step::PlayingFilm::Say say, std::optional<pm::PortableAsk> plan, bool watched)
{
    film_.Told(say); film_.Open("", preset, now); film_.Screen(hz, false); film_.Decided();
    hz_ = hz; ours_ = ours && (watched || (plan && !plan->facts.gpu)); at_ = ~0ull; shown_ = {};
    watched_ = watched; plan_ = std::move(plan); told_ = !plan_ || plan_->facts.gpu; say_ = std::move(say); most_ = 0; Plan();
}
void Keeping::Plan()
{
    planned_ = fps_;
    if (!ours_ || fps_ <= 0 || !plan_) return;
    plan_->facts.fps = fps_; plan_->facts.displayHz = hz_; (void)pace_.Open(*plan_);
    const int most = pace_.plan.mode == pm::PortablePlan::EveryRefresh ? 0 : pace_.plan.k;
    if ((std::exchange(most_, most) != most || !std::exchange(told_, true)) && say_) say_(pace_.plan.why);
}
int Keeping::Smoother(int asked) const
{
    const int full = asked >= 2 ? asked : Full(), takes = film_.Most(asked >= 2 ? full : Planned(full));
    // the plan's count is meant as it stands, on a card as on the processor: on 60 Hz a film of 50 a second has a refresh and a bit for each picture, and "none added" is not every refresh its own
    const bool counted = asked < 2 && ours_ && most_ > 0;
    return takes >= full && !counted ? asked : takes <= 1 ? PM_SMOOTHER_OFF : takes;
}
void Keeping::Shown(const Pick& p, double pos, double asked, double there, double workS)
{
    shown_ = p;
    film_.Worked(workS * 1000);
    if (p.a != at_) { if (at_ != ~0ull) film_.Source(); at_ = p.a; }
    const double due = asked + 1.0 / hz_, frame = fps_ > 0 ? 1.0 / fps_ : 0;
    film_.Handed({ .due = int64_t(due * 1e7), .ready = int64_t(there * 1e7), .handoff = int64_t(there * 1e7) }, int64_t(pos * frame * 1e7));
    (void)film_.Look(there, ours_ && watched_ ? Planned(Full()) : 1);
}

// ------------------------------------------------------------------------------------------------ the screens of a Wayland session
void ScreenRates::Rate(const void* screen, double hz)
{
    const auto i = std::find_if(all_.begin(), all_.end(), [&](const auto& x) { return x.first == screen; });
    if (i != all_.end()) i->second = hz; else all_.emplace_back(screen, hz);
}
void ScreenRates::Entered(const void* screen, bool in) { std::erase(on_, screen); if (in) on_.push_back(screen); }
void ScreenRates::Gone(const void* screen) { Entered(screen, false); std::erase_if(all_, [&](const auto& x) { return x.first == screen; }); }
double ScreenRates::Now() const
{
    for (const auto& [screen, hz] : all_) if (on_.empty() ? hz > 0 : screen == on_.back()) return hz;
    return 0;
}

// ------------------------------------------------------------------------------------------------ copy protection
const char* const kProtectedMessage =
    "The picture of this video is black for screen capture: it is most likely copy-protected (streaming services and "
    "some apps hide protected video from capture). Capture mode has stepped aside so you still see the player's own "
    "picture. Protected video cannot be made smoother; play your own files or use a player PushMPC plugs into.";

bool Protected::Black(const uint8_t* px, ptrdiff_t pitch, int w, int h)
{
    if (!px || w <= 0 || h <= 0) return false;
    const int gx = std::min(w, 64), gy = std::min(h, 36);
    int black = 0;
    for (int j = 0; j < gy; ++j) {
        const uint8_t* row = px + ptrdiff_t((int64_t(j) * 2 + 1) * h / (2 * gy)) * pitch;
        for (int i = 0; i < gx; ++i) {
            const uint8_t* p = row + 4 * ((int64_t(i) * 2 + 1) * w / (2 * gx));
            if (p[0] <= 1 && p[1] <= 1 && p[2] <= 1) ++black;
        }
    }
    return black * 10 >= gx * gy * 9;
}

int Protected::Feed(const uint8_t* px, ptrdiff_t pitch, int w, int h, double t, bool& told)
{
    told = false;
    if (Black(px, pitch, w, h)) {
        if (since_ < 0) since_ = t;
        const double dt = t - since_;
        if (dt >= tellAfter && !told_) { told_ = true; told = true; }
        if (!hidden_ && dt >= hideAfter) { hidden_ = true; return 1; }
        return 0;
    }
    since_ = -1;
    if (hidden_) { hidden_ = false; return -1; }
    return 0;
}

// ------------------------------------------------------------------------------------------------ lip sync
// The part of a player's mpv.conf that holds its sound back; the Windows script (scripts/pushmpc-capture.ps1) has the same rule, both read tests/data/capture_delay.txt:
//   it stands ahead of the first [profile], for a line behind one is that profile's; it ends in a line end only where something follows or the text had one,
//   and is told by its first words, so a mark of an earlier version counts too;
//   it goes with its own line end, or, at the very end of the file, with the one in front of it. A part without its end or its beginning is nobody's: it stays.
const char* const kDelayMark = "# >>> PushMPC capture mode: audio delay while capture mode runs";
const char* const kDelayEnd = "# <<< PushMPC capture mode";

std::string ClearAudioDelayText(const std::string& text)
{
    std::string t = text;
    for (size_t end = 0; (end = t.find(kDelayEnd, end)) != std::string::npos;) {
        size_t from = t.rfind(kDelayMark, end), to = end + std::strlen(kDelayEnd);
        if (from == std::string::npos) { end = to; continue; }
        if (to < t.size()) { if (t[to] == '\r') ++to; if (to < t.size() && t[to] == '\n') ++to; }
        else if (from && t[from - 1] == '\n') { --from; if (from && t[from - 1] == '\r') --from; }
        t.erase(from, to - from);
        end = from;
    }
    return t;
}

std::string SetAudioDelayText(const std::string& text, int ms)
{
    const std::string t = ClearAudioDelayText(text), nl = t.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    const std::string part = kDelayMark + std::string(" (removed when it stops)") + nl + pm::Printed("audio-delay=%+.3f", ms / 1000.0) + nl + kDelayEnd;
    size_t at = t.rfind("\xEF\xBB\xBF", 0) == 0 ? 3 : 0;   // behind the mark of UTF-8
    while (at < t.size()) {
        if (const size_t word = t.find_first_not_of(" \t", at); word != std::string::npos && t[word] == '[') return t.substr(0, at) + part + nl + t.substr(at);
        const size_t next = t.find('\n', at);
        at = next == std::string::npos ? t.size() : next + 1;
    }
    return t.empty() ? part : t.back() == '\n' ? t + part + nl : t + nl + part;
}

bool SetAudioDelay(const std::string& conf, int ms, std::string& why)
{
    std::error_code e;
    if (std::filesystem::exists(conf, e) && !std::ifstream(conf)) { why = "cannot read " + conf; return false; }
    if (!pm::ini::Replace(conf, SetAudioDelayText(pm::ini::Text(conf), ms))) { why = "cannot write " + conf; return false; }
    return true;
}

bool ClearAudioDelay(const std::string& conf)
{
    const std::string text = pm::ini::Text(conf), n = ClearAudioDelayText(text);
    if (n == text) return true;
    std::error_code e;
    return n.empty() && !std::filesystem::is_symlink(conf, e) ? std::filesystem::remove(conf, e) : pm::ini::Replace(conf, n);
}

void OnEnd(void (*stop)(int))
{
    std::signal(SIGINT, stop);
    std::signal(SIGTERM, stop);
#ifdef SIGHUP
    if (std::signal(SIGHUP, stop) == SIG_IGN) std::signal(SIGHUP, SIG_IGN);   // its terminal or session closed; nohup: it goes on
#endif
}

// ------------------------------------------------------------------------------------------------ options
const char* const kUsage =
    "pushmpc-capture: smoother (and upscaled) video for players PushMPC cannot plug into, through screen capture.\n"
    "  pushmpc-capture [--player <name> | --window <id> | --pick] [options]\n"
    "Which window:\n"
    "  --player <name>     the window of this player (process / app name, e.g. celluloid, firefox, \"QuickTime Player\")\n"
    "  --window <id>       an X11 window id or a macOS window number (see --list)\n"
    "  --pick              X11: click the player's window\n"
    "  --portal            Linux: pick the window in your desktop's own dialog (the default on Wayland)\n"
    "  --x11               Linux: X11 capture even when a portal is there\n"
    "  --monitor           Linux portal: a whole screen instead of one window\n"
    "  --restore-token <file>   Linux portal: where the remembered choice is kept (default: one per --player)\n"
    "  --list             list the windows capture mode can take, then exit\n"
    "Picture:\n"
    "  --smoother auto|off|2..8   frame generation (Auto: a frame of its own for every screen refresh)\n"
    "  --engine auto|gpu|cpu|ml|apple|nvl\n"
    "  --upscaler auto|nis|fsr|off\n"
    "  --hud-lock auto|on|off     HUD Lock: still logos and scoreboards stay steady (Auto: when one is found)\n"
    "  --fullscreen        show the player's picture on the whole screen (upscaled) instead of over its window\n"
    "  --display-hz <hz>   the screen's refresh rate when it cannot be read\n"
    "  --vulkan-device <name or number>\n"
    "Sound:\n"
    "  --audio-conf <mpv.conf>    keep the player's sound in step (an mpv-based player's config; undone on exit)\n"
    "  --audio-delay-ms <ms>      the delay to write there (default: measured)\n"
    "  --audio-off <mpv.conf>     take that part out again, where a capture could not (a crash), then exit\n"
    "Tests: --no-present --frames <n> --seconds <s> --dump <out.y4m> --monitor --allow-cpu-vulkan --selftest --log <file> -v\n";

bool ParseOptions(int argc, char** argv, Options& o, std::string& why)
{
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto val = [&](std::string& out) -> bool {
            if (i + 1 >= argc) { why = a + " needs a value"; return false; }
            out = argv[++i];
            return true;
        };
        std::string v;
        if (a == "--window") { if (!val(o.window)) return false; }
        else if (a == "--player") { if (!val(o.player)) return false; }
        else if (a == "--pick") o.pick = true;
        else if (a == "--list") o.list = true;
        else if (a == "--portal") o.portal = true;
        else if (a == "--x11") o.x11 = true;
        else if (a == "--monitor") o.monitor = true;
        else if (a == "--engine") { if (!val(o.engine)) return false; }
        else if (a == "--smoother") {
            if (!val(v)) return false;
            std::string s = v;
            for (auto& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
            if (s == "auto") o.smoother = PM_SMOOTHER_AUTO;
            else if (s == "off" || s == "1" || s == "0") o.smoother = PM_SMOOTHER_OFF;
            else {
                const int k = std::atoi(s[0] == 'x' ? s.c_str() + 1 : s.c_str());
                if (k < 2 || k > 8) { why = "--smoother takes auto, off or 2..8"; return false; }
                o.smoother = k;
            }
        }
        else if (a == "--upscaler") { if (!val(o.upscaler)) return false; }
        else if (a == "--hud-lock") {
            if (!val(v)) return false;
            std::string s = v;
            for (auto& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
            if (s == "auto") o.hudLock = 2;
            else if (s == "on" || s == "1") o.hudLock = 1;
            else if (s == "off" || s == "0") o.hudLock = 0;
            else { why = "--hud-lock takes auto, on or off"; return false; }
        }
        else if (a == "--fullscreen") o.fullscreen = true;
        else if (a == "--display-hz") { if (!val(v)) return false; o.displayHz = pm::ReadNumber(std::string_view(v)); }
        else if (a == "--no-present") o.present = false;
        else if (a == "--frames") { if (!val(v)) return false; o.frames = std::atol(v.c_str()); }
        else if (a == "--seconds") { if (!val(v)) return false; o.seconds = pm::ReadNumber(std::string_view(v)); }
        else if (a == "--dump") { if (!val(o.dump)) return false; }
        else if (a == "--audio-conf") { if (!val(o.audioConf)) return false; }
        else if (a == "--audio-off") { if (!val(o.audioOff)) return false; }
        else if (a == "--audio-delay-ms") { if (!val(v)) return false; o.audioDelayMs = std::atoi(v.c_str()); }
        else if (a == "--vulkan-device") { if (!val(o.vulkanDevice)) return false; }
        else if (a == "--allow-cpu-vulkan") o.allowCpuVulkan = true;
        else if (a == "--log") { if (!val(o.log)) return false; }
        else if (a == "--restore-token") { if (!val(o.restoreToken)) return false; }
        else if (a == "--selftest") o.selftest = true;
        else if (a == "--trial") { if (!val(v)) return false; o.trial = std::max(1, std::atoi(v.c_str())); }
        else if (a == "--ids") { if (!val(o.trialGiven)) return false; }
        else if (a == "--pc") { if (!val(o.trialPc)) return false; }
        else if (a == "-v" || a == "--verbose") o.verbose = true;
        else if (a == "-h" || a == "--help") o.help = true;
        else { why = "unknown option " + a; return false; }
    }
    if (o.engine != "auto" && o.engine != "gpu" && o.engine != "cpu" && o.engine != "ml" && o.engine != "apple" && o.engine != "nvl") { why = "--engine takes auto, gpu, cpu, ml, apple or nvl"; return false; }
    return true;
}

} // namespace pmc
