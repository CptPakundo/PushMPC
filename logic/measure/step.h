// logic/measure/step.h - the source frame interval (StepTracker) and the one input-time check (TS-1). Pure code: no OS, no GPU,
// no I/O (C++17). The DirectShow filter feeds every input sample through StepTracker::In; tests/contract/pacing.cpp is the contract.
#pragma once
#include <algorithm>
#include <climits>
#include <cmath>
#include <vector>

namespace pm {

// The source frame interval from the samples' timestamps (RC1 F8, F9), fed by the streaming thread. The first value: Interval() of
// the first kFirst steps (LAV delivers them within a few hundred ms) times the playback rate they were made at (the splitter divides
// timestamps by it), so `base` (cur: what plays now) is at 1.0x; a rate change only divides by the new rate. Then 3 windows in a row of
// kWindow steps whose median is not the same cadence (~4 s at 24 fps) re-measure `base` (a file whose frame rate really changes). A
// value re-measured or confirmed by 3 agreeing windows (the same count) is sustained: `seen` = the distinct sustained cadences (CAD-1
// part B), Plan() = the shortest (part A: the first value is provisional until sustained; never relaxes, kept over a seek; a new stream
// is a new StepTracker). Steps across a discontinuity (seek, flush, new segment: Reset) and outside 1..250 ms are not counted.
struct StepTracker {
    static constexpr size_t kFirst = 8, kWindow = 32;
    static constexpr int kSustain = 3;                           // windows in a row that confirm or re-measure a cadence
    static constexpr double kMinStepMs = 1.0, kMaxStepMs = 250.0;   // a counted step
    // the same cadence = within 10 %, the gate AND Interval()'s band: 1-ms-rounded stamps put one cadence on neighbours 3 % apart (33/34,
    // 41/42 ms), 24p/30p are 25 % apart; S3j: the wider 0.5..1.5 band blended a 24p burst into a stuck 30p value (CAD-3a table row)
    static constexpr double kSameCadence = 0.10;
    double base = 0;                 // the interval at 1.0x in ms, 0 = not measured yet
    long long last = LLONG_MIN;      // the previous timestamp (100 ns)
    std::vector<double> win, seen;   // seen: sustained intervals at 1.0x, each more than kSameCadence from the others
    int mismatch = 0, agree = 0;
    enum Event { None, First, Remeasured };
    void Reset() { last = LLONG_MIN; win.clear(); mismatch = agree = 0; }
    static constexpr double kSameAsTag = 0.01;   // the time stamps agree with the container's frame time
    void SnapBase(double typeMs) { if (typeMs > 0 && std::fabs(base - typeMs) / typeMs < kSameAsTag) base = typeMs; }   // its exact one (Matroska rounds to 1 ms); 0 = none
    static bool Same(double a, double b) { return std::fabs(a - b) / b <= kSameCadence; }
    static double Median(std::vector<double> v)
    {
        if (v.empty()) return 0;
        std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
        return v[v.size() / 2];
    }
    // the ONE estimator (first value and re-measure): the median rejects a dropped or repeated frame and the other cadence; the mean of
    // the steps of its cadence averages out 1-ms rounding and jitter (rounded 23.976: 41.71 over 32 steps, not 42.0)
    static double Interval(const std::vector<double>& v)
    {
        const double med = Median(v); double s = 0; int n = 0;
        for (double x : v) if (Same(x, med)) s += x, ++n;
        return n ? s / n : med;
    }
    double Step(double rate) const { return base > 0 ? base / (rate > 0 ? rate : 1.0) : 0; }
    double Plan(double rate) const { return seen.empty() ? Step(rate) : *std::min_element(seen.begin(), seen.end()) / (rate > 0 ? rate : 1.0); }
    double Seen(double ms) const { double c = 0; for (double s : seen) if (Same(ms, s) && (!c || std::fabs(ms - s) < std::fabs(ms - c))) c = s; return c; }   // CAD-4b (B1): the seen cadence nearest a 1.0x pair span within kSameCadence, 0 = none (a gap, a drop)
    void Sustained() { if (std::none_of(seen.begin(), seen.end(), [&](double c) { return Same(base, c); })) seen.push_back(base); }
    Event Add(long long pts, bool disc, double rate)
    {
        if (rate <= 0) rate = 1.0;
        const long long prev = last;
        last = pts;
        if (disc || prev == LLONG_MIN || pts <= prev) return None;
        const double step = double(pts - prev) / 1e4;
        if (step < kMinStepMs || step > kMaxStepMs) return None;
        win.push_back(step);
        if (base <= 0) {
            if (win.size() < kFirst) return None;
            base = Interval(win) * rate;
            win.clear();
            return First;
        }
        if (win.size() < kWindow) return None;
        const double med = Median(win), next = Interval(win) * rate;
        win.clear();
        if (Same(med, base / rate)) { mismatch = 0; if (++agree == kSustain) Sustained(); return None; }
        agree = 0;
        if (++mismatch < kSustain) return None;
        mismatch = 0;
        base = next;
        Sustained();
        return Remeasured;
    }
    // The one input-time check (TS-1): every input sample's time passes here once. A time in step with the previous input (later by
    // at most kMaxGapMs at 1.0x) or flagged as a discontinuity (or the first after Reset) passes untouched; an unflagged time out of
    // step (backwards, repeated, or a jump beyond the largest legitimate gap) is shown at the previous output + one step and counted,
    // and the step across it is not measured. The next input in step with it passes again (a self-consistent new timeline is
    // followed; a return to the old one lands back on it). Untimed samples take the same previous output + one step. step = the
    // measured interval, else the media type's frame time (typeStep, 100 ns). Measured by LOCK-R4b i2: wild upstream times
    // (0, 0, 6.9e10, -4.6e10 ... ms) froze the picture for 72 s. Known limit: a far-off timeline that is itself in step is followed.
    // kMaxGapMs = the largest step between consecutive presentation times over the vgate corpus's 114 variable-rate files
    // (packet times read in place, TS-1): 515.944 ms (61 steps) in a 119.88-fps game capture; no repeated time in any file.
    static constexpr double kMaxGapMs = 515.944;
    long long lastOut = 0;            // the previous output time (100 ns)
    unsigned long long inputs = 0, replaced = 0;   // the check's hit rate: replaced of inputs
    struct Timed { long long pts; Event ev; bool replaced; };
    Timed In(long long pts, bool timed, bool disc, double rate, long long typeStep)
    {
        if (rate <= 0) rate = 1.0;
        const long long step = base > 0 ? std::llround(Step(rate) * 1e4) : typeStep;
        ++inputs;
        if (!timed) return { lastOut += step, None, false };
        const bool out = !disc && last != LLONG_MIN && !(pts > last && double(pts - last) / 1e4 <= kMaxGapMs / rate);
        const Event ev = Add(pts, disc || out, rate);
        replaced += out;
        return { lastOut = out ? lastOut + step : pts, ev, out };
    }
};

}  // namespace pm
