// SPDX-License-Identifier: GPL-3.0-or-later
// PushMPC capture mode for Linux and macOS: the parts every OS shares (pure C++, no OS headers; capture_test checks them
// on any OS, Windows included).
//
//   Timeline   the player's own frame times. A player shows a 24 fps video on a 60 Hz screen in a 3:2 cadence, so the
//              captured frames arrive 50 / 33 ms apart. Capture mode fits a line through the arrival times of the last
//              frames (index -> time) and plays the frames back on that line, a fixed delay later: every screen refresh
//              shows the picture of its own moment (a generated frame between two real ones), so motion is even again.
//   Pacer      per screen refresh: which two frames and where between them (t), from the timeline; Smoother Auto = any t
//              (every refresh its own frame), x2..x8 = t on a k-step grid, off = the real frame of that moment.
//   Converter  BGRx / RGBx to YUV 4:2:0 (BT.709, limited range) for the engines that take frames in host memory.
//   Protected  copy-protected video: the system hands capture a black picture. Capture mode then steps aside (the
//              player's own picture shows) and says so once, in plain words.
//   AudioDelay the lip-sync part of a player's mpv.conf (players built on mpv), written while capture mode runs.
#pragma once
#include "../../../logic/settings/settings_abi.h"   // PM_SMOOTHER_AUTO / _OFF: the capture's Smoother as the engines' integer
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include "../../../base/rows.h"
#include "../../../logic/auto/portable_k.h"   // the plan of every player, and the film that plays: is it late, what it still takes

namespace pmc {

double Now();   // seconds, the monotonic clock the capture timestamps use (CLOCK_MONOTONIC, mach_absolute_time on macOS)

// ------------------------------------------------------------------------------------------------ frames
// 32-bit pixels: BGRX / RGBX = 8 bits each, B (or R) in the lowest byte; RGB10 = 10 bits each, little-endian x2R10G10B10
// (B in the low 10 bits): an HDR capture, BT.2020 PQ R'G'B' (macOS ScreenCaptureKit 'l10r' in ITU-R 2100 PQ)
// XBGR10: the same with R in the low 10 bits (PipeWire xBGR_210LE / DRM XBGR2101010)
enum class PixFmt { BGRX, RGBX, RGB10, XBGR10 };
inline bool IsHdr10(PixFmt f) { return f == PixFmt::RGB10 || f == PixFmt::XBGR10; }

// a planar YUV 4:2:0 picture, rows packed. bits 8: one byte per sample, BT.709 SDR; bits 9..16: little-endian 16-bit
// samples. pq: BT.2020 PQ (HDR: an HDR capture, RTX Video HDR), else BT.709 SDR. Limited range either way.
struct I420 {
    int w = 0, h = 0;
    int bits = 8;
    bool pq = false;
    std::vector<uint8_t> y, u, v;
    int cw() const { return (w + 1) / 2; }
    int ch() const { return (h + 1) / 2; }
    int bps() const { return bits > 8 ? 2 : 1; }
    bool Same(int width, int height, int depth) const { return w == width && h == height && bits == depth; }
    void Resize(int width, int height, int depth = 8);
};
// a captured picture's place in the film, by which it gets the same grain back each time it is shown: its number, with room between two for the made ones
inline int64_t AtOf(uint64_t idx) { constexpr int kBetween = 16; return int64_t(idx << kBetween); }
// BGRX / RGBX: BT.709 limited range, 8 bit; RGB10: BT.2020 (non-constant luminance) limited range, 10 bit, pq set.
// The chroma of each 2 x 2 block averaged (centre sited). crew: whose threads do it; the caller keeps it from picture to picture
void ToI420(const uint8_t* px, ptrdiff_t pitch, int w, int h, PixFmt f, I420& out, pm::RowCrew& crew);
// back to 32-bit pixels (tests and the dump)
void FromI420(const I420& in, uint8_t* px, ptrdiff_t pitch, PixFmt f);

// a fingerprint of the picture on a sparse grid (duplicates: a player that draws the same frame again)
uint64_t Fingerprint(const uint8_t* px, ptrdiff_t pitch, int w, int h);

// ------------------------------------------------------------------------------------------------ the timeline
struct Timeline {
    // fit over this many frames; the delay's margin above the fitted lateness
    int window = 32;
    double margin = 0.004;
    // the frame rate before the fit has enough points (and the clamp of the fit)
    double minInterval = 1.0 / 240, maxInterval = 1.0 / 5;
    // a gap longer than this (seconds, or intervals) is a pause / seek: the line starts again
    double pauseSeconds = 0.25, pauseIntervals = 4;
    // pictures beyond the next one that a frame waits for (grain removal needs the one after it): each one interval of delay
    int later = 0;
    // how much of the gap to the fitted line the shown position takes per refresh
    double follow = 0.05;

    // a new (changed) frame captured at time t; returns its index on the line (indices skip over frames the capture
    // missed). discontinuity: set when the line started again with this frame (no pair across it). arrival: when the frame
    // reached the engine (default: t). A source that stamps frames with the player's own time (the X server's damage
    // time, ScreenCaptureKit's display time) delivers them later than that time; the delay covers that lag too, else the
    // newest frame is not there yet when a refresh needs it and is held (uneven steps)
    uint64_t Add(double t, bool& discontinuity, double arrival = -1);
    bool Valid() const { return n_ > 0; }
    double Interval() const { return d_; }      // seconds per source frame (the fit)
    double Fps() const { return d_ > 0 ? 1.0 / d_ : 0; }
    double Delay() const { return delay_; }     // how long after its time on the line a frame is shown whole
    double Lateness() const { return late_; }   // the latest arrival above the line within the window
    // the fractional frame index to show at time T (never goes back, except after a restart)
    double Position(double T);
    uint64_t Newest() const { return lastIdx_; }

private:
    void Fit();
    std::deque<std::pair<double, double>> pts_;   // (index, time)
    std::deque<double> arrivals_;                 // when each of pts_ reached the engine
    double a_ = 0, d_ = 1.0 / 24, delay_ = 0, late_ = 0, lastTime_ = 0, lastPos_ = -1e18, lastT_ = 0;
    uint64_t lastIdx_ = 0;
    int n_ = 0;
    bool measured_ = false;   // a step measured one interval: later steps round against it (Add)
};

// ------------------------------------------------------------------------------------------------ pacing
// what one screen refresh shows: the real frame a (t = 0), or a frame between a and b at t
struct Pick {
    bool valid = false;
    uint64_t a = 0, b = 0;
    float t = 0;          // 0 = a itself; (0, 1) = generated; never 1 (then a = b's index)
    bool generated() const { return valid && t > 0.f && a != b; }
};
// smoother: 0 Auto (any t), 1 off (real frames only), 2..8 a fixed k-step grid. frames: the indices the engine has
// (ascending). discontinuities: indices that start a new segment (no pair ending in them).
Pick Choose(double pos, int smoother, const std::vector<uint64_t>& frames, const std::vector<uint64_t>& discontinuities);

inline constexpr double kAnotherRate = 0.02;   // declared: a rate this share away from the one before is another one, less is the fit's own noise
// what an engine that makes any phase asks the plan of every player with (logic/auto/portable_k.h), for pictures of h lines; vrr: whether the screen follows the pictures (1), -1 not
// known. None: this PC has not measured it, and on a card (gpu) a first estimate decides nothing, since such an engine finds out by itself. The processor's is planned by what is known, be it
// nothing: then it adds no pictures, as in every player
pm::PortableAsk FilmAsk(const pm::PortableCosts& costs, int h, int vrr, const std::string& preset, bool gpu = true);   // of a film whose rate nobody has seen yet
std::optional<pm::PortableAsk> PlanAsk(const pm::PortableCosts& costs, int h, int vrr, const std::string& preset, bool gpu = true);   // ... none: the engine's costs are no plan's yet

// ------------------------------------------------------------------------------------------------ does the engine keep up with the screen?
// Capture shows what the clock asks for, so it never falls behind the film: it is late where a refresh's picture is not there by the next one and the engine's work for a source picture
// takes longer than that picture's time (logic/auto/step/playing.h, the rule of every player). Then fewer phases are made, down to the captured pictures alone; a pause or a jump in
// the player's film brings them back. An engine that can ask the plan (PlanAsk) is told beforehand how many a film takes, by its rate as soon as that is seen
class Keeping {
public:
    // ours: the count is Auto's own; watched: a screen shows it. What goes into a file has no refresh to miss, so it is never late, and only the processor's engine is planned for it: one on a
    // card makes every picture there
    void Open(const std::string& preset, double hz, bool ours, double now, pm::step::PlayingFilm::Say say, std::optional<pm::PortableAsk> plan = {}, bool watched = true);
    void Rate(double fps) { fps_ = fps; film_.Rate(fps); if (std::fabs(fps - planned_) > kAnotherRate * fps) Plan(); }
    void Screen(double hz, double now) { hz_ = hz; film_.Screen(hz, false); film_.Seek(now, "another screen"); Plan(); }   // the window is on another one, or it has another mode: judged anew
    void Restarted(double now) { film_.Seek(now, "a pause or a jump in the film"); }   // the timeline began again
    int Smoother(int asked) const;   // Choose's word: the one asked for, or as many phases as a late film still takes
    bool Same(const Pick& p) const { return film_.Given() && shown_.valid && p.a == shown_.a && p.b == shown_.b && p.t == shown_.t; }   // it is on the screen already: nothing to make
    // a picture was shown: when its refresh was asked for, when it was there, what the engine took (seconds), and its place in the film
    void Shown(const Pick& p, double pos, double asked, double there, double workS);
private:
    int Full() const { return fps_ > 0 ? std::max(1, int(hz_ / fps_ + 0.5)) : 1; }   // a picture for every refresh
    int Planned(int full) const { return ours_ && most_ > 0 ? std::min(most_, full) : full; }
    void Plan();
    pm::step::PlayingFilm film_; double hz_ = 0, fps_ = 0; bool ours_ = false, watched_ = true, told_ = false; uint64_t at_ = ~0ull; Pick shown_;
    pm::step::PlayingFilm::Say say_; std::optional<pm::PortableAsk> plan_; pm::PortablePace pace_; int most_ = 0; double planned_ = 0;   // most: of the plan, 0: a picture for every refresh; planned: the rate it was made for
};

// ------------------------------------------------------------------------------------------------ the screens of a Wayland session
// Where our window is the compositor says only once a picture of it is shown, and again when it moves. Until then the first screen's rate is the best one known
class ScreenRates {
public:
    void Rate(const void* screen, double hz);       // its mode, also when that changes
    void Entered(const void* screen, bool in);      // the window came onto it, or left it
    void Gone(const void* screen);                  // unplugged
    double Now() const;                             // of the one it came onto last and is still on; 0: not known
private:
    std::vector<std::pair<const void*, double>> all_; std::vector<const void*> on_;
};

// ------------------------------------------------------------------------------------------------ copy protection
struct Protected {
    double hideAfter = 1.5;    // seconds of a black picture before capture mode steps aside
    double tellAfter = 4.0;    // ... and before it says why (once per run)
    // one captured frame: 1 = hide the overlay now, 0 = no change, -1 = show it again; told = the message is due now
    int Feed(const uint8_t* px, ptrdiff_t pitch, int w, int h, double t, bool& told);
    bool Hidden() const { return hidden_; }
    static bool Black(const uint8_t* px, ptrdiff_t pitch, int w, int h);   // >= 90 % of a sparse grid exactly black
private:
    double since_ = -1;
    bool hidden_ = false, told_ = false;
};
extern const char* const kProtectedMessage;

// ------------------------------------------------------------------------------------------------ lip sync
// the marked part of an mpv.conf (audio-delay=+0.080), the rule beside its code; an existing one is replaced; false + why when not writable. The file is replaced at once, a link to it stays one
bool SetAudioDelay(const std::string& conf, int ms, std::string& why);
bool ClearAudioDelay(const std::string& conf);
std::string SetAudioDelayText(const std::string& text, int ms);   // the file's new text (tests)
std::string ClearAudioDelayText(const std::string& text);
extern const char* const kDelayMark;   // its first words
extern const char* const kDelayEnd;
void OnEnd(void (*stop)(int));   // whatever asks this program to end: Ctrl+C, a kill, its terminal or session closed

// ------------------------------------------------------------------------------------------------ options
struct Options {
    std::string window;          // X11 window id / macOS window number
    std::string player;          // the player's process / app name
    bool pick = false, list = false, portal = false, x11 = false, monitor = false;
    std::string engine = "auto"; // auto | gpu | cpu | ml | apple | nvl
    int smoother = -1;           // -1 = the setting (Smoother); 0 Auto, 1 off, 2..8
    int hudLock = -1;            // --hud-lock: -1 = the setting (HudLock); 0 off, 1 on, 2 auto (pushmpc::hud::Mode)
    std::string upscaler;        // auto | nis | fsr | off ("" = the setting)
    bool fullscreen = false;
    double displayHz = 0;
    bool present = true;
    long frames = 0;             // stop after this many output frames (tests)
    double seconds = 0;
    std::string dump;            // .y4m of the output frames (tests)
    std::string audioConf;       // an mpv.conf for the lip-sync part
    int audioDelayMs = -1;       // -1 = measured
    std::string audioOff;        // take that part out of this file, nothing else
    std::string vulkanDevice;
    bool allowCpuVulkan = false;
    std::string log;
    bool selftest = false, help = false, verbose = false;
    std::string restoreToken;    // the portal's restore token file
    int trial = 0;               // one trial of the engines without a film, started by the runner that measures this PC (engine_trial.h); the runs a figure needs
    std::string trialGiven, trialPc;
};
// false + why on a bad argument
bool ParseOptions(int argc, char** argv, Options& o, std::string& why);
extern const char* const kUsage;

} // namespace pmc
