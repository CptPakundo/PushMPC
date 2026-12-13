// What Auto learned about this GPU, the DirectShow route's side: the Learned key in the registry, PushFlow's speed test on its own thread, and the
// costs taken from the running graph's timings (the rules are in PushMpcLearned.h).
#include "routes/dshow/src/learned.h"
#include "routes/dshow/src/filter.h"
#include <algorithm>
#include <cmath>
#include <utility>

using pm::KnownFg;
using pm::MethodOf;
static constexpr UINT kBenchLeastW = 640, kBenchLeastH = 360;
static constexpr int kTiers = 3, kBenchPairs = 12, kBenchAllTiers = 7;   // PushFlow: Fast, Balanced, Quality
static constexpr double kP95 = 0.95;
static constexpr size_t kLeastSamples = 48;
static constexpr double kLeastScale = 0.1, kFgLeastScale = 0.05, kMostScale = 20;   // a measured / prior ratio outside is a bad sample

// Learned costs per GPU (HKCU\Software\PushMPC\Learned), so the next file starts from what this GPU measured: a
// measured / prior ratio per frame generation method and quality, VSR's ratio, NR, RTX Video HDR, deband, and PushFlow's
// own speed test (PushFlowBench, once per card).
static std::mutex g_learnedLock;   // one read-modify-write of the Learned key at a time in this process (SaveLearned, the speed test)
// HKCU\Software\PushMPC\Learned as name -> text (PushMpcLearned.h works on that; every value is REG_SZ)
static pm::learned::Values ReadLearnedValues()
{
    pm::learned::Values v;
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, pm::RegKey(pm::names::kRegSubLearned).c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return v;
    for (DWORD i = 0;; ++i) {
        wchar_t name[256]; DWORD nn = 256, type = 0, bytes = 0;
        if (RegEnumValueW(k, i, name, &nn, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS) break;
        if (type != REG_SZ) continue;
        v[name] = pm::RegReadStr(k, name);
    }
    RegCloseKey(k);
    return v;
}
// An older model's values (model 3: 1.0) are copied into Learned\<OldModelKey> (replacing what an earlier move put
// there: a restored older backup is the newer state) before Reset replaces them; nothing learned is deleted.
static void KeepOldModel(const pm::learned::Values& v)
{
    const std::wstring sub = pm::learned::OldModelKey(v);
    if (sub.empty()) return;
    const std::wstring path = pm::RegKey(pm::names::kRegSubLearned) + L"\\" + sub;
    RegDeleteTreeW(HKEY_CURRENT_USER, path.c_str());
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return;
    for (const auto& [n, x] : v) RegSetValueExW(k, n.c_str(), 0, REG_SZ, (const BYTE*)x.c_str(), DWORD((x.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
    Log(std::format("learned GPU costs: the model {} values ({} values) are kept in HKCU\\{}\\Learned\\{} (not used by model {})",
        Narrow(pm::learned::Get(v, L"Model")), v.size(), Narrow(pm::Root()), Narrow(sub), Narrow(pm::learned::kModel)));
}
// writes the map back: every value of it, and the names it no longer has are deleted
static void WriteLearnedValues(const pm::learned::Values& v)
{
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, pm::RegKey(pm::names::kRegSubLearned).c_str(), 0, nullptr, 0, KEY_WRITE | KEY_READ, nullptr, &k, nullptr) != ERROR_SUCCESS) return;
    std::vector<std::wstring> gone;
    for (DWORD i = 0;; ++i) {
        wchar_t name[256]; DWORD nn = 256;
        if (RegEnumValueW(k, i, name, &nn, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        if (!v.count(name)) gone.push_back(name);
    }
    for (const auto& n : gone) RegDeleteValueW(k, n.c_str());
    for (const auto& [n, x] : v) RegSetValueExW(k, n.c_str(), 0, REG_SZ, (const BYTE*)x.c_str(), DWORD((x.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
}
// What this GPU can do, from the sessions before (PushMpcLearned.h: the lowest of the last 3 sessions per value, a
// slower value only once 3 sessions agree, unused values back to the prior after 20 sessions; model 4 drops the
// values learned under the old rules). The first call of a filter starts its session; a later one (after the PushFlow
// speed test) takes only the speed test's values, the costs learned in this session stay.
void CPushMpcFilter::LoadLearned()
{
    if (m_gpuName.empty()) return;   // the adapter is not known yet (a connect-time decision): again at the next one
    m_learnedLoaded = true;
    std::unique_lock<std::mutex> gl(g_learnedLock);
    pm::learned::Values v = ReadLearnedValues();
    const bool first = m_learnSession == 0;
    if (first) {
        const bool dropped = pm::learned::Get(v, L"Gpu") != m_gpuName || pm::learned::Get(v, L"Model") != pm::learned::kModel;
        if (dropped && !v.empty()) Log(std::format("learned GPU costs: model {} for {} (were: model {}, {}): starting over", Narrow(pm::learned::kModel), Narrow(m_gpuName),
            Narrow(pm::learned::Get(v, L"Model")), Narrow(pm::learned::Get(v, L"Gpu"))));
        KeepOldModel(v);
        pm::learned::Reset(v, m_gpuName);
        m_learnSession = pm::learned::BeginSession(v);
    }
    std::lock_guard<std::mutex> lk(m_autoLock);
    const bool bench = pm::learned::LoadBench(v, m_learnSession, m_costs);
    if (pm::ApplyMeasuredCard(m_costs)) Log(std::format("card factor {:.2f} measured by PushFlow's speed test (replaces the name table)", m_costs.card));
    if (!first) return;
    const int n = pm::learned::LoadCosts(v, m_learnSession, m_costs);
    // the plain values as of this session (expired / untrusted ones removed): what vsplugin's reader sees too
    pm::learned::SaveSession(v, m_learnSession, {}, m_costs);
    WriteLearnedValues(v);
    gl.unlock();
    Log(std::format("learned GPU costs for {} (session {}, {} values trusted): VFG Medium x{:.2f}, High x{:.2f}, DLSS-G x{:.2f}, PushFlow {} (Balanced {:.1f} + {:.1f} ms per frame at 4K), VSR x{:.2f}, Neural Rendering {:.2f} ms, deband {:.3f} ms at 1080p, rest of the graph {:.2f} ms at 4K{}, sign hold {:.2f} ms at 4K{}, anime upscaler {}",
        Narrow(m_gpuName), m_learnSession, n, m_costs.fgScale[pm::kKeyVfgMed], m_costs.fgScale[pm::kKeyVfgHigh], m_costs.fgScale[pm::kKeyDlssg], bench ? "benched" : "priors",
        m_costs.pfFirst[1], m_costs.pfNext[1], m_costs.vsrScale, m_costs.nrMs, m_costs.deband1080, m_costs.base4k, m_costs.learnedBase ? "" : " (prior)", m_costs.signs4k, m_costs.learnedSigns ? "" : " (prior)",
        [&] {   // P333: the learned anime upscaler values (ms per input Mpx, the whole stage), or "priors"
            std::string a;
            for (int i = 0; i < pm::kAnimeSrModels; ++i)
                if (m_costs.animeSrLearned[i] > 0) a += std::format("{}{} {:.2f} ms per input Mpx", a.empty() ? "" : ", ", Narrow(pm::AnimeSrModel(i).label), m_costs.animeSrLearned[i]);
            return a.empty() ? std::string("priors") : a;
        }()));
    // W4d: NR's learned cost by work-size class and temporal flag (pm::NrPlanMs; the line above keeps the old NrMs only)
    Log(std::format("learned Neural Rendering cost per work Mpx: {}", [&] {   // W4e: wording; + the size each was measured at
        std::string a;
        for (int i = 0; i < pm::kNrCostClasses; ++i)
            for (int t = 0; t < 2; ++t)
                if (m_costs.nrLearnedAt[i][t])
                    a += std::format("{}{} {:.3f} ms ({})", a.empty() ? "" : ", ", Narrow(pm::NrCostSlotName(i, t != 0)), m_costs.nrPerMpx[i][t],
                                     m_costs.nrAtMpx[i][t] > 0 ? std::format("measured at {:.3f} Mpx", m_costs.nrAtMpx[i][t]) : std::string("size not stored"));
        return a.empty() ? std::string("none") : a;
    }()));
}
void CPushMpcFilter::SaveLearned()
{
    pm::Costs c;
    std::map<std::wstring, double> measured;
    std::vector<std::wstring> skipped;   // P333b: the anime value that makes Auto skip its model now (expires sooner)
    { std::lock_guard<std::mutex> lk(m_autoLock); c = m_costs; measured = m_sessionLearned;
      if (m_choice.animeSrSkipLearned >= 0 && m_choice.animeSrSkipLearned < pm::kAnimeSrModels) skipped.push_back(std::wstring(L"AnimeSr-") + pm::AnimeSrModel(m_choice.animeSrSkipLearned).id); }
    if (m_gpuName.empty() || !m_learnSession || (measured.empty() && skipped.empty())) return;
    std::lock_guard<std::mutex> gl(g_learnedLock);
    pm::learned::Values v = ReadLearnedValues();
    KeepOldModel(v);
    pm::learned::Reset(v, m_gpuName);   // another GPU's or model's values: start over
    pm::learned::SaveSession(v, m_learnSession, measured, c, skipped);
    WriteLearnedValues(v);
}
// PushFlow's once-per-card speed test (pushcore_pushFlowBench, a port of PushFPS's PushFlowBench): run lazily, the first
// time Auto picks PushFlow on a card that has no result yet, on its own thread (a few seconds of GPU load while the
// first file plays on the priors). The result goes to HKCU\Software\PushMPC\Learned (PfFirst/PfNext per tier, ms per
// generated frame at 4K) and replaces PushFlow's priors from then on (the next Auto decision).
static std::atomic<bool> g_benchStarted = false;
std::atomic<bool> g_benchRunning = false;
std::atomic<uint32_t> g_benchSerial = 0;
void CPushMpcFilter::MaybeBenchPushFlow(UINT w, UINT h)
{
    if (!g_benchFn || m_rt.root.empty() || g_benchStarted.exchange(true)) return;
    // once per card; once more for a card measured before the flow-once rebuild was (PushFlow above 4x needs its cost)
    // (no periodic rerun: it would load the GPU while a file plays; a later run, when one happens, replaces a slower result)
    { std::lock_guard<std::mutex> lk(m_autoLock); if (m_costs.pfBenched && (m_costs.pfRebuildBenched || m_gpu.core.pushFlow <= pm::kPushFlowOnceAbove)) return; }
    struct Ctx { std::wstring root, gpu; uint64_t luid; UINT w, h; HMODULE self; uint32_t session; };
    auto* ctx = new Ctx{ m_rt.root, m_gpuName, m_gpuLuid, std::max<UINT>(w, kBenchLeastW), std::max<UINT>(h, kBenchLeastH), nullptr, m_learnSession };
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&Log), &ctx->self);
    auto proc = [](void* p) -> DWORD {
        HMODULE self = nullptr;
        {
            std::unique_ptr<Ctx> c(static_cast<Ctx*>(p));
            self = c->self;
            PushCoreFlowBench b = {};
            b.structSize = sizeof(b); b.width = c->w; b.height = c->h; b.pairs = kBenchPairs; b.tierMask = kBenchAllTiers;
            const int64_t q0 = Qpc();
            g_benchRunning = true;
            struct BenchDone { ~BenchDone() { g_benchRunning = false; } } benchDone;
            Log(std::format("PushFlow speed test on {} at {}x{} (session {})", Narrow(c->gpu), b.width, b.height, c->session));
            const int r = SehBench(c->luid, c->root.c_str(), &b);
            // p95, the statistic the priors were derived with (the median is logged; switching needs priors re-derived on a free PC)
            Log(std::format("PushFlow speed test {} in {:.0f} ms: first/next/rebuild p95 Fast {:.2f}/{:.2f}/{:.2f}, Balanced {:.2f}/{:.2f}/{:.2f}, Quality {:.2f}/{:.2f}/{:.2f} ms "
                "(median Balanced {:.2f}/{:.2f}/{:.2f}); {}",
                r == PUSHCORE_OK ? "done" : "FAILED", QpcMs(Qpc() - q0), b.firstMsP95[0], b.nextMsP95[0], b.rebuildMsP95[0], b.firstMsP95[1], b.nextMsP95[1], b.rebuildMsP95[1],
                b.firstMsP95[2], b.nextMsP95[2], b.rebuildMsP95[2], b.firstMsP50[1], b.nextMsP50[1], b.rebuildMsP50[1], b.note));
            if (r == PUSHCORE_OK && b.firstMsP95[1] > 0 && c->session) {
                const double size = pm::costs::sizeShare<pm::costs::Id::PfSize>(pm::Pix(b.width, b.height));   // to 4K as FgPrior scales it
                double first[3], next[3], rebuild[3];
                for (int t = 0; t < kTiers; ++t) {
                    // a tier that did not run: from Balanced, by the 5090's tier ratios
                    const double ratio = pm::Costs{}.pfFirst[t] / pm::Costs{}.pfFirst[1];
                    first[t] = (b.firstMsP95[t] > 0 ? b.firstMsP95[t] : b.firstMsP95[1] * ratio) / size;
                    next[t] = (b.nextMsP95[t] > 0 ? b.nextMsP95[t] : b.nextMsP95[1] * ratio) / size;
                    // flow once: a measured tier's rebuild, else Balanced's (the same pass at every tier), else not measured
                    const double rb = b.rebuildMsP95[t] > 0 ? b.rebuildMsP95[t] : b.rebuildMsP95[1] > 0 ? b.rebuildMsP95[1] : -1;
                    rebuild[t] = rb > 0 ? rb / size : -1;
                }
                std::lock_guard<std::mutex> gl(g_learnedLock);
                pm::learned::Values v = ReadLearnedValues();
                KeepOldModel(v);
                pm::learned::Reset(v, c->gpu);
                pm::learned::RecordBench(v, c->session, first, next, rebuild);
                v[L"PfBenchNote"] = Widen(b.note);
                WriteLearnedValues(v);
                ++g_benchSerial;
            }
        }
        if (self) FreeLibraryAndExitThread(self, 0);
        return 0;
    };
    HANDLE th = CreateThread(nullptr, 0, proc, ctx, 0, nullptr);
    if (th) CloseHandle(th); else { if (ctx->self) FreeLibrary(ctx->self); delete ctx; }
}
// Refines the cost model from pushcore's GPU timestamps of the running graph (p95 over the samples since the graph was
// built, after 3 s; only full frame generation groups count), smoothed: "how the card does now", for this session's
// decisions. What is kept for later sessions is decided in PushMpcLearned.h (SaveLearned): a value measured slower
// under load from other programs is not saved unless 3 sessions in a row agree.
void CPushMpcFilter::LearnCosts()
{
    std::lock_guard<std::mutex> lk(m_autoLock);
    const PushCoreSettings a = m_applied;
    const UINT w = m_oi.width, h = m_oi.height;
    if (!w || !h) return;
    const double pix = pm::Pix(w, h);
    // 3 s after the graph started, and 3 s after a playback-rate change (R-RATE1: the admission's reduced groups and the
    // old rate's frames are still in the timings then and taught Auto that High at 5x costs 8 ms)
    const int64_t from = std::max<int64_t>(m_graphQpc, m_rateQpc.load()) + int64_t(3.0 * QpcFreq());
    std::vector<double> sr, nr, hdr, rest;
    std::vector<pm::FgSample> fg;   // CAD-4h: each FG sample with the k its pair ran at (pm::FgFitRatio)
    int kOff = 0;   // CAD-4b3: FG samples whose pair ran at another k than the label (part B fits each at its own k)
    const int mult = std::min<int>(int(a.multiplier), pm::MaxMultiplier(MethodOf(m_fgRun), m_gpu.core));   // the label: the applied multiplier (capped for 2x-only methods) of what pushcore really runs (m_fgRun, after its own fallback)
    for (const auto& s : m_autoTimings) {
        if (s.qpc < from) continue;
        if (a.multiplier >= 2 && s.fgLevel == 0 && s.t.fgBatchMs > 0) { fg.push_back({ s.t.pairMultiplier, s.t.fgBatchMs }); kOff += pm::TimingK(s.t.pairMultiplier, mult) != mult; }
        if (a.sr && s.t.srMs > 0) sr.push_back(s.t.srMs);
        if (a.nr && s.t.nrMs > 0) nr.push_back(s.t.nrMs);
        if (a.videoHdr && s.t.videoHdrMs > 0) hdr.push_back(s.t.videoHdrMs);
        // the rest of the graph (colour, conversions, the cut guard, deband): the graph span minus the timed stages, full groups only
        if (s.t.graphMs > 0 && (a.multiplier < 2 || (s.fgLevel == 0 && s.t.fgBatchMs > 0))) {
            double st = 0; for (double x : { s.t.fgBatchMs, s.t.srMs, s.t.nrMs, s.t.videoHdrMs }) if (x > 0) st += x;
            rest.push_back(std::max(0.0, s.t.graphMs - st));
        }
    }
    auto p95 = [](std::vector<double>& v) { std::sort(v.begin(), v.end()); return v[std::min(v.size() - 1, size_t(v.size() * kP95))]; };
    auto ema = [](double& v, double x) { v = v * 0.5 + x * 0.5; };
    pm::Costs& c = m_costs;
    if (fg.size() >= pm::kFgFitMinSamples && KnownFg(m_fgRun)) {
        const pm::FgMethod m = MethodOf(m_fgRun);
        const int q = pm::CoreFgQuality(m, a);
        const int key = pm::FgKeyOf(m, q);
        // the renderer's work for the shown frames runs on the same GPU meanwhile and stretches the batch: Decide adds it
        // separately (ShowCost), so it is taken out here (learned model 3), per sample at its pair's k (part A: the label)
        const double x = pm::FgFitRatio(m_applied.plan, mult, fg.data(), fg.size(), [&](int k) { return pm::FgNorm{ pm::FgPrior(c, m, q, k, pix),
            pm::ShowCost(c, m_display, InputHdr() && !m_display.hdr, m_coreToneMap, k, pix, pm::Pix(m_visW ? m_visW : w, m_visH ? m_visH : h)) }; });
        if (std::isfinite(x) && x > kFgLeastScale && x < kMostScale) { if (!c.fgLearned[key]) c.fgScale[key] = x; else ema(c.fgScale[key], x); c.fgLearned[key] = true; m_sessionLearned[std::format(L"FgScale{}", key)] = c.fgScale[key]; }
    }
    if (const size_t n = fg.size(); n >= pm::kFgFitMinSamples && std::exchange(m_kOffLogGen, m_graphGen) != m_graphGen) LogW(std::format(L"Auto: {} of {} FG cost samples ran at another k than the label {}x ({}; once per graph)", kOff, n, mult, m_applied.plan ? L"each fitted at its own k" : L"kept as before, part A"));
    if (sr.size() >= kLeastSamples && a.srMethod != PUSHCORE_SR_METHOD_PMML) {   // the anime upscaler's samples are its own (below)
        pm::Costs prior = c; prior.vsrScale = 1.0; prior.ivsrScale = 1.0; prior.xessScale = 1.0;
        const pm::Upscaler um = pm::UpscalerOfCore(a.srMethod) == pm::Upscaler::Auto ? pm::Upscaler::Rtx : pm::UpscalerOfCore(a.srMethod);   // the one map (plain / none: RTX, as asked)
        const double base = pm::VsrCost(prior, int(a.srQuality), m_choice.artifactReduction, pix, int(a.srFamily), um, 0);
        const double x = base > 0 ? p95(sr) / base : 0;
        if (x > kLeastScale && x < 10 && um == pm::Upscaler::Rtx) { if (!c.learnedVsr) c.vsrScale = x; else ema(c.vsrScale, x); c.learnedVsr = true; m_sessionLearned[L"VsrScale"] = c.vsrScale; }
        if (x > kLeastScale && x < 10 && um == pm::Upscaler::IntelVsr) { if (!c.learnedIvsr) c.ivsrScale = x; else ema(c.ivsrScale, x); c.learnedIvsr = true; m_sessionLearned[L"IvsrScale"] = c.ivsrScale; }
        if (x > kLeastScale && x < 10 && um == pm::Upscaler::Xess) { if (!c.learnedXess) c.xessScale = x; else ema(c.xessScale, x); c.learnedXess = true; m_sessionLearned[L"XessScale"] = c.xessScale; }
    }
    // W4c: NR per processed megapixel at the running graph's work size and temporal flag (the preset dials, else the engine
    // defaults Realtime / off); "NrMs" only from a 1080p-class temporal-off graph. W4f: the size policy applies to NR's input,
    // the SR output (SR -> NR) = the graph's output size here (w x h, pushcore's output info; SR off: the source), as Decide plans it
    if (nr.size() >= kLeastSamples) {
        const bool dials = (a.extMask & PUSHCORE_EXT_NR_DIALS) != 0;
        const double mpx = pm::NrWorkMpx(w, h, dials ? int(a.nrSize) : pm::kNrSizeRealtime);
        const int cls = pm::NrCostClass(mpx), t = dials && a.nrTemporal ? 1 : 0;
        const double ms = p95(nr);
        if (mpx > 0) {
            const double x = ms / mpx;
            if (!c.nrLearnedAt[cls][t]) c.nrPerMpx[cls][t] = x; else ema(c.nrPerMpx[cls][t], x);
            c.nrLearnedAt[cls][t] = true; m_sessionLearned[pm::NrCostSlotName(cls, t != 0)] = c.nrPerMpx[cls][t];
            // W4e: the size it was measured at: the current graph's, at every record (the value is smoothed across sizes within a
            // class; the store keeps each session's last value, so its last size goes with it)
            c.nrAtMpx[cls][t] = mpx; m_sessionLearned[pm::NrAtSlotName(cls, t != 0)] = mpx;
        }
        if (cls == 0 && !t) { if (!c.learnedNr) c.nrMs = ms; else ema(c.nrMs, ms); c.learnedNr = true; m_sessionLearned[L"NrMs"] = c.nrMs; }
    }
    // the anime upscaler: its GPU stage time per input megapixel on this card (p95 of the graph's `sr` timestamps, the
    // same samples RTX VSR learns from), per model. P324: no longer PushCoreStats.animeSrMs, the last frame's CPU wall
    // time, which counted the time the graph thread sat blocked (P322: about 30 ms of wall time against 6.5 ms of GPU)
    if (const int am = m_animeSrModelNow.load(); am >= 0 && a.srMethod == PUSHCORE_SR_METHOD_PMML && sr.size() >= pm::kAnimeSrLearnMinSamples) {
        const pm::Source src = SourceInfo();
        const double x = pm::AnimeSrLearnFromGpu(p95(sr), sr.size(), src.w, src.h);
        if (x > 0) { double& v = c.animeSrLearned[am]; if (v <= 0) v = x; else ema(v, x); m_sessionLearned[std::wstring(L"AnimeSr-") + pm::AnimeSrModel(am).id] = v; }
    }
    if (hdr.size() >= kLeastSamples) { const double x = p95(hdr) / pix; if (!c.learnedHdr) c.hdr4k = x; else ema(c.hdr4k, x); c.learnedHdr = true; m_sessionLearned[L"Hdr4kMs"] = c.hdr4k; }
    // (not while new settings wait for their graph: the samples are still the running graph's, the applied hold flags
    // not yet: round 12b, the sign hold's samples must never reach base4k)
    if (rest.size() >= kLeastSamples && !m_settingsPending && !m_facts->reloading) {
        // base4k: what the model adds besides the stages it times (Decide: base4k x size x card, the guard's test and flow, deband)
        const double guard = a.multiplier >= 2 ? c.guardScore * c.card + (m_choice.guardFlow ? c.guardFlow * c.card : 0.0) : 0.0;
        const double deb = a.deband && m_visW && m_visH ? pm::DebandCost(c, int(a.debandStrength), m_visW, m_visH) : 0.0;
        const double x = (p95(rest) - guard - deb) / std::max(1e-3, pix * c.card);
        // round 12b: while the sign hold runs (the subtitle pass inside the graph's rest) the rest minus base4k is its own
        // learned cost (Signs4kMs), never base4k (pm::LearnRest)
        const bool signs = a.multiplier >= 2 && a.heldFrames != 0 && (a.holdFlags & PUSHCORE_HOLD_SIGNS) != 0;
        const pm::RestLearned l = pm::LearnRest(c, x, signs, m_baseLearnedHere);
        if (l == pm::RestLearned::Base) { m_baseLearnedHere = true; m_sessionLearned[L"Base4kMs"] = c.base4k; }
        else if (l == pm::RestLearned::Signs) m_sessionLearned[L"Signs4kMs"] = c.signs4k;
    }
    // deband: pushcore's median of the last 64 passes, back to the medium-strength 1080p equivalent (x1.3 for the p95)
    if (a.deband && m_debandMsNow.load() > 0 && m_visW && m_visH) {
        const double unit = pm::DebandCost(pm::Costs{}, int(a.debandStrength), m_visW, m_visH) / pm::Costs{}.deband1080;
        const double x = m_debandMsNow.load() * 1.3 / std::max(1e-3, unit);
        if (std::isfinite(x) && x > 0.001 && x < kMostScale) { if (!c.learnedDeband) c.deband1080 = x; else ema(c.deband1080, x); c.learnedDeband = true; m_sessionLearned[L"Deband1080Ms"] = c.deband1080; }
    }
    // the GPU time per source frame now (median of the last second), for the status
    std::vector<double> now;
    const int64_t sec = Qpc() - int64_t(QpcFreq());
    for (const auto& s : m_autoTimings) {
        if (s.qpc < sec) continue;
        double v = 0;
        for (double x : { s.t.colorMs, s.t.srMs, s.t.fgBatchMs, s.t.nrMs, s.t.videoHdrMs }) if (x > 0) v += x;
        if (v > 0) now.push_back(v);
    }
    if (!now.empty()) { std::nth_element(now.begin(), now.begin() + now.size() / 2, now.end()); m_gpuMsNow = now[now.size() / 2]; }
    else m_gpuMsNow = -1;
}
