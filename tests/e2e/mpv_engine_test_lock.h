// mpv_engine_test_lock.h: the decoder's lock beside the core, a part of mpv_engine_test.cpp. mpv's filter hands the module the lock its decoder takes for each picture; whatever call into the
// core stands behind its copies (the stub's PUSHCORE_STUB_STANDS), the decoder still gets it, and with a bound the caller hears in its time that the engine is left
#pragma once
#include <mutex>

LOGIC_MODULE(players_lock)
{
    const pmeng_api* api = Api(lt_counts_); if (!api) return;
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx; if (!Warp(lt_counts_, "the player's lock", dev, ctx)) return;
    constexpr UINT W = 256, H = 144; ComPtr<ID3D11Texture2D> in;
    if (!NewNV12(dev.Get(), W, H, 1, in)) { logic_test::Skip(lt_counts_, "the player's lock: no NV12 textures on this adapter"); return; }
    constexpr int kTimes = 20; constexpr ULONGLONG kThereMs = 10000; constexpr auto kMoment = std::chrono::milliseconds(100);
    std::timed_mutex decoders;   // one that does not nest
    pmeng_device pd = pmSized<pmeng_device>(); pd.mem = PMENG_MEM_D3D11; pd.d3d11_device = dev.Get(); pd.lock_ctx = &decoders;
    pd.lock = [](void* m) { static_cast<std::timed_mutex*>(m)->lock(); }; pd.unlock = [](void* m) { static_cast<std::timed_mutex*>(m)->unlock(); };
    pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = PMENG_FMT_NV12; st.fps_num = 24; st.fps_den = st.range = st.matrix = st.primaries = st.transfer = 1;
    const auto standing = [] { const auto f = reinterpret_cast<uint32_t (*)(void)>(GetProcAddress(GetModuleHandleW(L"pushcore.dll"), "pushcore_stub_standing")); return f ? int(f()) : -1; };
    const auto until = [&](bool there) { for (const ULONGLONG t = GetTickCount64(); (standing() > 0) != there && GetTickCount64() - t < kThereMs;) Sleep(1); return (standing() > 0) == there; };
    char err[512] = {};
    const auto open = [&](const std::string& opts) {   // refused until the engine that stood is let go
        void* h = nullptr; pmeng_output out = pmSized<pmeng_output>();
        for (const ULONGLONG t = GetTickCount64(); !(h = api->open(&pd, &st, opts.c_str(), &out, err, sizeof(err))) && std::strstr(err, "has not come back yet") && GetTickCount64() - t < kThereMs;) Sleep(1);
        return h;
    };
    int film = 0;   // one each: an engine that stood twice in a film is not opened in it again
    for (const char* stage : { "submit", "poll", "flush" }) for (const bool bound : { false, true }) {
        const std::string opts = std::string("core_dir=") + PME_STUB_DIR + "\nsmoother=2\nsharper=off\ndisplay_fps=48\nforce_multiplier=2\nfile=" + std::to_string(++film) + "\n" + (bound ? "wait_ms=600\n" : "");
        void* const h = open(opts); CHECK_MSG(h, "the player's lock, %s: open: %s", stage, err); if (!h) return;
        int64_t n = 0;
        const auto submit = [&] { pmeng_image im = pmSized<pmeng_image>(); im.mem = PMENG_MEM_D3D11; im.fmt = PMENG_FMT_NV12; im.width = W; im.height = H; im.d3d11_texture = in.Get(); return api->submit(h, &im, n++ * 41667, 0); };
        const auto peek = [&] { pmeng_out_info oi = pmSized<pmeng_out_info>(); return api->peek(h, &oi, 0); };
        const int first = submit(); int answer = 0;
        _putenv_s("PUSHCORE_STUB_STANDS", stage);
        std::thread calls([&] { answer = *stage == 's' ? submit() : *stage == 'p' ? peek() : api->flush(h); });
        const bool there = until(true); int got = 0;
        for (int i = 0; i < kTimes; ++i) if (decoders.try_lock_for(kMoment)) { ++got; decoders.unlock(); }
        if (bound) { calls.join(); CHECK_MSG(LiveSeen().find("does not answer") != std::string::npos, "a %s that stands: the status text says %s", stage, LiveSeen().c_str()); }   // it comes back by itself
        const bool stood = standing() > 0; _putenv_s("PUSHCORE_STUB_STANDS", "");
        if (!bound) calls.join();
        CHECK_MSG(first == PMENG_OK && there && got == kTimes, "a %s that stands (%d, %d): the decoder got its lock %d of %d times", stage, first, int(there), got, kTimes);
        CHECK_MSG(!bound || (stood && answer == PMENG_STUCK), "a %s that stands: the caller heard %d while it %s", stage, answer, stood ? "stood" : "was back");
        api->close(h); CHECK_MSG(until(false), "a %s that stood is back", stage);
    }
    // the film after one that stands is not given to the core: the refused open says why, and the open that follows it on pictures in memory (vf_pushmpc.c) tells the app, beside the engine that
    // plays; no word of it once the core is back
    {
        const auto lacks = [] { std::vector<pm::live::Lack> all; for (const auto& x : pm::live::List()) if (const auto r = pm::live::Read(x.text); r && r->player == pm::live::Program()) { all = r->lacks; if (r->runs.empty()) all.push_back({ "nothing", "runs" }); } return all; };
        const auto of = [&](int n) { return "smoother=2\nsharper=off\ndisplay_fps=48\nforce_multiplier=2\nwait_ms=600\nfile=" + std::to_string(n) + "\n"; }; const std::string core = std::string("core_dir=") + PME_STUB_DIR + "\n";
        const auto submit = [&](void* h, int64_t n) { pmeng_image im = pmSized<pmeng_image>(); im.mem = PMENG_MEM_D3D11; im.fmt = PMENG_FMT_NV12; im.width = W; im.height = H; im.d3d11_texture = in.Get(); return api->submit(h, &im, n * 41667, 0); };
        void* const first = open(core + of(++film)); CHECK_MSG(first, "the next film: the one before opens: %s", err); if (!first) return;
        const int ran = submit(first, 0); _putenv_s("PUSHCORE_STUB_STANDS", "submit"); const int stuck = submit(first, 1); api->close(first);
        pmeng_output out = pmSized<pmeng_output>(); void* const refused = api->open(&pd, &st, (core + of(++film)).c_str(), &out, err, sizeof(err)); const std::string said = out.lacks; const size_t left = lacks().size();
        pmeng_device mem = pmSized<pmeng_device>(); pmeng_stream soft = st; soft.fmt = PMENG_FMT_BGRA; out = pmSized<pmeng_output>();   // refused for a reason of its own, beside the core that stands
        void* const strange = api->open(&mem, &soft, (of(film) + "backend=portable-cpu\n").c_str(), &out, err, sizeof(err)); CHECK_MSG(!strange && !out.lacks[0], "another engine refuses a format while the core stands: opened %d, it lacks '%s' (%s)", strange != nullptr, out.lacks, err); if (strange) api->close(strange);
        soft.fmt = PMENG_FMT_YUV420P; out = pmSized<pmeng_output>();
        void* const second = api->open(&mem, &soft, (of(film) + "backend=portable-cpu\nlacks=" + said + "\n").c_str(), &out, err, sizeof(err)); const auto beside = lacks(); if (second) api->close(second);
        _putenv_s("PUSHCORE_STUB_STANDS", ""); const bool back = until(false); void* const third = open(core + of(film)); const bool plays = third && submit(third, 0) == PMENG_OK; const auto then = lacks(); if (third) api->close(third);
        CHECK_MSG(ran == PMENG_OK && stuck == PMENG_STUCK && !refused && said == pm::live::LackText(pm::live::EngineAway()) && !left, "the next film: the one before %d, %d; opened %d, it lacks '%s', %zu lines left behind", ran, stuck, refused != nullptr, said.c_str(), left);
        CHECK_MSG(second && beside == std::vector<pm::live::Lack>{ pm::live::EngineAway() }, "the next film on another engine: opened %d, the app hears of %zu, '%s'", second != nullptr, beside.size(), beside.empty() ? "" : pm::live::LackText(beside[0]).c_str());
        CHECK_MSG(back && plays && then.empty(), "the core is back %d: the film plays there %d, the app still hears of %zu", back, plays, then.size());
    }
    // the same film once more, as mpv opens its filter again at a seek: once the call is back the core runs again; after the second time it stays out
    std::string said; const std::string opts = std::string("core_dir=") + PME_STUB_DIR + "\nbackend=pushcore\nsmoother=2\nsharper=off\ndisplay_fps=48\nforce_multiplier=2\nwait_ms=600\nfile=" + std::to_string(++film) + "\n";
    for (int turn = 0; turn < 3; ++turn) {
        void* const h = open(opts); if (!h) { said += std::strstr(err, "it failed twice in this film") ? "out" : err; continue; }
        const auto submit = [&](int64_t n) { pmeng_image im = pmSized<pmeng_image>(); im.mem = PMENG_MEM_D3D11; im.fmt = PMENG_FMT_NV12; im.width = W; im.height = H; im.d3d11_texture = in.Get(); return api->submit(h, &im, n * 41667, 0); };
        said += submit(0) == PMENG_OK ? "runs, " : "refuses, "; _putenv_s("PUSHCORE_STUB_STANDS", "submit"); said += submit(1) == PMENG_STUCK ? "stands, " : "goes on, "; _putenv_s("PUSHCORE_STUB_STANDS", ""); api->close(h);
    }
    CHECK_EQ(said, std::string("runs, stands, runs, stands, out"));
}
