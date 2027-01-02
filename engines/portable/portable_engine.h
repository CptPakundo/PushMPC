// pushmpc.Enhance, backend "portable": frame generation on the CPU with PushFPS's portable core (GPL-3; copied into
// third_party/pushfps-portable). No GPU, no vendor SDK: Windows (AMD, Intel, any GPU), Linux and macOS.
//
// Per source pair (s - 1, s):
//   - motion both ways with PushFPS's hierarchical block matcher (veyra::portable::MotionEstimator) on an 8-bit luma
//     pyramid (the source's Y plane, its top 8 bits), forward and backward in parallel; the last fields are the temporal
//     predictors, as in PushFPS;
//   - the scene-cut rule is PushFPS's own (MotionField::sceneCut: most blocks changed and motion explains little of it), with
//     the agreement of the two fields beside it, as on the Vulkan engine (logic/picture/cut.h Decide):
//     a cut pair generates no blend, every generated frame is the nearer real frame;
//   - the generated frames at t = j / k: a planar YUV 4:2:0 port of PushFPS's Interpolate.cpp (two candidates F and -K,
//     weights 1/(e+4)^2, the occlusion fallback to the nearer frame's sample), at the source's bit depth, so 10-bit and
//     HDR sources stay as they are. The candidates' error is taken from luma (PushFPS takes the mean of R, G, B; for a
//     grey picture the two are identical, which portable_test checks bit for bit against the core).
// The output is the source's own format (YUV 4:2:0, same bits, same colour): real frames are copied unchanged.
// HUD Lock (hud_planes.h; the rule is engine/include/pushmpc/hud_lock.h): Config::hudLock. Push updates it with each
// pushed real frame B (the pair A -> B), Generate composes the generated frame from A once the interpolation is final
// (Generate is the one way out of every generated frame: plain pairs, held spans, cut pairs). Off: no lock at all.
#pragma once
#include <array>
#include "../../base/clock.h"   // the one monotonic clock
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "../../base/rows.h"
#include "../../logic/measure/live_cost.h"   // what the pictures cost: tried, measured, kept
#include "../../logic/auto/portable_costs.h"   // PlanCosts' result
#include "../../logic/picture/areas.h"
#include "../grain/back.h"   // kNoTime
#include "programs.h"   // kProgram
#include "veyra/portable/Image.h"
#include "veyra/portable/Interpolate.h"
#include "veyra/portable/Motion.h"

namespace pushmpc::hud { class Lock; }
namespace pmvs::hudlock { class PlaneLock; }

namespace pmvs::portable {

// a planar YUV 4:2:0 picture as VapourSynth holds it (bits 8: 1 byte per sample; 9..16: 2 bytes)
// at: its time in the film, in any unit that is the same all through it; by it a picture has the same grain put back each time it is shown (engines/grain/back.h)
struct YuvView { const uint8_t* data[3] = {}; ptrdiff_t stride[3] = {}; int width = 0, height = 0, bits = 8; int64_t at = pm::grain::kNoTime; };
struct YuvOut { uint8_t* data[3] = {}; ptrdiff_t stride[3] = {}; };

struct Config {
    int width = 0, height = 0, bits = 8;
    int threads = 0;   // interpolation threads; 0 = hardware threads (at most 16)
    int quality = 1;   // 0 fast (vectors from the quarter-size picture), 1 balanced (half size), as PushFPS
    int hudLock = 2;   // HUD Lock: pushmpc::hud::Mode (0 off, 1 on, 2 auto)
    pm::areas::Wish areas;   // "Areas left alone": boxes every made picture fills from the real picture before it
    bool fullRange = false;   // the samples' range (HUD Lock's scale only; the interpolation does not use it)
};
// HUD Lock's stats (pushcore's numbers): state 0 off, 1 composing, 4 Auto counting only; pixels at the last count
struct HudStats {
    int mode = 0;   // pushmpc::hud::Mode
    unsigned state = 0, locked = 0, moving = 0, maxLocked = 0;
    uint64_t updates = 0, composed = 0;
    double updateMs = 0, composeMs = 0;   // running means: per real frame, per composed generated frame
};
struct Stats { uint64_t pushed = 0, pairs = 0, cuts = 0, generated = 0; double meMs = 0, genMs = 0; };   // ms: running means

// The seed of Auto's first plan (live_cost.h: the times of real pictures correct it), CPU and GPU: pm::measure::WarmMedian of
// kSeedSamples runs. kSeedSamples: the GPU calibration's earlier runs = 3 is the precedent; the cloud's cold/warm print
// (portable_test TestCalibrate) is to confirm it. It belongs in the policy data with the other thresholds (round K5); no
// data field exists for it yet.
inline constexpr int kSeedSamples = 3;

// what Auto plans the CPU engine with, per size and settings: one motion estimation (both ways), one generated frame, HUD Lock's update of a real
// frame; coldMs = the trial's warm-up run, motion + generation (logged, decides nothing)
struct Calibration {
    double meMs = 0, genMs = 0, hudMs = 0; int threads = 1; double coldMs = 0;
    enum Stage { Motion, Gen, Hud, kStages };
    static const std::array<double Calibration::*, kStages> kCosts;
    static constexpr pm::measure::Work kWork[kStages] = { { pm::measure::element::Flow, pm::measure::Side::Processor }, { pm::measure::element::FgNext, pm::measure::Side::Processor }, { pm::measure::element::Logo, pm::measure::Side::Processor } };
    static Calibration OfStages(const std::array<double, kStages>& ms) { return { ms[Motion], ms[Gen], ms[Hud] }; }
};
inline constexpr std::array<double Calibration::*, Calibration::kStages> Calibration::kCosts = { &Calibration::meMs, &Calibration::genMs, &Calibration::hudMs };
// the trial: the warm median of kSeedSamples runs on a synthetic picture of this size
// aside: for who measures where somebody may come back: told to end, nothing is measured (genMs 0)
Calibration Calibrate(int width, int height, int bits, int threads, int quality, const pm::RowCrew::Aside& aside = {});
// the processor engine's costs in the one store; threads: as asked, the key holds the count that runs
pm::measure::EngineKey KeyOf(int width, int height, int bits, int threads, int quality);
pm::measure::EngineCosts<Calibration>& Costs();
// a trial of it, its figure in the one store: for who measures while no film plays
std::optional<Calibration> Measure(int width, int height, int bits, int threads, int quality, uint32_t* others = nullptr, const pm::RowCrew::Aside& aside = {});   // others: what other programs did meanwhile (account.h State)
int ThreadsOf(int asked);   // the threads that run; 0: as many as Auto takes
// the per-pair cost Auto plans with: HUD Lock's update only when the lock runs (it is off: nothing to leave room for)
inline double PairMs(const Calibration& c, bool hudLock) { return hudLock ? c.meMs + c.hudMs : c.meMs; }
// what every CPU route plans with, as pm::PortableFactsFor's callable (it is read only when the plan needs it: PushMPC on, Smoother not Off): what was
// measured here at this size, else a first estimate from the sizes that were (a window or a cropped film has any size, a trial only the common ones). None
// carries over from another PC's processor, so where nothing was measured nothing is known. No trial runs here. grain: what film grain removal in front of this engine takes, and
// whose time that is (engines/gpu/grain_front.h GrainBeside); seen: what Colour vision assist behind it takes for each shown picture (engines/gpu/film_around.h)
inline constexpr double kNearOff = 2;   // how many times that estimate may be off: as the general rows without a measurement of their own (schema/auto/first_costs.json)
inline auto PlanCosts(int width, int height, int bits, int threads, int quality, bool hudLock, const pm::GrainMs& grain = {}, const pm::ShownMs& seen = {})
{
    return [=] {
        const auto key = KeyOf(width, height, bits, threads, quality);
        if (const auto c = Costs().Have(key)) return pm::PortableCosts{ PairMs(*c, hudLock), c->genMs, false, 1, false, grain, { {}, {}, seen } };
        const auto c = Costs().Near(key);
        return c ? pm::PortableCosts{ PairMs(*c, hudLock), c->genMs, true, kNearOff, true, grain, { {}, {}, seen } } : pm::PortableCosts::Unknown();
    };
}

// one plane, 16-bit samples, rows packed
struct Plane { int w = 0, h = 0; std::vector<uint16_t> px; };
struct Picture { Plane p[3]; std::shared_ptr<const veyra::portable::Pyramid> pyramid; };

class Engine {
public:
    bool Configure(const Config& c, std::string& err);
    const Config& Cfg() const { return m_cfg; }
    int Threads() const { return m_crew ? m_crew->threads() : 1; }
    // a new source frame; contiguous = it follows the previous one (else the pair starts over)
    bool Push(const YuvView& v, bool contiguous, std::string& err);
    void Forget();                                   // a seek: no pair until two frames are pushed again
    bool HavePair() const { return m_havePair; }
    bool PairIsCut() const { return m_cut; }
    const veyra::portable::MotionField& Forward() const { return m_fwd; }
    const veyra::portable::MotionField& Backward() const { return m_bwd; }
    // the generated frame at phase t (0 = previous, 1 = current) of the current pair; the nearer real frame on a cut
    void Generate(float t, const YuvOut& out);
    void Current(const YuvOut& out) const;          // the current real frame, unchanged
    const Stats& Stat() const { return m_stats; }
    HudStats Hud() const;
    const pushmpc::hud::Lock* HudRule() const;   // the rule's state (tests); null when HUD Lock is off

private:
    void Write(const Picture& pic, const YuvOut& out) const;
    void HudReal(bool reset);
    void HudCompose(Picture& gen);
    Config m_cfg;
    std::shared_ptr<pm::RowCrew> m_crew;   // the process's, for every pass over a picture's rows
    pm::RowCrew m_ways{ 2 };               // the two directions of the motion search; its own: two long shares, and a crew busy with rows would leave both to the caller
    veyra::portable::MotionSettings m_ms;
    Picture m_prev, m_cur;
    bool m_haveCur = false, m_havePair = false, m_cut = false;
    veyra::portable::MotionField m_fwd, m_bwd;
    Stats m_stats;
    std::optional<pm::measure::EngineCosts<Calibration>::Film> m_film;   // from the first picture on: what its pictures cost
    std::shared_ptr<hudlock::PlaneLock> m_hud;   // HUD Lock and the areas left alone (null without either)
};

// the planar interpolation on its own (portable_test compares it with veyra::portable::interpolate)
// maxValue: (1 << bits) - 1; errors are scaled to 0..255 so PushFPS's thresholds apply at every bit depth. crew: whose threads do it (pm::RowCrew::Of)
void InterpolatePlanes(const Picture& a, const Picture& b, const veyra::portable::MotionField& fwd, const veyra::portable::MotionField& bwd,
                       float t, int maxValue, Picture& out, pm::RowCrew& crew, veyra::portable::InterpolateSettings s = {}, bool boundaryVectors = false);
// boundaryVectors (the engine's own frames; off for the comparisons with PushFPS and the GPU engine): at a motion boundary
// the best-matching block vector replaces the bilinear mix of the block vectors (even spacing of moving edges)

// The refined rule (the GPU engine's default; this is its CPU reference, gpu_test compares the two):
//  - occlusion is decided geometrically: the fallback to the nearer frame's sample is weighted by how much the
//    forward and backward fields disagree at the pixel (1 - consistency), not by the photometric error alone;
//    where they agree and the error is still high (water, fire, grain: texture motion cannot predict) the two
//    motion-compensated samples are averaged, which is the lower-error choice for unpredictable texture;
//  - each candidate's error is the mean over a 3x3 patch (no pixel-to-pixel switching on texture);
//  - at motion boundaries (the field changes by more than boundaryPx within one block) the forward vectors of the
//    four neighbouring blocks are tried too, and the best by patch error replaces the worse candidate.
struct RefineOptions { float boundaryPx = 1.0f; };
// per block of a field: 1 when it and the opposite field cancel (|f + k(p + f)| = 0), falling to 0 at 1.5 px + 5 %
std::vector<float> Consistency(const veyra::portable::MotionField& f, const veyra::portable::MotionField& k);
void InterpolatePlanesRefined(const Picture& a, const Picture& b, const veyra::portable::MotionField& fwd, const veyra::portable::MotionField& bwd,
                              float t, int maxValue, Picture& out, pm::RowCrew& crew, veyra::portable::InterpolateSettings s = {}, RefineOptions o = {});

} // namespace pmvs::portable
