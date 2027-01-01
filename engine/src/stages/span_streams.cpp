// span_streams.cpp: the span streams of the source repair (source_repair.h): a second VFG effect, PushFlow or a midpoint stream, their RGB copies and command lists
#include "../../../base/env.h"   // the one environment reader
#include "engine/src/stages/cut_guard.h"
#include "engine/src/stages/source_repair.h"
#include "veyra/Log.h"
#include <algorithm>
#include <format>
#include <string>

namespace pushmpc::core {

constexpr size_t kRgbSlots = 6;   // source frames kept as RGB: the ends of the spans under way

bool SourceRepairStage::open(Device11& device) {
    if (repairPass.ready()) return true;
    const auto ti = Clock::now();
    if (!repairPass.init(device.d11.Get())) { veyra::log::warn("pushcore", "source repair unavailable (held frames re-timed whole, graph at k): " + repairPass.why()); return false; }
    veyra::log::info("pushcore", std::format("source repair shaders in {:.1f} ms", msSince(ti)));
    return true;
}
// ---- source repair: setup ----
bool SourceRepairStage::start(const Ask& ask) {
    spanVfgOk = false;
    if (!ask.wanted) return false;
    // round 8: the quick-start graph never arms the route (HeldFrames.h RouteArmed), so it never repairs: no span stream
    // (a second VFG effect at the source size, at 4K behind the driver's VSR) in its open, its build or its memory
    if (on_.route->quickGraph) { veyra::log::info("pushcore", "source repair off on the quick-start graph (the held-frame route never arms here; the full graph has it)"); return false; }
    bool useVfg = ask.vfgStream;   // else PushFlow's stream, or a midpoint stream (RTX 20 / GTX as on AMD)
    // PUSHMPC_SPAN_STREAM=fsr | frc (tests: a midpoint stream on any GPU) or flow (PushFlow where VFG would run)
    const char* force = pm_env("PUSHMPC_SPAN_STREAM");
    const std::string forced = force ? force : "";
    if (forced == "fsr" || forced == "frc" || forced == "flow") useVfg = false;
    const bool useFlow = !useVfg && forced != "fsr" && forced != "frc" && veyra::pushflow::runtimeInstalled(on_.config->runtimeDir);
    if (!useVfg && !useFlow && !midStreamPossible(on_.running->family)) { veyra::log::info("pushcore", "source repair off: the graph is not on VFG, PushFlow's runtime is not installed and no midpoint stream (AMD FRC, FSR 3.1) is available (held frames re-timed whole)"); return false; }
    if (repairEnvOff()) { veyra::log::info("pushcore", "source repair off (PUSHMPC_REGION_REPAIR=0)"); return false; }
    if (!pushmpc::held::HoldRepairWanted(on_.hold->sides().on, on_.hold->sides().mode[0], on_.hold->sides().mode[1])) { veyra::log::info("pushcore", "source repair off: Animation mode Off (drawings keep their own timing)"); return false; }
    if (on_.hold->sides().on && pushmpc::held::RepairModeOf(on_.hold->sides().mode[0], on_.hold->sides().mode[1]) == pushmpc::held::AnimMode::CameraOnly)
        veyra::log::info("pushcore", "source repair for Camera only: whole-frame lay-ins only (pulldown repeats and held frames inside camera moves); drawings keep their own timing");
    if (!open(*gpu_)) return false;
    repairPass.range(on_.config->stream.range);
    noBudget = ask.noBudget;
    const uint32_t w = (on_.config->stream.width + 1) & ~1u, h = (on_.config->stream.height + 1) & ~1u;
    const bool p010 = on_.config->stream.format == PUSHCORE_INPUT_P010;
    const DXGI_FORMAT rgbFmt = p010 ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
    const auto t = Clock::now();
    spanIsFlow = useFlow;
    spanMid = 0;
    if (!useVfg && !useFlow) {
        if ((pm::AmdRuntimes(on_.running->family) || forced == "frc") && forced != "fsr" && veyra::gfx::AmfFrcBackend::runtimeInstalled() && spanFrc.initialize(gpu_->ctx.device(), gpu_->ring.queue(), w, h, rgbFmt, false)) spanMid = 1;
#ifdef VEYRA_FSR_PAIR_API
        if (!spanMid && spanFsr.initializeIndependent(gpu_->ctx.device(), w, h, rgbFmt, false)) {
            auto zeroTex = [&](DXGI_FORMAT f, ComPtr<ID3D12Resource>& r) {   // committed resources start zeroed
                D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
                D3D12_RESOURCE_DESC d{}; d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1;
                d.Format = f; d.SampleDesc.Count = 1;
                return SUCCEEDED(gpu_->ctx.device()->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&r)));
            };
            if (zeroTex(DXGI_FORMAT_R16G16_FLOAT, fsrMotion) && zeroTex(DXGI_FORMAT_R32_FLOAT, fsrDepth)) spanMid = 2; else spanFsr.shutdown();
#ifdef PUSHMPC_SPAN_LINE
            spanLineOk = spanMid == 2 && ask.lineArt && spanLineStager.initialize(gpu_->ctx.device(), 64) && spanLine.initialize(gpu_->ctx.device(), w, h, rgbFmt, 0u, false);
            spanLineCalls = 0;
#endif
        }
#endif
        if (!spanMid) { veyra::log::warn("pushcore", "source repair off: no midpoint span stream (AMD FRC, FSR 3.1) started"); return false; }
    } else if (useVfg) {
        spanQuality = std::min<uint32_t>(ask.vfgQuality, 2u);
        if (!spanVfg.initialize(gpu_->ctx, on_.config->runtimeDir, w, h, rgbFmt, veyra::pipeline::FrameBatch::Capacity, spanQuality, false, false)) {
            veyra::log::warn("pushcore", "source repair off: the span stream (a second VFG effect) did not start");
            return false;
        }
        GuardRules(*on_.config, spanVfg.cutGuard());
        spanW = w; spanH = h; spanFmt = rgbFmt;   // the lazy Low stream (lowSpanPoll) is made at the same size
        lowPolicy.Reset(); lowMemLogged = false; keys.lowPairA = keys.lowPairB = UINT64_MAX; lowParity = 0;
    } else if (!spanFlow.initialize(gpu_->ctx.device(), gpu_->ring.queue(), on_.config->runtimeDir, w, h, rgbFmt, veyra::pushflow::Encoding::Encoded, 1)) {
        // tier 1 (the fast one): one frame per repaired part, at the source size
        veyra::log::warn("pushcore", "source repair off: the span stream (PushFlow) did not start");
        return false;
    }
    auto spanShutdown = [&] { spanFlow.shutdown(); spanVfg.shutdown(); shutdownMid(); };
    // made in D3D11 (UAV for the conversion, shared NT handle) and opened in D3D12, as the ingress ring is
    auto makeShared = [&](RgbSlot& slot) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = rgbFmt; d.SampleDesc = {1, 0};
        d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_RENDER_TARGET;
        d.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
        if (FAILED(gpu_->d11->CreateTexture2D(&d, nullptr, &slot.tex))) return false;
        ComPtr<IDXGIResource1> dr; HANDLE hd = nullptr;
        if (FAILED(slot.tex.As(&dr)) || FAILED(dr->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &hd))) return false;
        const HRESULT hr = gpu_->ctx.device()->OpenSharedHandle(hd, IID_PPV_ARGS(&slot.res));
        CloseHandle(hd);
        return SUCCEEDED(hr);
    };
    rgbSlots.assign(kRgbSlots, {}); keys.rgb.assign(kRgbSlots, keys.kNone);
    for (auto& sl : rgbSlots) if (!makeShared(sl)) { veyra::log::warn("pushcore", "source repair off: RGB textures"); spanShutdown(); return false; }
    for (auto& rs : repSlots) if (!makeShared(rs)) { veyra::log::warn("pushcore", "source repair off: span texture"); spanShutdown(); return false; }
    if (spanMid && !makeShared(midSlot)) { veyra::log::warn("pushcore", "source repair off: midpoint texture"); spanShutdown(); return false; }
    midA = midB = midLast = UINT64_MAX;
    {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = p010 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12; d.SampleDesc = {1, 0};
        d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        if (FAILED(gpu_->d11->CreateTexture2D(&d, nullptr, &repairOut))) { veyra::log::warn("pushcore", "source repair off: no NV12 / P010 UAV texture on this device"); spanShutdown(); return false; }
    }
    if (!regionList) {
        for (auto& a : regionAlloc) if (FAILED(gpu_->ctx.device()->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)))) { spanShutdown(); return false; }
        if (FAILED(gpu_->ctx.device()->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, regionAlloc[0].Get(), nullptr, IID_PPV_ARGS(&regionList)))) { spanShutdown(); return false; }
        regionList->Close();
    }
    if (!repairTimer.ready() && !repairTimer.init(gpu_->ctx.device(), gpu_->ring.queue(), 16)) veyra::log::warn("pushcore", "source repair: no GPU timestamps (its cost is not measured)");
    repairTimer.reset(); repairSpan = -1;
    spanVfgOk = true;
    keys.pairA = keys.pairB = UINT64_MAX; keys.guardPair = { SpanKeys::kNone, SpanKeys::kNone };
    spanGuard.set(useVfg || !CutGuardWanted(*on_.config) ? nullptr : MakeGuard(*gpu_, *on_.config, w, h, rgbFmt, "source repair"));   // VFG: the stream's own
    veyra::log::info("pushcore", std::format("source repair ready in {:.0f} ms: span stream {} at {}x{}, lookahead {}, graph {}x", msSince(t),
        spanMid == 1 ? "AMD FRC (midpoints: twos exact, threes at 0.25 / 0.75)" : spanMid == 2 ? "FSR 3.1 (midpoints: twos exact, threes at 0.25 / 0.75)" : spanIsFlow ? "PushFlow (tier 1)" : "VFG (timestep mode)",
        w, h, cascadeOn() ? pushmpc::held::kCascadeLookahead : pushmpc::held::kLookahead, ask.graphMultiplier));
    layInPathLog();   // logs which path the lay-in takes (the harness reads it)
    return true;
}
void SourceRepairStage::close() {
    if (spanLowInit.joinable()) spanLowInit.join();
    if (lowMade || lowPolicy.Dropped())
        veyra::log::info("pushcore", std::format("source repair: VFG Low span stream made {} time(s) ({} with the open), released {} time(s) while playing; {} parts repaired on it, {} spans still dropped over the budget",
            lowMade, lowEager, lowReleased, lowParts, lowPolicy.Dropped()));
    spanLow.shutdown(); spanLowState = 0; lowMade = lowReleased = lowParts = lowEager = 0; lowPolicy = {};
    spanVfg.shutdown(); spanFlow.shutdown(); shutdownMid(); spanGuard.set(nullptr); spanVfgOk = false; spanIsFlow = false; rgbSlots.clear(); keys.rgb.clear(); for (auto& rs : repSlots) rs = {}; repairOut.Reset(); repairPass.forgetViews();
}
void SourceRepairStage::lowSpanRelease(const char* why) {
    if (spanLowInit.joinable()) spanLowInit.join();
    if (spanLowState.load() == 2) { spanLow.shutdown(); ++lowReleased; veyra::log::info("pushcore", std::format("source repair: VFG Low span stream released ({}; {} Low parts so far)", why, lowParts)); }
    if (spanLowState.load() != kLowFailed) spanLowState = 0;
    keys.lowPairA = keys.lowPairB = UINT64_MAX; lowParity = 0;
}
// once per source frame on the submit thread: finish a load, make or release the Low stream
void SourceRepairStage::lowSpanPoll() {
    using namespace pushmpc::held;
    if (!spanVfgOk || spanIsFlow || spanMid) return;
    lowPolicy.Frame();
    const int st = spanLowState.load(std::memory_order_acquire);
    if ((st == 2 || st == kLowFailed) && spanLowInit.joinable()) {
        spanLowInit.join();
        if (st == 2) { ++lowMade; lowPolicy.Created(); }
        veyra::log::info("pushcore", st == 2 ? std::format("source repair: VFG Low span stream made in {:.0f} ms (the budget dropped {} spans in the last {} frames)", spanLowLoadMs.load(), lowPolicy.RecentDrops(), kLowWindow)
                                             : std::string("source repair: the VFG Low span stream did not start (spans over the budget stay dropped)"));
        return;
    }
    if (st == 2) { if (lowPolicy.WantRelease(true)) lowSpanRelease("no Low part for a while"); return; }
    if (st != 0 || spanQuality == 0 || lowPolicy.RecentDrops() < kLowWantDrops) return;
    const uint64_t freeB = gpu_->freeVideoMemory();
    if (!lowPolicy.WantCreate(spanQuality > 0, false, false, freeB)) {
        if (!lowMemLogged) { lowMemLogged = true; veyra::log::info("pushcore", std::format("source repair: no VFG Low span stream ({} MB of video memory free, needs {} MB)", freeB >> 20, kLowMinFreeBytes >> 20)); }
        return;
    }
    // Round 17: not while playing. Two offline captures stopped for good (no output, no log line, until killed 10 min
    // later), each right after this worker's VFG Low initialise had logged its start while the submit thread kept
    // issuing span work on the main stream (MEASURED twice on TV anime, x6, at the same scene; the cause inside the
    // VFG / CUDA calls is INFERRED, not isolated). The Low stream is made only in the open (lowSpanEager); spans over
    // the budget stay dropped (the frame as it is). PUSHMPC_LOW_LAZY=1 (TEST ONLY) brings the lazy make back.
    static const bool lazyOk = [] { const char* e = pm_env("PUSHMPC_LOW_LAZY"); return e && std::atoi(e) == 1; }();
    if (!lazyOk) {
        if (!lowLazyLogged) { lowLazyLogged = true; veyra::log::info("pushcore", "source repair: spans over the budget are dropped; no VFG Low span stream is made while playing (round 17: only in the open)"); }
        return;
    }
    spanLowState = 1;
    spanLowInit = std::thread([this] {
        const auto t = Clock::now();
        const bool ok = spanLow.initialize(gpu_->ctx, on_.config->runtimeDir, spanW, spanH, spanFmt, veyra::pipeline::FrameBatch::Capacity, 0u, false, false);
        if (ok) GuardRules(*on_.config, spanLow.cutGuard()); else spanLow.shutdown();
        spanLowLoadMs = msSince(t);
        spanLowState.store(ok ? 2 : kLowFailed, std::memory_order_release);
    });
}
void SourceRepairStage::lowSpanEager(bool quickGateArmed) {
    using namespace pushmpc::held;
    if (!spanVfgOk || spanIsFlow || spanMid) return;   // as the lazy make: a VFG span stream only
    const bool exists = spanLowState.load(std::memory_order_acquire) != 0 || spanLowInit.joinable();
    const bool want = EagerLowWanted(on_.config->haveSettings, on_.config->haveSettings ? on_.config->settings.heldFrames : 0u, quickGateArmed, on_.route->quickGraph, spanQuality > 0, exists, kLowMinFreeBytes);
    if (!want) return;   // live action, no quick graph's evidence, Low already, or the main stream at Low itself
    const uint64_t freeB = gpu_->freeVideoMemory();
    if (!EagerLowWanted(on_.config->haveSettings, on_.config->settings.heldFrames, quickGateArmed, on_.route->quickGraph, spanQuality > 0, exists, freeB)) {
        veyra::log::info("pushcore", std::format("source repair: no VFG Low span stream with the open ({} MB of video memory free, needs {} MB): it is made later if the budget drops spans",
            freeB >> 20, kLowMinFreeBytes >> 20));
        return;
    }
    const auto t = Clock::now();
    if (!spanLow.initialize(gpu_->ctx, on_.config->runtimeDir, spanW, spanH, spanFmt, veyra::pipeline::FrameBatch::Capacity, 0u, false, false)) {
        spanLow.shutdown();
        veyra::log::info("pushcore", "source repair: the VFG Low span stream did not start with the open (it is tried again if the budget drops spans)");
        return;
    }
    GuardRules(*on_.config, spanLow.cutGuard());
    spanLowLoadMs = msSince(t);
    spanLowState.store(2, std::memory_order_release);
    ++lowMade; ++lowEager; lowPolicy.Created();
    veyra::log::info("pushcore", std::format("source repair: VFG Low span stream made in {:.0f} ms (with the full graph's open: the quick graph's gate found held drawings, so this graph arms from its first frame)",
        spanLowLoadMs.load()));
}
// which path the lay-in takes, once per instance (the harness reads it; one path since round 10)
void SourceRepairStage::layInPathLog() {
    if (layInLogged) return;
    layInLogged = true;
    veyra::log::info("pushcore", "source repair lay-in: the GPU wait (the D3D11 context waits on the GPU for the span work; shipped)");
}
ID3D12GraphicsCommandList* SourceRepairStage::regionBegin() {
    const uint32_t a = regionListNext++ % 8;
    if (!gpu_->allocatorFree(regionAllocValue[a], "region list")) return nullptr;
    if (FAILED(regionAlloc[a]->Reset()) || FAILED(regionList->Reset(regionAlloc[a].Get(), nullptr))) return nullptr;
    regionCurAlloc = a;
    if (repairTimer.ready() && repairSpan < 0) {   // the first list of a repaired frame: its start time
        repairSpan = int(repairSpanNext++ % repairTimer.slots());
        repairTimer.begin(regionList.Get(), uint32_t(repairSpan), repairOf);
    }
    return regionList.Get();
}
// the end time of the repaired frame's span-stream work, resolved for collectRepairTimes
void SourceRepairStage::regionEndTiming() {
    if (repairSpan < 0) return;
    if (auto* l = regionBegin()) {
        repairTimer.end(l, uint32_t(repairSpan));
        if (regionSubmit()) repairTimer.submitted(uint32_t(repairSpan), gpu_->value12);
    }
    repairSpan = -1;
}
bool SourceRepairStage::regionSubmit() {
    if (FAILED(regionList->Close())) return false;
    ID3D12CommandList* lists[] = {regionList.Get()};
    gpu_->ring.queue()->ExecuteCommandLists(1, lists);
    if (gpu_->hrFail(gpu_->ring.queue()->Signal(gpu_->fence12.Get(), ++gpu_->value12), "D3D12 Signal(repair)")) return false;
    regionAllocValue[regionCurAlloc] = gpu_->value12;
    return true;
}
void SourceRepairStage::collectRepairTimes() {
    if (!repairTimer.ready()) return;
    repairTimer.collect(gpu_->fence12->GetCompletedValue(), [&](const TickSpan& s) { on_.timing->costRepair.add(s.ms(), s.seen); on_.timing->stage.time(pushmpc::stagecost::Repair, s.ms(), s.seen); on_.timing->spans.add(pushmpc::stagecost::Repair, s); });
}
// one midpoint call: out = mid(x, y) on the midpoint stream (keys say what x and y are, so a pair that starts where
// the last one ended feeds only its new end)
bool SourceRepairStage::midpoint(ID3D12Resource* x, uint64_t xKey, ID3D12Resource* y, uint64_t yKey, RgbSlot& out, uint64_t ready11) {
    ++midCalls;
    const int64_t step = int64_t(SourceIntervalMs(*on_.config, *on_.interval) * 10000.0);
    if (spanMid == 1) {
        auto feed = [&](ID3D12Resource* r, bool reset) {
            auto* l = regionBegin(); if (!l) return false;
            gpu_->ring.queue()->Wait(gpu_->fence11in12.Get(), ready11);
            gpu_->barrier(l, r, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
            const bool ok = spanFrc.capture(l, r);
            gpu_->barrier(l, r, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
            if (!regionSubmit() || !ok) return false;
            return spanFrc.generate(midPts += step, reset);
        };
        // after a reset AMF needs its warm-up repeat (PushFPS feeds its first frame twice): x twice, then y
        if (midLast != xKey && !(feed(x, true) && feed(x, false))) { midLast = UINT64_MAX; return false; }
        if (!feed(y, false)) { midLast = UINT64_MAX; return false; }
        midLast = yKey;
        auto* l = regionBegin(); if (!l) return false;
        if (out.readyValue11) gpu_->ring.queue()->Wait(gpu_->fence11in12.Get(), out.readyValue11);
        gpu_->barrier(l, out.res.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        const bool copied = spanFrc.copyOutput(l, out.res.Get());
        gpu_->barrier(l, out.res.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
        if (!regionSubmit()) return false;
        spanFrc.submitted();
        return copied;
    }
#ifdef VEYRA_FSR_PAIR_API
    if (spanMid == 2) {
        auto* l = regionBegin(); if (!l) return false;
        gpu_->ring.queue()->Wait(gpu_->fence11in12.Get(), ready11);
        if (out.readyValue11) gpu_->ring.queue()->Wait(gpu_->fence11in12.Get(), out.readyValue11);
        const bool ok = spanFsr.generatePair(l, x, y, fsrMotion.Get(), fsrDepth.Get(), out.res.Get(), midLast == xKey, float(SourceIntervalMs(*on_.config, *on_.interval)));
#ifdef PUSHMPC_SPAN_LINE
        if (ok && spanLineOk && on_.drawnNow->load(std::memory_order_relaxed) && !on_.hold->holdShed.load(std::memory_order_relaxed) &&
            spanLine.composePair(gpu_->ctx.device(), spanLineStager, l, x, y, nullptr, out.res.Get(), 0.5f)) ++spanLineCalls;
#endif
        if (!regionSubmit()) return false;
        midLast = ok ? yKey : UINT64_MAX;
        return ok;
    }
#endif
    (void)x; (void)y; (void)xKey; (void)yKey; (void)out; (void)ready11; (void)step;
    return false;
}
void SourceRepairStage::shutdownMid() {
    spanFrc.shutdown();
#ifdef VEYRA_FSR_PAIR_API
    spanFsr.shutdown();
#endif
#ifdef PUSHMPC_SPAN_LINE
    if (spanLineCalls) veyra::log::info("pushcore", std::format("source repair: doubled-line fallback on {} FSR midpoints", spanLineCalls));
    spanLine = veyra::pipeline::PushMpcLinePass{}; spanLineStager = veyra::pipeline::DescriptorStager{}; spanLineOk = false; spanLineCalls = 0;
#endif
    fsrMotion.Reset(); fsrDepth.Reset(); midSlot = {}; spanMid = 0; midA = midB = midLast = UINT64_MAX;
}
// the RGB copy of a source frame (converted once, cached in a small ring)
RgbSlot* SourceRepairStage::rgbOf(uint64_t seq) {
    if (const int i = keys.rgbFind(seq); i >= 0) return &rgbSlots[i];
    auto it = keys.slotOf.find(seq);
    if (it == keys.slotOf.end()) return nullptr;
    const uint32_t i = keys.rgbTurn(); auto& r = rgbSlots[i];
    const auto player = gpu_->player.held();
    if (!repairPass.toRgb(player, on_.slots->inSlots[it->second].tex.Get(), r.tex.Get(), (on_.config->stream.width + 1) & ~1u, (on_.config->stream.height + 1) & ~1u)) return nullptr;
    if (gpu_->hrFail(player->Signal(gpu_->fence11.Get(), ++gpu_->value11), "D3D11 Signal(rgb)")) return nullptr;
    keys.rgb[i] = seq; r.readyValue11 = gpu_->value11;
    return &r;
}

}  // namespace pushmpc::core
