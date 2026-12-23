// core_graph.cpp: the D3D12 device open, the community-route guards (DLSS-G port, RTX 30 backends), the frame generation method chain and the graph build. Out-of-line members of struct PushCore (core.h).cpp).
#include "engine/src/core.h"
#include "veyra/ngx/DlssgLite.h"   // kDlssgLiteActive
#include "engine/src/part_methods.h"
#include "../../base/env.h"   // the one environment reader
    // D3D12 device, fences, ingress state. Graph and egress come from buildGraph.
    auto PushCore::openDevices(ID3D11Device* device) -> int {
        d11 = device;
        if (FAILED(d11.As(&d11_1)) || FAILED(d11.As(&d11_5))) return fail("D3D11 device lacks ID3D11Device5 (Windows 10 1703+ shared fences)");
        d11->GetImmediateContext(&imm);
        if (FAILED(imm.As(&imm4))) return fail("D3D11 immediate context lacks ID3D11DeviceContext4");
        ComPtr<IDXGIDevice> dxgiDevice; ComPtr<IDXGIAdapter> adapter; DXGI_ADAPTER_DESC ad{};
        if (FAILED(d11.As(&dxgiDevice)) || FAILED(dxgiDevice->GetAdapter(&adapter)) || FAILED(adapter->GetDesc(&ad)))
            return fail("cannot read the D3D11 device's adapter");
        const uint64_t luid = (uint64_t(uint32_t(ad.AdapterLuid.HighPart)) << 32) | ad.AdapterLuid.LowPart;
        // Any DirectX 12 GPU (PushMPC 0.6): NVIDIA RTX runs the NGX stages; AMD, Intel and GTX run FSR / NIS, PushFlow,
        // FSR FG and AMD FRC, and the AMD NR runtimes (the graph skips the NGX core for them)
        family = pm::FamilyOf(ad.VendorId, ad.Description);
        nvidiaFlow = nvidiaFlowFact(ad.VendorId, ad.DeviceId, family, ad.Description).usable();
        veyra::log::info("pushcore", std::format("adapter vendor 0x{:04X} device 0x{:04X} family {} ({}), NVIDIA optical flow {}", ad.VendorId, ad.DeviceId, family,
                                                 pm::stored::Bytes(ad.Description), nvidiaFlow ? "usable" : "not usable"));
        // G11: RTX VSR through ZLUDA (RX 7000 / 9000): the unlock's decision, and its self-test in the background when this
        // adapter + driver has no result yet (only while a player has PushMPC open; FSR until it has passed)
        if (pmu::ZludaEligibleFamily(family)) {
            DXGI_ADAPTER_DESC1 d1{};
            if (findAdapter(luid, d1)) {
                zvsr = pushmpc::zludaVsrState(d1, family, driverVersionOf(d1.AdapterLuid), std::filesystem::path(runtimeDir), moduleDirectory());
                veyra::log::info("pushcore", "unlock " + pm::stored::Bytes(zvsr->decision.why) + (zvsr->elig.why.empty() ? std::string() : " [" + zvsr->elig.why + "]"));
                if (zvsr->decision.runSelfTest) {
                    std::string why;
                    const uint32_t scale = std::clamp<uint32_t>(stream.height ? (2160u + stream.height - 1) / stream.height : 2u, 1u, 4u);
                    if (!pushmpc::zludaVsrStartSelfTest(*zvsr, stream.width, stream.height, scale, why)) veyra::log::info("pushcore", "ZludaVsr self-test not started: " + why);
                }
            }
        }
        {
            wchar_t v[64]{};
            if (pm_env_w(L"CUDA_CACHE_DISABLE", v, 64) && wcscmp(v, L"0") != 0)
                veyra::log::warn("pushcore", "CUDA_CACHE_DISABLE is set (the user's own value, kept): RTX 30 VFG recompiles its kernels every session");
            if (GetModuleHandleW(L"nvcuda.dll")) veyra::log::info("pushcore", "nvcuda.dll was loaded before pushcore: CUDA_CACHE_MAXSIZE applies only if CUDA was not initialised yet");
            pm_env_w(L"CUDA_CACHE_MAXSIZE", v, 64);
            veyra::log::info("pushcore", "CUDA_CACHE_MAXSIZE=" + pm::stored::Bytes(v));
        }

        veyra::Status status = veyra::Status::Ok;
        veyra::gfx::DeviceContextDesc dd;
        constexpr auto kCommandSlots = 6;   // the engine's player graph: Veyra src/engine/PreviewGpuSession.cpp:14 (initialize: desc.commandSlotCount=6)
        dd.commandSlotCount = kCommandSlots;
        dd.requiredLuid = luid;
        if (!ctx.initialize(dd, status)) return fail(std::format("no D3D12 device on adapter LUID {:016X}", luid));
        if (ctx.adapter().luid != luid) return fail("D3D12 device is on a different adapter");
        // one command list per generated frame plus the rest of the graph, two source frames in flight: 16 slots were enough
        // for 8x, VFG 16x needs 32 (with 16 the ring wrapped inside one source frame and submit waited on the GPU: 35 ms at 16x)
        if (!ring.initialize(ctx.device(), ctx.directQueue(), ctx.fence(), ctx.fenceEvent(), 16 + 2 * (PUSHCORE_MAX_MULTIPLIER - 8), status))
            return fail("command ring did not start");
        ring.timeLists(true);   // the graph's whole work, list by list: the time account (frame_spans.h)
        // PushFPS playback (PreviewGpuSession::initialize) raises the process GPU scheduling class to its
        // "gpuPriority" preference, High when unset (the default). Same here, for parity under GPU contention.
        // pushcore_close puts the host process back to Normal when the last instance closes.
        veyra::gfx::requestGpuPriority(veyra::gfx::GpuPriority::High);
        {
            const auto gp = veyra::gfx::gpuPriorityStatus();
            veyra::log::info("pushcore", std::format("GPU scheduling priority class requested {} actual {} state {}", int(gp.requested), gp.actual, int(gp.state)));
        }

        // D3D11 -> D3D12 fence (PushFPS createInteropFence).
        HANDLE h = nullptr;
        if (hrFail(d11_5->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fence11)), "ID3D11Device5::CreateFence(shared)")) return PUSHCORE_ERROR;
        if (hrFail(fence11->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &h), "ID3D11Fence::CreateSharedHandle")) return PUSHCORE_ERROR;
        HRESULT hr = ctx.device()->OpenSharedHandle(h, IID_PPV_ARGS(&fence11in12));
        CloseHandle(h);
        if (hrFail(hr, "D3D12 OpenSharedHandle(D3D11 fence)")) return PUSHCORE_ERROR;
        // D3D12 -> D3D11 fence.
        if (hrFail(ctx.device()->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fence12)), "D3D12 CreateFence(shared)")) return PUSHCORE_ERROR;
        h = nullptr;
        if (hrFail(ctx.device()->CreateSharedHandle(fence12.Get(), nullptr, GENERIC_ALL, nullptr, &h), "D3D12 CreateSharedHandle(fence)")) return PUSHCORE_ERROR;
        hr = d11_5->OpenSharedFence(h, IID_PPV_ARGS(&fence12in11));
        CloseHandle(h);
        if (hrFail(hr, "ID3D11Device5::OpenSharedFence")) return PUSHCORE_ERROR;
        waitEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        (void)testReads.open(*this);

        frame = av_frame_alloc();
        if (!frame) return fail("no AVFrame");
        frame->format = AV_PIX_FMT_D3D11;
        frame->width = int(stream.width); frame->height = int(stream.height);
        frame->color_range = AVColorRange(stream.range);
        frame->colorspace = AVColorSpace(stream.matrix);
        frame->color_primaries = AVColorPrimaries(stream.primaries);
        frame->color_trc = AVColorTransferCharacteristic(stream.transfer);
        // EnhanceGraph::process av_frame_clone()s hardware frames: it must be reference counted.
        frame->buf[0] = av_buffer_create(&gDummy, 1, noFree, nullptr, AV_BUFFER_FLAG_READONLY);
        if (!frame->buf[0]) return fail("no AVBuffer");
        frame->data[0] = &gDummy;
        color = describeColor(stream);
        veyra::log::info("pushcore", std::format("devices ready adapter={} luid={:016X} (D3D11 and D3D12 on the same adapter)",
                                                 pm::stored::Bytes(ctx.adapter().description), luid));
        // Deband: prepared for every 8-bit SDR stream (its shaders are created here, so switching it on later is immediate);
        // 10-bit and HDR sources rarely band and are left untouched.
        if (stream.format == PUSHCORE_INPUT_NV12 && !hdrSource()) (void)deband.open(*this);
        grain.reads(*this, quickGraph, cutsSeen, *this);
        (void)grain.open(*this);   // a failure: why(), in the description below
        // Held-frame test: prepared for every stream (8-bit and 10-bit); it runs only while re-timing is asked for
        heldEligible = held.init(d11.Get());
        if (heldEligible) testReads.logSwitches();
        if (!heldEligible) veyra::log::warn("pushcore", "held-frame test unavailable (no re-timing): " + held.why());
        // the second pass (s against s - 2) for the live inserted-frame test; without it only flashes are found there
        held2Ok = heldEligible && held2.init(d11.Get());
        if (!ingressTimer.ready() && !ingressTimer.init(d11.Get())) veyra::log::info("pushcore", "time account: no D3D11 timestamps (the source's copy is not in it)");
        if (heldEligible && !routeTimer.ready() && !routeTimer.init(d11.Get())) veyra::log::info("pushcore", "held-frame route: no D3D11 timestamps (the test and the hold compose are not timed)");
        return PUSHCORE_OK;
    }
    auto PushCore::adapterLuid() const -> LUID { const uint64_t v = ctx.adapter().luid; LUID l{}; l.LowPart = DWORD(v & 0xFFFFFFFFu); l.HighPart = LONG(v >> 32); return l; }
    auto PushCore::portUnlock() const -> pmu::Unlock { return pmu::DlssgPortUnlock(ctx.adapter().vendorId, ctx.adapter().deviceId, family); }
    auto PushCore::portDlssgAllowed() const -> bool {
        const pmu::Unlock u = portUnlock();
        if (u == pmu::Unlock::Count) return false;
        const pmu::UnlockDecision d = portDlssgDecision(u, ctx.adapter().vendorId, ctx.adapter().deviceId, adapterLuid(), pmport::PortFilesPresent(runtimeDir));
        return d.on || d.runSelfTest;
    }
    auto PushCore::adapterKey() const -> std::wstring { return pmu::SelfTestKey(ctx.adapter().vendorId, ctx.adapter().deviceId, driverVersionOf(adapterLuid())); }
    // the port's self-test and its crash guard: adapter + driver + port version (a new port version tests again)
    auto PushCore::portKey() const -> std::wstring { return portSelfTestKey(ctx.adapter().vendorId, ctx.adapter().deviceId, adapterLuid()); }
    // an RTX 30 backend's record (runs, fails, crashes, timing) and crash guard: Transfusion per adapter + driver, the port
    // per adapter + driver + port version (a crash or timing of one port version never steers the choice under another)
    auto PushCore::routeKey(pmu::DlssgRoute r) const -> std::wstring { return r == pmu::DlssgRoute::Port ? portKey() : adapterKey(); }
    auto PushCore::dmlVfgAllowed() const -> bool {
        // P832: NVIDIA only without native VFG (RTX 20, GTX), or where it is scored
        if (!pushmpc::parts::runsOn("core-dml", "nvidia.vfg", ctx.adapter().vendorId, family) || ctx.adapter().isSoftware) return false;
        return dmlVfgDecide(ctx.adapter().vendorId, ctx.adapter().deviceId, adapterLuid(), runtimeDir, family).available;
    }
    auto PushCore::communityAllowed(pmu::Unlock u, bool files) const -> bool {
        const pmu::UnlockDecision d = communityDecision(u, ctx.adapter().vendorId, ctx.adapter().deviceId, adapterLuid(), files, L"not installed");
        return d.on || d.runSelfTest;
    }
    auto PushCore::helixFgAllowed() const -> bool { const auto on = pushmpc::installed::OnOf(ctx.adapter().luid); return pushmpc::parts::runsOn(pushmpc::parts::kOwnPart, "helix.fg", ctx.adapter().vendorId, family) && communityAllowed(pmu::Unlock::HelixFg, bool(pushmpc::installed::Whole(pmhelix::kFg, pushmpc::installed::Look::Bytes, &on))); }
    // false: an earlier self-test of this unlock (key) ended its player process (recorded as a failure now; pmu::GuardOpen)
    auto PushCore::testBegin(CommunityTest& t, const std::wstring& key) -> bool {
        t.active = true; t.count = 0; t.seen = 0;
        if (t.recorded || t.joined) return true;
        t.key = key;
        uint32_t other = 0;
        const pmu::GuardOpened g = pmu::GuardOpen(t.u, key, &other);
        const std::string n = pm::stored::Bytes(pmu::UnlockName(t.u));
        t.joined = g == pmu::GuardOpened::Owner || g == pmu::GuardOpened::Joined || g == pmu::GuardOpened::Waits;
        if (g == pmu::GuardOpened::Joined) veyra::log::info("pushcore", std::format("self-test {}: this player runs it already; this graph joins it", n));
        if (g == pmu::GuardOpened::Waits) veyra::log::info("pushcore", std::format("self-test {}: player process {} runs it now; this one uses its result", n, other));
        if (g != pmu::GuardOpened::Crashed) return true;
        t.recorded = true;
        veyra::log::info("pushcore", std::format("self-test {}: FAIL ({})", n, pm::stored::Bytes(pm::unlock::kCrashReason)));
        return false;
    }
    void PushCore::testRecord(CommunityTest& t, bool pass, const std::string& why) {
        if (t.recorded) return;
        t.recorded = true;
        if (pmu::GuardRecord(t.u, t.key, pass, std::wstring(why.begin(), why.end())))
            veyra::log::info("pushcore", std::format("self-test {}: {} ({})", pm::stored::Bytes(pmu::UnlockName(t.u)), pass ? "pass" : "FAIL", why));
    }
    void PushCore::testEnd(CommunityTest& t) {   // clean close before a result: not a failure (pmu::GuardClose)
        if (t.joined) pmu::GuardClose(t.u, t.key);
        t.joined = false; t.active = false;
    }
    auto PushCore::transfusionUsable() const -> bool {
        wchar_t v[4]{};
        if (pm_env_w(L"VEYRA_DISABLE_AMPERE_MFG_UNLOCK", v, 4) > 0 && gDlssgLatch.load() != int(pmu::DlssgRoute::Port)) return false;
        return fileExists(std::filesystem::path(runtimeDir) / L"nvngx_dlssg.dll");
    }
    auto PushCore::chooseRoute(bool wantLite) -> pmu::DlssgRouteChoice {
        if (!routeCrashesChecked) {   // a backend's graph was running when its process ended: count a crash, once
            routeCrashesChecked = true;
            for (pmu::DlssgRoute r : { pmu::DlssgRoute::Transfusion, pmu::DlssgRoute::Port }) {
                const std::wstring key = routeKey(r);   // a port guard of another port version: cleared, not counted
                std::wstring running;
                pmu::DlssgRouteRecord rec = pmu::ReadDlssgRoute(r, key, &running);
                if (running.empty() || gDlssgLatch.load() != int(pmu::DlssgRoute::None)) continue;
                if (running == key) { ++rec.crashes; pmu::WriteDlssgRoute(r, key, rec); veyra::log::warn("pushcore", std::format("DLSS-G backend {}: the last player process ended while it ran (crash {})", pm::stored::Bytes(pmu::DlssgRouteName(r)), rec.crashes)); }
                pmu::SetDlssgRouteRunning(r, {});
            }
        }
        pmu::DlssgRouteInputs in;
        const pmu::UnlockDecision pd = portDlssgDecision(pmu::Unlock::AmpereDlssg, ctx.adapter().vendorId, ctx.adapter().deviceId, adapterLuid(), pmport::PortFilesPresent(runtimeDir));
        in.portUsable = pd.on || pd.runSelfTest;
        in.portPassed = pd.on && !pd.runSelfTest;
        in.portForced = pmu::ReadUnlockMode(pmu::Unlock::AmpereDlssg) == pmu::UnlockMode::On;
        in.transfusionUsable = transfusionUsable();
        in.wantLite = wantLite;
        in.latch = pmu::DlssgRoute(gDlssgLatch.load());
        in.transfusion = pmu::ReadDlssgRoute(pmu::DlssgRoute::Transfusion, adapterKey());
        std::wstring portStored;
        const std::wstring pkey = portKey();
        in.port = pmu::ReadDlssgRoute(pmu::DlssgRoute::Port, pkey, nullptr, &portStored);
        static std::atomic<bool> portDropLogged{false};   // the dropped older record: one line per process
        if (const std::wstring drop = pmu::PortRouteDropWhy(portStored, pkey, adapterKey(), portVersionW()); !drop.empty() && !portDropLogged.exchange(true))
            veyra::log::info("pushcore", "RTX 30 DLSS-G backend: " + pm::stored::Bytes(drop));
        pmu::DlssgRouteChoice c = pmu::ChooseDlssgRoute(in);
        if (routeForce != pmu::DlssgRoute::None) { c.route = routeForce; c.lite = wantLite && routeForce == pmu::DlssgRoute::Port; c.why = L"the other backend after a failed start"; }
        veyra::log::info("pushcore", std::format("RTX 30 DLSS-G backend: {}{} ({})", pm::stored::Bytes(pmu::DlssgRouteName(c.route)), c.lite ? " FG Lite" : "", pm::stored::Bytes(c.why)));
        return c;
    }
    // the other backend may still start in this process after `failed` did not start
    auto PushCore::otherRouteAfterFailure(pmu::DlssgRoute failed) const -> pmu::DlssgRoute {
        if (failed == pmu::DlssgRoute::None) return pmu::DlssgRoute::None;
        const pmu::DlssgRoute other = failed == pmu::DlssgRoute::Port ? pmu::DlssgRoute::Transfusion : pmu::DlssgRoute::Port;
        if (routeTried & (1u << int(other))) return pmu::DlssgRoute::None;
        const int latch = gDlssgLatch.load();
        if (latch != int(pmu::DlssgRoute::None) && latch != int(other)) return pmu::DlssgRoute::None;   // the failed one already touched the process
        if (failed == pmu::DlssgRoute::Transfusion && !veyra::ngx::FgCompatibilitySession::processHealthy()) return pmu::DlssgRoute::None;
        if (other == pmu::DlssgRoute::Port && !portDlssgAllowed()) return pmu::DlssgRoute::None;
        if (other == pmu::DlssgRoute::Transfusion && !transfusionUsable()) return pmu::DlssgRoute::None;
        return other;
    }
    void PushCore::routeFailed(const std::string& why) {
        if (routeGraph == pmu::DlssgRoute::None) return;
        const std::wstring key = routeKey(routeGraph);
        pmu::DlssgRouteRecord rec = pmu::ReadDlssgRoute(routeGraph, key);
        ++rec.fails;
        pmu::WriteDlssgRoute(routeGraph, key, rec);
        pmu::SetDlssgRouteRunning(routeGraph, {});
        routeTried |= 1u << int(routeGraph);
        veyra::log::warn("pushcore", std::format("DLSS-G backend {} did not start ({}; fails {})", pm::stored::Bytes(pmu::DlssgRouteName(routeGraph)), why, rec.fails));
        routeGraph = pmu::DlssgRoute::None;
    }
    // a DLSS-G graph on the port or an RTX 30 backend failed: the port's self-test result and the backend's record
    void PushCore::dlssgFailed(const std::string& why) {
        if (portGraph) testRecord(portTest, false, why);
        routeFailed(why);
    }
    // clean end of an RTX 30 backend's graph: clear its crash guard, store the measurement (>= 120 full-batch frames)
    void PushCore::routeGraphEnded() {
        if (routeGraph == pmu::DlssgRoute::None) return;
        const std::wstring key = routeKey(routeGraph);
        pmu::SetDlssgRouteRunning(routeGraph, {});
        constexpr auto kRouteSamplesMin = 120;   // NO SOURCE yet (no measurement behind it): a named workaround, owed a measured value or policy data
        if (routeSamples.size() >= kRouteSamplesMin) {
            std::vector<double> v = routeSamples;
            std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
            const double med = v[v.size() / 2];
            pmu::DlssgRouteRecord rec = pmu::ReadDlssgRoute(routeGraph, key);
            rec.msPerGen = rec.runs == 0 || rec.msPerGen <= 0 ? med : rec.msPerGen * 0.5 + med * 0.5;
            ++rec.runs;
            pmu::WriteDlssgRoute(routeGraph, key, rec);
            veyra::log::info("pushcore", std::format("DLSS-G backend {}: {:.3f} ms per generated frame at 4K over {} frames (run {}, average {:.3f})",
                                                     pm::stored::Bytes(pmu::DlssgRouteName(routeGraph)), med, v.size(), rec.runs, rec.msPerGen));
        }
        routeSamples.clear();
        routeGraph = pmu::DlssgRoute::None;
    }

    // the guard's flow: 0 none, 1 NVIDIA's (a host without PushMPC settings: the session's provider), 2 FidelityFX's on any GPU
    // (TEST ONLY calibration); PUSHMPC_CUT_FLOW=0/1/2 overrides
    auto PushCore::guardFlowMode() const -> int {
        if (!CutGuardWanted(*this)) return 0;
        int m = haveSettings ? 0 : 1;
        if (const char* e = pm_env("PUSHMPC_CUT_FLOW")) m = std::atoi(e);
        return m;
    }
    // The frame generation methods to try, in order, with a multiplier cap each: the asked-for one first, then the
    // next best this GPU can run, and at the end no frame generation (the open must
    // not fail because of one backend: the rest of the picture work still runs). asked: the method the settings ask for
    // (the chain's head before this GPU's filter; PUSHCORE_FG_NONE at FG off), so one this GPU cannot run is a named fallback.
    auto PushCore::fallbackChain(uint32_t& asked) const -> std::vector<std::pair<uint32_t, uint32_t>> {
        std::vector<std::pair<uint32_t, uint32_t>> c;
        asked = PUSHCORE_FG_NONE;
        const uint32_t m = std::clamp<uint32_t>(settings.multiplier, 1, PUSHCORE_MAX_MULTIPLIER);
        if (m < 2) { c.push_back({pm::motion::activeFg(settings.fgBackend, m), 1}); return c; }   // FG off: no method, nothing to fall back from
        const bool nvidia = pm::NvidiaRuntimes(family), amd = pm::AmdRuntimes(family);
        auto add = [&](uint32_t b, uint32_t cap) {
            if (asked == PUSHCORE_FG_NONE) asked = b;
            // P633: DirectML VFG on AMD / Intel / other; P832: and on NVIDIA without native VFG (RTX 20, GTX)
            if (b == PUSHCORE_FG_VFG && !pm::NativeVfg(family) && !dmlVfgAllowed()) return;
            if ((b == PUSHCORE_FG_DLSSG || b == PUSHCORE_FG_NVOF) && !nvidia) return;
            if (b == PUSHCORE_FG_DLSSG && portUnlock() == pmu::Unlock::TuringDlssg && !portDlssgAllowed()) return;
            if (b == PUSHCORE_FG_VPL && !pm::IntelRuntimes(family)) return;
            if (b == PUSHCORE_FG_HELIXFG && !helixFgAllowed()) return;
            for (const auto& e : c) if (e.first == b && e.second == cap) return;
            c.push_back({b, cap});
        };
        // the upstream maxima: HelixSR 3.4.1 frame generation 2x-6x (PushCoreHelix.h:6); DLSS-G MaxGeneratedFrames 1..5, 5 = 6x (PushCoreDlssgPort.h:53)
        constexpr auto kHelixFgCap = 6, kDlssgCap = 6;
        switch (settings.fgBackend) {
        case PUSHCORE_FG_DLSSG: add(PUSHCORE_FG_DLSSG, 8); if (m > 4) add(PUSHCORE_FG_DLSSG, 4); if (m > 2) add(PUSHCORE_FG_DLSSG, 2); add(PUSHCORE_FG_PUSHFLOW, PUSHCORE_MAX_MULTIPLIER); add(PUSHCORE_FG_FSR, 2); break;
        case PUSHCORE_FG_PUSHFLOW: add(PUSHCORE_FG_PUSHFLOW, PUSHCORE_MAX_MULTIPLIER); add(PUSHCORE_FG_HELIXFG, kHelixFgCap); add(PUSHCORE_FG_FSR, 2); if (amd) add(PUSHCORE_FG_AMDFRC, 2); break;
        // G10: XeFG at the asked multiplier, at 4x / 2x when more does not start (the MFG unlock refused), then PushFlow, FSR FG
        case PUSHCORE_FG_XEFG: add(PUSHCORE_FG_XEFG, 8); if (m > 4) add(PUSHCORE_FG_XEFG, 4); if (m > 2) add(PUSHCORE_FG_XEFG, 2); add(PUSHCORE_FG_PUSHFLOW, PUSHCORE_MAX_MULTIPLIER); add(PUSHCORE_FG_FSR, 2); if (amd) add(PUSHCORE_FG_AMDFRC, 2); break;
        case PUSHCORE_FG_FSR: add(PUSHCORE_FG_FSR, 2); add(PUSHCORE_FG_PUSHFLOW, PUSHCORE_MAX_MULTIPLIER); if (amd) add(PUSHCORE_FG_AMDFRC, 2); break;
        case PUSHCORE_FG_AMDFRC: add(PUSHCORE_FG_AMDFRC, 2); add(PUSHCORE_FG_FSR, 2); add(PUSHCORE_FG_PUSHFLOW, PUSHCORE_MAX_MULTIPLIER); break;
        case PUSHCORE_FG_NVOF: add(PUSHCORE_FG_NVOF, 2); add(PUSHCORE_FG_FSR, 2); add(PUSHCORE_FG_PUSHFLOW, PUSHCORE_MAX_MULTIPLIER); break;
        case PUSHCORE_FG_VPL: add(PUSHCORE_FG_VPL, 8); add(PUSHCORE_FG_PUSHFLOW, PUSHCORE_MAX_MULTIPLIER); add(PUSHCORE_FG_FSR, 2); break;
        case PUSHCORE_FG_HELIXFG: add(PUSHCORE_FG_HELIXFG, 8); if (m > 2) add(PUSHCORE_FG_HELIXFG, 2); add(PUSHCORE_FG_PUSHFLOW, PUSHCORE_MAX_MULTIPLIER); add(PUSHCORE_FG_FSR, 2); if (amd) add(PUSHCORE_FG_AMDFRC, 2); break;
        default: add(PUSHCORE_FG_VFG, PUSHCORE_MAX_MULTIPLIER); add(PUSHCORE_FG_DLSSG, kDlssgCap); add(PUSHCORE_FG_PUSHFLOW, PUSHCORE_MAX_MULTIPLIER); add(PUSHCORE_FG_FSR, 2); if (amd) add(PUSHCORE_FG_AMDFRC, 2); break;
        }
        c.push_back({PUSHCORE_FG_NONE, 1});
        return c;
    }
 auto PushCore::implOf(const PushCoreSettings& s) -> uint32_t { return pushmpc::eabi::Resolve(s, pushmpc::eabi::MayOf(s), false, true).implKey(); }   // E-ABI EXT_IMPL_PICK, as resolved (gate: may hold)
    auto PushCore::buildGraph() -> int {
        builtFg = settings.fgBackend; builtSr = settings.srMethod; builtTier = settings.fgTier; builtGuard = settings.cutGuard != 0; builtSubtitles = settings.subtitleHold != 0; builtHeld = settings.heldFrames != 0; builtAnimMode = settings.animationMode; builtHoldFlags = settings.holdFlags; builtAnimeSr = settings.animeSrModel; builtHud = settings.hudLock != 0; builtImpl = implOf(settings); builtAreas = areasAsked(settings);
        builtIntelSr = settings.sr != 0; builtIntelTarget = settings.srTarget; builtIntelMult = settings.multiplier;
        if (!haveSettings) { tryFg = PUSHCORE_FG_VFG; tryMultiplierCap = PUSHCORE_MAX_MULTIPLIER; const int r = buildGraphOnce(); runFg = fg ? PUSHCORE_FG_VFG : PUSHCORE_FG_NONE; return r; }
        uint32_t asked = PUSHCORE_FG_NONE;
        const auto chain = fallbackChain(asked);
        // a method this GPU cannot run never enters the chain; it is named (log, status line), not swapped in silently
        std::string notes = asked != chain.front().first ? std::format("{} does not run on this GPU; ", fgName(asked)) : std::string();
        fgFellBack = false;
        routeTried = 0; routeForce = pmu::DlssgRoute::None;
        for (size_t i = 0; i < chain.size(); ++i) {
            tryFg = chain[i].first; tryMultiplierCap = chain[i].second;
            lastFailed = veyra::engine::FailedBackend::None;
            lastRouteFailed = pmu::DlssgRoute::None;
            const int r = buildGraphOnce();
            // with an optional way to enlarge the upscaler itself has no word yet: the same start without it says whether it runs here
            if (r != PUSHCORE_OK) own.failed(srWay != pm::SrWay::Once && lastFailed == veyra::engine::FailedBackend::Sr ? veyra::engine::FailedBackend::Memory : lastFailed, error);
            routeForce = pmu::DlssgRoute::None;
            if (r == PUSHCORE_OK) {
                runFg = fg || vplOn ? tryFg : PUSHCORE_FG_NONE;
                fgFellBack = i > 0 || tryFg != asked;
                fgNote = notes.empty() ? std::string() : notes + std::string(fgName(runFg));
                if (fgFellBack) veyra::log::warn("pushcore", "frame generation fallback: " + fgNote);
                return r;
            }
            if (deviceLost) return r;
            // what failed goes, not the engine (start_rule.h): the next frame generation method, or the same start without the upscaler / Neural Rendering / HDR
            using Piece = veyra::engine::FailedBackend;
            using pushmpc::start::Failed;
            const Failed piece = lastFailed == Piece::Fg ? Failed::Fg : lastFailed == Piece::Sr || lastFailed == Piece::Dlaa ? Failed::Sr : lastFailed == Piece::Nr ? Failed::Nr
                : lastFailed == Piece::VideoHdr ? Failed::Hdr : lastFailed == Piece::NgxCore ? Failed::Ngx : lastFailed == Piece::OpticalFlow ? Failed::Flow : Failed::Other;
            const pushmpc::start::Asked was{options.sr ? runSr : PUSHCORE_SR_METHOD_NONE, options.nr, pm::NvidiaRuntimes(family), options.settings.videoHdr.enabled, tryFg == PUSHCORE_FG_DLSSG, i + 1 < chain.size(), pm::SrWayBit(srWay)};
            const auto next = pushmpc::start::After(piece, was, losses.bits);
            if (next.act == pushmpc::start::Next::Stop) return r;
            if (next.act == pushmpc::start::Next::Without) {
                const std::string who = pushmpc::start::NamesOf(was, next.lost);
                lossNote += std::format("{}{} did not start ({})", lossNote.empty() ? "" : "; ", who, error);
                veyra::log::warn("pushcore", std::format("{} did not start ({}): the same start without it", who, error));
                losses.bits |= next.lost;
                teardownGraph();
                error.clear();
                --i;
                continue;
            }
            // RTX 30 DLSS-G: the other backend first (when this process may still take it), then the rest of the chain
            if (tryFg == PUSHCORE_FG_DLSSG && lastRouteFailed != pmu::DlssgRoute::None) {
                const pmu::DlssgRoute other = otherRouteAfterFailure(lastRouteFailed);
                lastRouteFailed = pmu::DlssgRoute::None;
                if (other != pmu::DlssgRoute::None) {
                    veyra::log::warn("pushcore", std::format("DLSS-G did not start on {}: trying {}", pm::stored::Bytes(pmu::DlssgRouteName(other == pmu::DlssgRoute::Port ? pmu::DlssgRoute::Transfusion : pmu::DlssgRoute::Port)), pm::stored::Bytes(pmu::DlssgRouteName(other))));
                    teardownGraph();
                    error.clear();
                    routeForce = other;
                    --i;
                    continue;
                }
            }
            notes += std::format("{}{} did not start ({}); ", fgName(tryFg), chain[i].second < std::min<uint32_t>(settings.multiplier, PUSHCORE_MAX_MULTIPLIER) ? std::format(" at {}x", std::min(settings.multiplier, chain[i].second)) : std::string(), error);
            veyra::log::warn("pushcore", std::format("{} did not start (failed backend {}): trying {}", fgName(tryFg), int(lastFailed), fgName(chain[i + 1].first)));
            teardownGraph();
            error.clear();
        }
        return PUSHCORE_ERROR;
    }
    // what this graph opens itself with a maker's file: the method (part_methods.h Files::Core) and the graph's piece it is
    auto PushCore::ownMethods(bool anime, bool zluda) const -> std::vector<OwnMethod> {
        using pushmpc::parts::own; using veyra::engine::FailedBackend;
        std::vector<OwnMethod> l; const bool nvidia = pm::NvidiaRuntimes(family);
        if (!haveSettings) return l;
        if (gd.enableSr) {
            const uint32_t m = settings.animeSrModel;
            const char* up = zluda ? own("zluda.vsr")
                : anime ? m == PUSHCORE_ANIME_SR_ANIMESR_V2 ? own("anime.animesr") : m >= PUSHCORE_ANIME_SR_CUNNY_FAST && m <= PUSHCORE_ANIME_SR_CUNNY_8X32 ? own("anime.cunny") : own("anime.artcnn")
                : hlxGraph ? pushmpc::parts::hlxFsr4(ctx.adapter().vendorId, family) == 2 ? own("helix.fsr4full") : own("helix.fsr4lite")
                : runSr == PUSHCORE_SR_METHOD_DLSS ? own("nvidia.dlss")
                : runSr == PUSHCORE_SR_METHOD_RTX && nvidia && veyra::engine::ngxVideoSr(gd.finalSrQuality()) ? own("nvidia.rtxvsr") : nullptr;
            if (up) l.push_back({up, FailedBackend::Sr});
        }
        if (gd.convertVideoHdr()) l.push_back({own("nvidia.rtxhdr"), FailedBackend::VideoHdr});
        if (gd.enableNr && nvidia) l.push_back({options.settings.nrRuntime == veyra::engine::NrRuntime::NvidiaOriginal ? own("nvidia.nroriginal") : own("nvidia.nr"), FailedBackend::Nr});
        if (options.fg && veyra::engine::presentSinkFrameGeneration(options.settings.frameGenerationBackend)) l.push_back({own("intel.xefg"), FailedBackend::Fg});
        else if (gd.enableFg && helixFgGraph) l.push_back({own("helix.fg"), FailedBackend::Fg});
        else if (gd.enableFg && gd.frameGenerationBackend == veyra::engine::FrameGenerationBackend::Dlss) l.push_back({portGraph ? own("port.dlssg") : gd.dlssgLite ? own("nvidia.dlssglite") : own("nvidia.dlssg"), FailedBackend::Fg});
        return l;
    }
    auto PushCore::runsOwn(veyra::engine::FailedBackend piece) const -> bool {
        using veyra::engine::FailedBackend;
        if (!graph) return false;
        switch (piece) {
        case FailedBackend::Sr: return gd.externalSr ? graph->externalSrActive() && !graph->externalSrLost() : graph->srEnabled() && !graph->pushMpcSrPlain() && !graph->pushMpcVfxFallback();
        case FailedBackend::VideoHdr: return graph->videoHdrActive();
        case FailedBackend::Nr: return graph->nrEnabled();
        case FailedBackend::Fg: return xroute.on() || graph->fgEnabled() && (portGraph || !gd.dlssgLite || graph->dlssgLiteState() == veyra::ngx::kDlssgLiteActive);
        default: return false;
        }
    }
    // Graph in PushFPS's playback configuration, plus egress for its output pool.
    auto PushCore::buildGraphOnce() -> int {
        using namespace veyra;
        engine::EnhancementSettings s;
        std::optional<engine::ChainRuntimeOrder> order;
        if (!loadSettings(s, order)) return PUSHCORE_ERROR;
        loadedSettings = s; loadedOrder = order;
        options = engine::PlayerOptions::from(s, order);
        if (cfgSr >= 0) options.sr = cfgSr != 0;
        if (cfgFg >= 0) options.fg = cfgFg != 0;
        if (cfgMultiplier >= 2) options.fgMultiplier = uint32_t(std::clamp(cfgMultiplier, 2, int(PUSHCORE_MAX_MULTIPLIER)));
        if (options.settings.frameGenerationBackend == engine::FrameGenerationBackend::AmdVfg)   // P633: DirectML VFG at most 8x
            options.fgMultiplier = std::min(options.fgMultiplier, pushmpc::dmlvfg::kMaxMultiplier);
        if (cfgVfgQuality >= 0) options.settings.vfgQuality = pushmpc::dmlvfg::ClampQuality(options.settings.frameGenerationBackend == engine::FrameGenerationBackend::AmdVfg, uint32_t(cfgVfgQuality));   // P639
        // XeSS presents on its own swap chain: only pushcore's XeFG route (XefgStage, the headless shim) takes it
        const bool xefgRoute = options.fg && engine::presentSinkFrameGeneration(options.settings.frameGenerationBackend);
        if (xefgRoute && !(haveSettings && tryFg == PUSHCORE_FG_XEFG))
            return fail("the saved frame generation method presents on its own (XeSS) and cannot feed a renderer");

        const bool hdrTransfer = hdrSource();
        gd = {};
        // Intel VSR before the graph: the graph's source is the upscaled frame
        const uint32_t srcW = ivsrOn ? ivsrW : stream.width, srcH = ivsrOn ? ivsrH : stream.height;
        frame->width = int(srcW); frame->height = int(srcH);
        gd.sourceWidth = srcW; gd.sourceHeight = srcH;
        // EngineController: hdrInput = the source's colour is on the HDR path (PQ/HLG)
        gd.hdrInput = hdrTransfer;
        gd.highQualityPresentation = true;   // EngineController: every source (presenter only)
        gd.captureBitDepth = stream.format == PUSHCORE_INPUT_P010 ? 10 : 8;
        engine::StageRequest r;              // EngineController stageRequest() for an ordinary file
        r.nr = options.nr; r.sr = options.sr; r.fg = options.fg; r.fgMultiplier = options.fgMultiplier;
        r.width = srcW; r.height = srcH;
        r.stillImage = false; r.exportJob = false; r.liveSource = false; r.uncompressedSource = false;
        r.nvidiaAdapter = ctx.adapter().isNvidia; r.amdNr = pm::AmdRuntimes(family);   // AMD: NR on the AMD runtimes
        // G11: RTX VSR through ZLUDA: the RTX VSR stage is described as on NVIDIA (describeStages keeps RTX VSR qualities
        // only for an NVIDIA adapter); every NVIDIA-only FG / HDR choice was already taken out in buildFromPushMpc
        const bool zludaRun = haveSettings && runSr == PUSHCORE_SR_METHOD_ZLUDA_VSR && options.sr && zvsr;
        if (zludaRun) r.nvidiaAdapter = true;
        r.nodeOrder = options.nodeOrder ? &*options.nodeOrder : nullptr;
        const bool animeRun = haveSettings && runSr == PUSHCORE_SR_METHOD_PMML && options.sr;
        if (animeRun) r.nvidiaAdapter = true;   // the RTX VSR stage is described; the anime upscaler takes it (externalSr)
        // PushFPS Crosshair Hold / Subtitle Hold: process-wide switches PushFPS's UI sets (PushOverlay.h), read by
        // describeStages. Crosshair Hold is never for video; Subtitle Hold follows PushMPC's setting, set right before each
        // graph is described (instances in one process describe their graphs one at a time, under the open / reload path).
        veyra::pipeline::pushoverlay::setWanted(false);
        // Anime round 5 (item 4): the sign hold is that Subtitle Hold pass over the whole picture with PushFPS's text gate
        // (the anime signs hunks of the engine patch named in scripts/engine-pin.json: pushoverlay::signZoneFor / signGate), for PUSHCORE_HOLD_SIGNS; it composes only
        // while the picture is animation and the budget has room (signsPoll below).
        signsOn = haveSettings && (settings.holdFlags & PUSHCORE_HOLD_SIGNS) != 0 && heldRoute();
#ifdef PUSHFPS_ANIME_SIGNS
        veyra::pipeline::pushoverlay::setSignsWanted(signsOn);
#ifdef PUSHFPS_SIGN_GATE_CHOICE
        // which text gate (the engine patch named in scripts/engine-pin.json): the caller's per-class choice
        veyra::pipeline::pushoverlay::setSignsStrict((settings.holdFlags & PUSHCORE_HOLD_SIGNS_STRICT) != 0);
#endif
#else
        signsOn = false;   // a PushFPS without the anime signs hunks: no sign zone
#endif
        veyra::pipeline::pushoverlay::setSubtitlesWanted(haveSettings && pushmpc::eabi::PushSubtitlesWanted(eabi, settings.subtitleHold != 0, signsOn));   // the one subtitle rule (eabi::PicksRun)
        // item 6: NVOF FG line-art protection (the NVOF line hunks of the engine patch named in scripts/engine-pin.json: PushMpcLinePass after FidelityFX's blend);
        // the graph makes it only for NVOF FG, it composes on animation while the budget has room (signsPoll below)
        lineNvofOn = haveSettings && (settings.holdFlags & PUSHCORE_HOLD_LINE_ART) != 0 && heldRoute();
#ifdef PUSHMPC_NVOF_LINE_PASS
        veyra::pipeline::lineart::setWanted(lineNvofOn);
#else
        lineNvofOn = false;
#endif
        subtitleState.store(0, std::memory_order_relaxed); subtitlePixels.store(0, std::memory_order_relaxed);
        srPlain.store(false, std::memory_order_relaxed);
        subCompose = false; subOnRun = subOffRun = 0; lineNvofCompose = true;
        hudState.store(0, std::memory_order_relaxed); hudPixels.store(0, std::memory_order_relaxed); hudMoving.store(0, std::memory_order_relaxed);
        hudGate = pushmpc::hud::AutoGate(pushmpc::hud::kOff);   // the first submit makes the one of its setting
        engine::describeStages(r, options.snapshot(), gd);
        gd.noFeatures = false;
        gd.runtimeAbsPath = runtimeDir;
        // DLSS-G through the community port (RTX 20 / GTX 16 always; RTX 30 when pmu::ChooseDlssgRoute picks it): its
        // runtime folder goes first in NGX's search path (patch hunk EnhanceGraphDesc::pushMpcDlssgDirectory); the port's
        // backend is installed once per process, before NGX starts
        portGraph = false;
        routeGraph = pmu::DlssgRoute::None;
        routeSamples.clear();
        const pmu::Unlock pu = portUnlock();
        if (options.fg && options.settings.frameGenerationBackend == engine::FrameGenerationBackend::Dlss && pu != pmu::Unlock::Count) {
            bool usePort = pu == pmu::Unlock::TuringDlssg, lite = false;
            if (pu == pmu::Unlock::AmpereDlssg) {
                const pmu::DlssgRouteChoice rc = chooseRoute(haveSettings && settings.fgLite != 0);
                if (rc.route == pmu::DlssgRoute::None) { lastFailed = engine::FailedBackend::Fg; return fail("RTX 30 DLSS-G: " + pm::stored::Bytes(rc.why)); }
                usePort = rc.route == pmu::DlssgRoute::Port;
                lite = rc.lite;
                routeGraph = rc.route;
                pmu::SetDlssgRouteRunning(routeGraph, routeKey(routeGraph));   // crash guard of this backend (the port's with its version)
            }
            if (usePort) {
                portTest.u = pu;
                if (!testBegin(portTest, portKey())) {
                    lastFailed = engine::FailedBackend::Fg;
                    lastRouteFailed = routeGraph;
                    routeFailed("an earlier self-test did not finish");
                    return fail("DLSS-G port: an earlier self-test did not finish");
                }
                const auto& port = pmport::EnsurePort(runtimeDir, veyra::runtime::logsDirectory() / L"dlssg-port.log", 5, lite);
                if (port.touched) gDlssgLatch.store(int(pmu::DlssgRoute::Port));
                const bool hostOk = pu == pmu::Unlock::TuringDlssg ? port.turingHost : true;
                if (!port.installed || !hostOk) {
                    const std::string why = port.installed ? "the port's backend did not detect a Turing GPU" : port.why;
                    lastFailed = engine::FailedBackend::Fg;
                    lastRouteFailed = routeGraph;
                    testRecord(portTest, false, why);
                    routeFailed(why);
                    return fail("DLSS-G port: " + why);
                }
                if (port.lite != lite)
                    veyra::log::info("pushcore", std::format("DLSS-G port: FG Lite {} was asked for, the port runs preset {} in this process (the change applies at the next player start)",
                                                             lite ? "on" : "off", port.lite ? "C" : "A"));
                // RTX 30: Transfusion's in-process path (FgCompatibilitySession) stays off in a process that runs the port
                if (pu == pmu::Unlock::AmpereDlssg) SetEnvironmentVariableW(L"VEYRA_DISABLE_AMPERE_MFG_UNLOCK", L"1");
                gd.pushMpcDlssgDirectory = pmport::PortRuntimeDir(runtimeDir).wstring();
                gd.pushMpcDlssgLite = port.lite;   // what it runs, not what was asked for
                portGraph = true;
            }
        }
        // HelixSR frame generation: the provider's root (anr\nvngx_dlssg.dll) and DLSS-G's motion convention (patch hunk
        // EnhanceGraphDesc::pushMpcDirectFgRoot / pushMpcDirectFgNvidiaMotion); the first graph on this adapter + driver is
        // its self-test
        dmlVfgGraph = false;
        if (options.fg && options.settings.frameGenerationBackend == engine::FrameGenerationBackend::AmdVfg) {
            if (!testBegin(dmlVfgTest, adapterKey())) { lastFailed = engine::FailedBackend::Fg; return fail("DirectML VFG: an earlier self-test did not finish"); }
            dmlVfgGraph = true;
            // P832: an NVIDIA card without native VFG (RTX 20, GTX): the engine's DirectML VFG eligibility needs the host's word
            // (patch hunk EnhanceGraphDesc::pushMpcNoNativeVfg); RTX 30+ under the test switch keeps the engine's own knob
            gd.pushMpcNoNativeVfg = pushmpc::dmlvfg::NvidiaNoNativeVfg(ctx.adapter().vendorId, family);
        }
        helixFgGraph = false;
        if (options.fg && tryFg == PUSHCORE_FG_HELIXFG && options.settings.frameGenerationBackend == engine::FrameGenerationBackend::Anr) {
            if (!testBegin(helixFgTest, adapterKey())) { lastFailed = engine::FailedBackend::Fg; return fail("HelixSR frame generation: an earlier self-test did not finish"); }
            gd.pushMpcDirectFgRoot = pmhelix::FgRoot().wstring();
            gd.pushMpcDirectFgNvidiaMotion = true;
            helixFgGraph = true;
        }
        // HLX FSR 4 as the FSR upscaler on RX 5000, older Radeons and GTX: FSR from HelixSR's folder; after a failed self-test the
        // process goes back to AMD's FidelityFX DLL (FSR 3.1 there)
        pushmpc::amd::Upscaler slot;   // of this graph's FSR slot
        hlxGraph = false;
        {
            const int hk = pushmpc::parts::hlxFsr4(ctx.adapter().vendorId, family); const auto on = pushmpc::installed::OnOf(ctx.adapter().luid);
            const bool wantHlx = hk && options.sr && runSr == PUSHCORE_SR_METHOD_FSR && gHlxFsr4Process.load() != 2 && !hlxFsrTest.recorded
                                 ? communityAllowed(pmu::Unlock::HlxFsr4, bool(pushmpc::installed::Whole(hlxFsr4Part(hk), pushmpc::installed::Look::Bytes, &on))) : (hk && options.sr && runSr == PUSHCORE_SR_METHOD_FSR && gHlxFsr4Process.load() == 1);
            if (wantHlx && testBegin(hlxFsrTest, adapterKey())) {
                slot.folder = pmhelix::Fsr4Dir(hlxFsr4Part(hk));
                gHlxFsr4Process.store(1);
                hlxGraph = true;
                veyra::log::info("pushcore", std::format("FSR upscaling: HLX FSR 4 {} (HelixSR {})", hk == 2 ? "Full" : "Lite", pushmpc::installed::Version(hlxFsr4Part(hk))));
            }
        }
#if defined(PUSHMPC_HAVE_PMML) && PUSHMPC_HAVE_PMML && PUSHMPC_HAVE_EXTERNAL_SR
        animeSr.reset();
        if (animeRun) { animeSr = std::make_shared<pushmpc::AnimeSr>(settings.animeSrModel, pm::Rtx(family)); gd.externalSr = animeSr; }
#endif
        // initializePreview(), file branch:
        gd.vfgAsyncSubmission = options.settings.frameGenerationBackend == engine::FrameGenerationBackend::Vfg;
        // P583: the per-pair fast model for files, on by default, never on the quick-start graph (its load would delay the first frame: the full graph loads it).
        // A coarse pre-filter before the graph and its primary model allocate; the engine's own VRAM check decides.
        {
            const uint64_t outW = gd.workWidth ? gd.workWidth : gd.sourceWidth, outH = gd.workHeight ? gd.workHeight : gd.sourceHeight;   // what frame generation reads
            const bool wanted = pmvfgfast::FastModelWanted(options.fg && !quickGraph, gd.vfgAsyncSubmission, gd.vfgQuality,
                                                           engine::vfgMixedQuality(gd.vfgQuality), freeVideoMemory() >> 20, outW * outH);
            // the VfgFastFallback row (E-ABI EXT_VFG_FAST) decides both askers; Veyra's rule (EngineController) is the second asker
            const int pin = haveSettings && (eabi.mask & PUSHCORE_EXT_VFG_FAST) ? eabi.fastFallback : -1;
            const bool veyraRule = gd.vfgAsyncSubmission && options.settings.multiplier >= 2
                                   && (options.settings.vfgAutoRegulate || (options.settings.vfgQuality == 2 && options.settings.multiplier >= 3));
            fastAsked = pmvfgfast::FastAsked(pin, wanted, veyraRule);   // one fact: the graph's request and fastLive()
            if (options.fg && gd.vfgAsyncSubmission)
                veyra::log::info("pushcore", std::format("VFG fast model: asked={} pin={} quality={} output={}x{} freeMB={}{}", fastAsked, pin, gd.vfgQuality, outW, outH,
                                                         freeVideoMemory() >> 20, quickGraph ? " (quick-start graph: the full graph loads it)" : ""));
        }
        gd.vfgFastFallback = fastAsked;
        gd.nrReusePreview = true;
        gd.videoHdr = options.settings.videoHdr;
        // EngineController: hdrOutput = settings.useHdrPreview(hdrInput, displayHdrActive()); the display state is the
        // renderer's (its swap chain is HDR10 when Windows HDR is on and MPC-VR's HDR passthrough allows it)
        gd.hdrOutput = options.settings.useHdrPreview(gd.hdrInput, stream.displayHdr != 0);
        if (gd.hdrOutput && gd.hdrOutputMode != engine::HdrOutputMode::Hdr10) {
            // MPC-VR's HDR swap chain is HDR10 (PQ, BT.2020); PushFPS's scRGB FP16 mode would need an FP16 swap
            // chain. With FG on PushFPS outputs HDR10 anyway (EnhanceGraph::hdr10Output).
            veyra::log::info("pushcore", "saved HDR output mode scRGB replaced by HDR10 (MPC-VR presents HDR10)");
            gd.hdrOutputMode = engine::HdrOutputMode::Hdr10;
        }
        if (gd.hdrOutput && gd.frameGenerationBackend == engine::FrameGenerationBackend::Rife) gd.frameGenerationBackend = engine::FrameGenerationBackend::PushFlow;   // RifeDml: SDR only (a host's saved settings; PushMPC's pick decides it in buildFromPushMpc)
        gd.nrAutoPoolLayer.reset();
        gd.shareableOutputs = (flags & PUSHCORE_FLAG_EGRESS_COPY) == 0 && !xefgRoute;   // XeFG: XefgStage's outputs are what D3D11 sees
        gd.pushMpcCutGuard = CutGuardWanted(*this);   // the scene-cut guard for every backend
        if (!gd.pushMpcCutGuard && (!haveSettings || settings.cutGuard != 0))
            veyra::log::warn("pushcore", "scene-cut guard off: TEST ONLY switch PUSHMPC_CUT_GUARD=0");
        // HUD lock / subtitle hold (graph FG only, not XeFG / VPL) and what each E-ABI EXT_IMPL_PICK slot runs: eabi::PicksRun (a Veyra pick
        // runs only with the setting On; one subtitle pass per graph). PushFPS's hudStill ("can soften pans") stays off.
        const bool flowFg = options.fg && (gd.frameGenerationBackend == engine::FrameGenerationBackend::Rife || gd.frameGenerationBackend == engine::FrameGenerationBackend::PushFlow);
        srRuns = gd.enableSr || ivsrOn;   // described = runs (same size: no SR stage); ivsrOn: Intel VSR runs before the graph (s.sr cleared then)
        const auto pk = pushmpc::eabi::PicksRun(eabi, haveSettings ? settings.implPick : 0u, {haveSettings && settings.hudLock != 0, haveSettings && settings.subtitleHold != 0, gd.pushSubtitleHold,
            flowFg, gd.frameGenerationBackend == engine::FrameGenerationBackend::Rife, srRuns && runSr == PUSHCORE_SR_METHOD_NIS, gd.videoSrQuality == engine::kVideoSrNis, haveSettings && motionPlan.served != 0});
        gd.pushHudLock = pk.pushHudLock; gd.hudLock = pk.hudLock; gd.dynamicHud = pk.dynamicHud; gd.subtitleHold = pk.subtitleHold; implRun = pk.run;
        if (pk.replaced) veyra::log::info("pushcore", std::format("E-ABI pick replaced (slots {:#x}): asked {:#x}, runs {:#x}; {}", pk.replaced, settings.implPick, implRun, pk.yielded
            ? "the sign hold runs PushFPS's subtitle pass (it holds signs and subtitles): the Veyra subtitle pick yielded" : "Auto drives only the gated pass"));
        gd.hudProtect = haveSettings && (eabi.mask & PUSHCORE_EXT_HUD_PROTECT) ? engine::HudProtectMode(eabi.hudProtect) : engine::HudProtectMode::Off;   // E-ABI
        gd.hudStill = false;
        // its optical flow: what the motion rule served (buildFromPushMpc; no plan serves the guard now); a host without PushMPC
        // settings keeps the session's provider where it is NVIDIA's (guardFlowMode). TEST ONLY: PUSHMPC_CUT_FLOW=2
        // = FidelityFX's flow on any GPU (calibration)
        {
            const int flowMode = guardFlowMode();
            const bool served = haveSettings ? pm::motion::served(motionPlan, pm::motion::Consumer::CutGuard)
                                             : flowMode == 1 && gd.opticalFlowBackend == engine::OpticalFlowBackend::Nvidia;
            gd.pushMpcGuardFlow = served || flowMode == 2;
            if (flowMode == 2) gd.opticalFlowBackend = engine::OpticalFlowBackend::AmdFidelityFx;
            // the rule's extent when only the guard takes the flow; any NR keeps the engine's extent while non-temporal NR
            // still reads the flow (the engine's nrMotion default, held until a picture check)
            if (haveSettings && served && motionPlan.w && !options.settings.nr) { gd.flowWidth = motionPlan.w; gd.flowHeight = motionPlan.h; }
        }
        if (options.fg && options.settings.frameGenerationBackend == engine::FrameGenerationBackend::AmdFrc) preferSystemD3dCompiler();

        fg = options.fg;
        graphMultiplier = fg ? options.fgMultiplier : 1;
        multiplier = fg && retimeK >= 2 && retimeK < graphMultiplier ? retimeK : graphMultiplier;
        pump.configure(multiplier, graphMultiplier);
        clearHeldQueues();
        hdrIn = gd.hdrInput; hdrOut = gd.hdrOutput;
        veyra::log::info("display-color", std::format("hdrInput={} hdrOutput={} displayHdr={} forceSdrPreview={} hdrOutputMode={} hdrCurve={}:{} videoHdr={} masteringPeak={} maxCLL={} maxFALL={}",
            gd.hdrInput, gd.hdrOutput, stream.displayHdr, options.settings.forceSdrPreview, int(gd.hdrOutputMode), hdrInfo.k().on ? settings.hdrCurve : "off", settings.hdrCurvePeakNits,
            gd.videoHdr.enabled, stream.masteringPeakNits, stream.maxCllNits, stream.maxFallNits));
        gd.enableFg = fg;
        gd.fgMultiplier = fg ? graphMultiplier : gd.fgMultiplier;   // the built multiplier (re-timed spans ask for up to it)

        if (!cache) {
            // first graph of this instance: take the process-wide warm cache when nobody else holds it
            if (auto* warmCache = (flags & PUSHCORE_FLAG_NO_WARM_CACHE) ? nullptr : warm::borrowCache(this, ctx.device())) {
                sharedCache = true;
                cache = warmCache;
            } else {
                cache = &ownCache;
            }
        }
        // G11: the worker takes the graph's RTX VSR pass (the external SR hunks of the engine patch named in scripts/engine-pin.json: EnhanceGraphDesc::externalSr)
        zludaSr.reset();
        if (zludaRun) { zludaSr = std::make_shared<pushmpc::ZludaVsrSr>(*zvsr); gd.externalSr = zludaSr; }
        graph = std::make_unique<pipeline::EnhanceGraph>(ctx, ring, cache);
        const auto t = Clock::now();
        // G10: XeSS SR takes the graph's temporal upscaler slot while this graph initialises
        const bool xessSr = haveSettings && runSr == PUSHCORE_SR_METHOD_XESS && options.sr;
        if (xessSr) slot = {&pushmpc::xess::srPart(), pushmpc::xess::kSrMethod, settings.srQuality, {}};
        if (const auto& s = pushmpc::parts::gScore; s.method && s.method->files == pushmpc::parts::Files::FidelityFx && runSr == PUSHCORE_SR_METHOD_FSR) slot = {nullptr, s.method->id, s.level, {}};
        if (const std::string no = own.plan(ownMethods(animeRun, zludaRun), pushmpc::parts::onOf(ctx.device()), lastFailed, [this] { return checkDeviceLost(); }); !no.empty()) {
            if (lastFailed == engine::FailedBackend::Fg) lastRouteFailed = routeGraph;
            return fail("it failed here before: " + no);
        }
        const bool started = own.open([&] { const pushmpc::amd::UseUpscaler use(slot); return graph->initialize(gd) && graph->createViews() ? PM_DONE : PM_FAILED; }) == PM_DONE;
        // P477: asked is not loaded (the engine declines the fast model on its own VRAM check): admit level 3 and book
        // code 5 only when the second model is really there; otherwise every pair stays on today's levels 0..2
        if (fastAsked && started) {
            fastAsked = graph->vfgFastReady();
            veyra::log::info("pushcore", std::format("VFG fast model: loaded={}", fastAsked));
        } else fastAsked = false;
        if (!started) {
            lastFailed = graph->failedBackend();
            const bool ngx = lastFailed == engine::FailedBackend::NgxCore;   // the frame generation's fault only with DLSS-G, the one method that runs on NGX
            if (lastFailed == engine::FailedBackend::Fg || (ngx && tryFg == PUSHCORE_FG_DLSSG)) {
                lastRouteFailed = routeGraph;
                dlssgFailed(std::format("the DLSS-G graph did not start (failed backend {})", int(lastFailed)));
                if (helixFgGraph) testRecord(helixFgTest, false, std::format("HelixSR frame generation did not start (failed backend {})", int(lastFailed)));
                if (dmlVfgGraph) testRecord(dmlVfgTest, false, std::format("DirectML VFG did not start (failed backend {})", int(lastFailed)));
            }
            std::string own;   // the words of what failed
            if (lastFailed == engine::FailedBackend::Fg) {
                const auto on = pushmpc::installed::OnOf(ctx.adapter().luid); const auto why = [&](const char* part, const char* id) { return pushmpc::parts::whyNot(part, id, runtimeDir, &on); };
                own = tryFg == PUSHCORE_FG_VFG ? why(pm::NativeVfg(family) ? "core-nvidia-vfx" : "core-dml", "nvidia.vfg") : tryFg == PUSHCORE_FG_PUSHFLOW ? why("core-pushflow", "push.flow")
                    : tryFg == PUSHCORE_FG_FSR || tryFg == PUSHCORE_FG_NVOF ? why("core-amd", "amd.fsrfg") : tryFg == PUSHCORE_FG_AMDFRC ? why("core-amd", "amd.frc") : std::string();
            }
            if (lastFailed == engine::FailedBackend::Memory) own = "not enough graphics memory";
            if (lastFailed == engine::FailedBackend::Sr && zludaRun) own = zludaSr->error();
#if defined(PUSHMPC_HAVE_PMML) && PUSHMPC_HAVE_PMML && PUSHMPC_HAVE_EXTERNAL_SR
            if (lastFailed == engine::FailedBackend::Sr && animeRun && animeSr) own = animeSr->error();
#endif
            if (ngx) own = fileExists(std::filesystem::path(runtimeDir) / L".." / L"config" / L"ngx-local.json") ? "NVIDIA's NGX did not start" : "runtime\\config\\ngx-local.json is missing";
            return fail(own.empty() ? std::format("the graph's piece {} failed, see the log", int(lastFailed)) : own);
        }
        xessSrOn = xessSr && graph->fsrSrEnabled();
        if (haveSettings && gd.enableSr && gd.finalSrQuality() == engine::kVideoSrFsr && !graph->fsrSrEnabled()) {
            // the engine goes on without FSR / XeSS SR (no runtime, no preset for this scale, a driver refusal) and resizes plainly: the next upscaler instead
            if (hlxGraph) {   // HLX FSR 4 first gives way to AMD's own FSR, for this process
                testRecord(hlxFsrTest, false, "HLX FSR 4 did not start");
                own.failed(engine::FailedBackend::Sr, "HLX FSR 4 did not start");
                gHlxFsr4Process.store(2);
                teardownGraph();
                return buildGraphOnce();
            }
            lastFailed = engine::FailedBackend::Sr;
            return fail("it refused this GPU or size, see the log");
        }
        graph->recordGpuTimings();
        // RTX 30: a Transfusion graph that started has patched this process: it keeps Transfusion from here on
        if (routeGraph == pmu::DlssgRoute::Transfusion && fg && graph->fgEnabled()) gDlssgLatch.store(int(pmu::DlssgRoute::Transfusion));
        if (fg && !graph->fgEnabled() && !xefgRoute) {
            lastFailed = engine::FailedBackend::Fg;
            lastRouteFailed = routeGraph;
            dlssgFailed("DLSS-G did not start");
            if (helixFgGraph) testRecord(helixFgTest, false, "HelixSR frame generation did not start");
            if (dmlVfgGraph) testRecord(dmlVfgTest, false, "DirectML VFG did not start");
            return fail("frame generation did not start");
        }
        hold.openAreas(*this, haveSettings && areasAsked(settings)); hold.areas(boxes);
        if (xefgRoute) {
            // G10: XeFG on the headless swap chain at the output size, on the graph's queue
            if (!graph->xessEnabled()) { lastFailed = engine::FailedBackend::Fg; return fail("the graph did not start in XeSS present-sink mode"); }
            std::string why;
            if (!xroute.start(multiplier, why)) { lastFailed = engine::FailedBackend::Fg; return fail("XeFG did not start: " + why); }
        }
        GuardRules(*this, [&](bool on) { graph->setCutGuardSameShot(on); }, [&](auto... a) { graph->setCutGuardActiveArea(a...); });
        if (fg && graph->cutGuardActive())
            veyra::log::info("pushcore", CutGuardSameShot(*this) ? "cut guard: a brightness step inside the same shot (flash, lightning) is interpolated, not cut (Flash protection off)"
                                                           : "cut guard: brightness steps decided by the cut rules alone (Flash protection On)");
        cutGuardOn = fg && graph->cutGuardActive();
        // Intel VPL frame interpolation after the graph (its frames at the graph's output size and format); not starting
        // is a frame generation failure: the fallback chain moves on (VPL -> PushFlow -> FSR FG)
        vplOn = false;
        if (vplWanted) {
            std::string why;
            const double fps = stream.fpsNum > 0 && stream.fpsDen > 0 ? double(stream.fpsNum) / stream.fpsDen : 24.0;
            if (pmu::ReadUnlockMode(pmu::Unlock::VplFi) == pmu::UnlockMode::Off) why = "switched off (PUSHMPC_DISABLE_VPLFI / Unlocks VplFi = 0)";
            else if (vpl.setCutGuardSameShot(CutGuardSameShot(*this)), vpl.keepBefore(hold.asked()), ensureBridge(why) && vpl.init(bridge, ctx.device(), ring.queue(), d11_1.Get(), fence11.Get(), fence12.Get(), graph->workWidth(), graph->workHeight(),
                                                   graph->outputFormat(), vplWant, fps, !haveSettings || settings.cutGuard != 0, why)) {
                vplOn = true;
                multiplier = vpl.multiplier();
                cutGuardOn = vpl.cutGuardActive();
                veyra::log::info("pushcore", "frame generation: " + vpl.describe());
            }
            if (!vplOn) { lastFailed = engine::FailedBackend::Fg; return fail("Intel VPL frame interpolation did not start: " + why); }
        }
        descMult = multText();
        description = std::format(
            "source {}x{} {}{} -> output {}x{} {}; SR {} (videoSrQuality {}); FG {} {} {} (quality/tier {}, async {}, cut guard {}); NR {}; egress {}; GPU family {}",
            stream.width, stream.height, stream.format == PUSHCORE_INPUT_P010 ? "P010" : "NV12",
            !gd.hdrInput ? "" : stream.transfer == AVCOL_TRC_ARIB_STD_B67 ? " HLG" : " PQ",
            graph->workWidth(), graph->workHeight(),
            graph->hdr10Output() ? "HDR10 (PQ BT.2020)" : gd.hdrInput ? "SDR (PushFPS BT.2390 tone map)" : "SDR",
            graph->srEnabled() ? "on" : "off", gd.videoSrQuality, fg ? "on" : "off",
            engine::frameGenerationBackendName(options.settings.frameGenerationBackend), descMult, gd.vfgQuality,
            gd.vfgAsyncSubmission ? 1 : 0, fg ? (cutGuardOn ? "on" : "off") : "-", graph->nrEnabled() ? "on" : "off",
            gd.shareableOutputs ? "direct (shared graph pool)" : "copy ring", family);
        if (grain.grainOn() && grain.gmm.broken) description += "; grain removal off: " + grain.grainWhy;
        describeOff("deband", deband); describeOff("held-frame test", held);
        if (ivsrOn) description += "; " + ivsrNote;
        if (vplOn) description += "; " + vpl.describe();
        if (zludaRun) description += std::format("; upscaler RTX VSR through ZLUDA ({})", graph->externalSrActive() ? "its own worker process" : "not active");
        // route C: the refusal ladder's last step (8-bit NGX VSR refused, no Video Effects) resizes plainly; say so, not RTX VSR
        srPlain.store(graph->pushMpcSrPlain(), std::memory_order_relaxed);
        losses.Built(); srLost.store(0, std::memory_order_relaxed);
        if (graph->pushMpcSrPlain()) description += "; upscaler plain resize (RTX VSR refused 8-bit textures, Video Effects unavailable)";
#if defined(PUSHMPC_HAVE_PMML) && PUSHMPC_HAVE_PMML && PUSHMPC_HAVE_EXTERNAL_SR
        if (animeRun) description += std::format("; upscaler {} ({})", animeSr->name(), graph->externalSrActive() ? animeSr->describe() : std::string("not active"));
#endif
        veyra::log::info("pushcore", std::format("graph ready in {:.0f} ms: {}", msSince(t), description));
        if (xessSrOn) description += std::format("; upscaler {} (Intel XeSS SR)", graph->fsrSrProviderVersion());
        const int er = egress.build(gd.shareableOutputs, xroute.on(), hdrInfo.k());
        if (egress.sdrCurve()) description += "; SDR to HDR: own curve, the output is HDR10 (PQ BT.2020)";
        if (er == PUSHCORE_OK && xroute.on()) {   // XeFG route: XefgStage's captured outputs are the egress (shared textures, one copy each)
            cutGuardOn = xroute.guardOn();
            description += "; " + xroute.describe();
            veyra::log::info("pushcore", std::format("egress: XeFG's {} captured output textures; {}", xroute.slotCount(), description));
        }
        // P44: initHold before the source repair: its start reads the hold's sides().on, which only initHold sets for this graph (before,
        // it read the graph before's value: a cold open ran the source repair in Camera only, a warm reload did not)
        if (er == PUSHCORE_OK) { resolveHdrHint(); planner.reads(*this, *this); hold.reads(*this, *this, planner.cells()); hold.modes(flashOnly(), (gTestOptions.flags & PUSHCORE_TEST_NO_BUDGET) != 0); initHold();
            repair.reads(*this, { this, this, this, this, &pump, &hold, &holdAnimNow, &planner, this, &costFull, [this](uint64_t seq, PlanResult& out) { return hold.takePlan(planner, *this, *this, settings.heldFrames, seq, out); }, this });
            if (repair.start({ heldRoute() && fg && multiplier >= 2 && heldEligible, vfgSpanStream(), gd.vfgQuality, graphMultiplier, (gTestOptions.flags & PUSHCORE_TEST_NO_BUDGET) != 0, lineNvofOn })) startPlanner(true);
            describeOff("hold compose", hold); describeOff("source repair", repair); }
        return er;
    }

    // AMD FRC's AMF runtime needs the system's d3dcompiler_47.dll: an old copy (Qt's in Veyra's folder; MPC-HC ships its
    // own D3DCompiler_47.dll too) made its Init fail (result 18). Loaded here by full path from System32 before AMF
    // starts; when another copy is already in the process, AMF may still get that one (logged; untested on AMD here).
    void PushCore::preferSystemD3dCompiler() {
        HMODULE loaded = GetModuleHandleW(L"d3dcompiler_47.dll");
        wchar_t path[MAX_PATH]{};
        if (loaded) GetModuleFileNameW(loaded, path, MAX_PATH);
        const std::filesystem::path sys = system32() / L"d3dcompiler_47.dll";
        if (loaded && _wcsicmp(path, sys.c_str()) != 0)
            veyra::log::warn("amd-frc", "d3dcompiler_47.dll already loaded from " + pm::stored::Bytes(path) + ": loading System32's too; AMF may use the first one");
        if (!LoadLibraryExW(sys.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
            veyra::log::warn("amd-frc", std::format("System32 d3dcompiler_47.dll did not load (error {})", GetLastError()));
        else veyra::log::info("amd-frc", "d3dcompiler_47.dll from System32 loaded before AMF");
    }
    // PASS-2: the ONE place for the output's HDR10 static metadata (hosts only copy it: PushCoreOutputInfo.hdr10Metadata):
    // the one resolve of the output HDR info (PushCoreHdrOut.h State::Publish): open, setSettings, applySettingsLive (after the
    // multiplier) and a failed curve pass (Egress::curveReady, poll thread); a new generation only when the content changed
    void PushCore::resolveHdrHint() {
        hdrInfo.Publish(graph && graph->hdr10Output(), gd.hdrInput, stream.masteringPeakNits, stream.maxCllNits, stream.maxFallNits, multiplier,
                        [this](const pushmpc::hdrcurve::Constants& k) { return egress.curveMode(&k); });
    }
