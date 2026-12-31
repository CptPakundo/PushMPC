// tests/e2e/mpv_engine_test_told.h - part of mpv_engine_test.cpp: the user's stored settings against the engines without pushcore (Windows: the run's own root)
// a setting the user changes while a film plays in an engine without a watch of its own: the module says that the filter has to open again
static void TestUserSet(logic_test::Counts& lt_counts_, const pmeng_api* api)
{
    CHECK(pm::Root() != pm::names::kRegRoot);   // the run's own root, never the user's
    if (pm::Root() == pm::names::kRegRoot) return;
    pmeng_device dev = pmSized<pmeng_device>(); dev.mem = PMENG_MEM_CPU;
    pmeng_stream st = pmSized<pmeng_stream>(); st.width = 320; st.height = 180; st.fmt = PMENG_FMT_YUV420P; st.fps_num = 24; st.fps_den = 1;
    pmeng_output out = pmSized<pmeng_output>(); char err[512] = {};
    void* h = api->open(&dev, &st, "smoother=off\nbackend=portable-cpu\n", &out, err, sizeof(err));
    CHECK_MSG(h, "a setting changed in the CPU engine: open: %s", err);
    if (!h) return;
    Pic src(320, 180, PMENG_FMT_YUV420P); Box(src, 8);
    int s = 0;
    const auto asked = [&](DWORD ms) {   // the settings are read every two seconds
        for (const ULONGLONG t0 = GetTickCount64(); GetTickCount64() - t0 < ms; Sleep(50)) {
            pmeng_image im = src.Img(); api->submit(h, &im, int64_t(s++) * 41667, 0);
            for (pmeng_out_info oi = pmSized<pmeng_out_info>(); api->peek(h, &oi, 0) == 1; ) api->skip(h);
            pmeng_output now = pmSized<pmeng_output>();
            if (api->describe(h, &now) == 1 && now.reopen == 1) return now.width == out.width && now.multiplier == out.multiplier;
        }
        return false;
    };
    const bool early = asked(2500);
    const DWORD off = 0; RegSetKeyValueW(HKEY_CURRENT_USER, pm::Root().c_str(), L"Enable", REG_DWORD, &off, sizeof(off));
    CHECK_MSG(!early && asked(10000), "PushMPC switched off during play in the CPU engine: a new open asked for (before it: %d)", int(early));
    RegDeleteKeyValueW(HKEY_CURRENT_USER, pm::Root().c_str(), L"Enable");
    api->close(h);
}
// what the user set and this engine does not take stands in its log, once per open; nothing set: no line
static void TestTold(logic_test::Counts& lt_counts_, const pmeng_api* api)
{
    const char* log = std::getenv("PUSHMPC_ENGINE_LOG");
    if (!log || !*log) { logic_test::Skip(lt_counts_, "the settings a player does not take: PUSHMPC_ENGINE_LOG not set"); return; }
    CHECK(pm::Root() != pm::names::kRegRoot);   // the run's own root, never the user's
    if (pm::Root() == pm::names::kRegRoot) return;
    for (const int lines : { 1, 0 }) {
        if (lines) RegSetKeyValueW(HKEY_CURRENT_USER, pm::Root().c_str(), L"Sharper", REG_SZ, L"4", sizeof(L"4"));
        else RegDeleteKeyValueW(HKEY_CURRENT_USER, pm::Root().c_str(), L"Sharper");
        const size_t before = ReadFile(log).size();
        pmeng_device dev = pmSized<pmeng_device>(); dev.mem = PMENG_MEM_CPU;
        pmeng_stream st = pmSized<pmeng_stream>(); st.width = 320; st.height = 180; st.fmt = PMENG_FMT_YUV420P; st.fps_num = 24; st.fps_den = 1;
        pmeng_output out = pmSized<pmeng_output>(); char err[512] = {};
        void* h = api->open(&dev, &st, "smoother=2\nbackend=portable-cpu\n", &out, err, sizeof(err));
        CHECK_MSG(h, "told: open: %s", err);
        if (h) api->close(h);
        const std::string said = ReadFile(log).substr(before);
        CHECK_MSG(Count(said, "settings this player does not take (mpv, CPU): Upscaling") == lines && Count(said, "does not take") == lines, "told %d times, expected %d: %s", Count(said, "does not take"), lines, said.c_str());
    }
}
// why the grain stays (three films before found its removal far too slow on this card) stands in the log once for each film: again in the next one, not when mpv makes the filter again at a seek
LOGIC_MODULE(grain_kept)
{
    const pmeng_api* api = Api(lt_counts_); if (!api) return;
    const char* log = std::getenv("PUSHMPC_ENGINE_LOG"); if (!log || !*log) { logic_test::Skip(lt_counts_, "why the grain stays: PUSHMPC_ENGINE_LOG not set"); return; }
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx; if (!Warp(lt_counts_, "grain kept", dev, ctx)) return;
    constexpr UINT W = 656, H = 368; ComPtr<ID3D11Texture2D> in;   // a size no other row has: the figures stay in the store
    if (!NewNV12(dev.Get(), W, H, 1, in)) { logic_test::Skip(lt_counts_, "grain kept: no NV12 textures on this adapter"); return; }
    pmeng_device pd = pmSized<pmeng_device>(); pd.mem = PMENG_MEM_D3D11; pd.d3d11_device = dev.Get();
    // one film for two looks of the route, which come once a second; how often its log names the reason
    std::string all; const auto told = [&](const char* file) {
        const size_t from = ReadFile(log).size(); pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = PMENG_FMT_NV12; st.fps_num = 24; st.fps_den = 1; st.range = st.matrix = st.primaries = st.transfer = 1;
        pmeng_output out = pmSized<pmeng_output>(); char err[512] = {}; void* h = api->open(&pd, &st, (std::string("core_dir=") + PME_STUB_DIR + "\nsmoother=2\nsharper=off\ndisplay_fps=48\nfile=" + file + "\n").c_str(), &out, err, sizeof(err));
        CHECK_MSG(h, "grain kept: open: %s", err); if (!h) return -1;
        constexpr DWORD kPlaysMs = 2500, kStepMs = 40; int n = 0;
        for (const ULONGLONG t0 = GetTickCount64(); GetTickCount64() - t0 < kPlaysMs; Sleep(kStepMs)) {
            pmeng_image im = pmSized<pmeng_image>(); im.mem = PMENG_MEM_D3D11; im.fmt = PMENG_FMT_NV12; im.width = W; im.height = H; im.d3d11_texture = in.Get(); api->submit(h, &im, int64_t(n++) * 41667, 0);
            for (pmeng_out_info oi = pmSized<pmeng_out_info>(); api->peek(h, &oi, 0) == 1; ) api->skip(h);
        }
        api->close(h); const std::string now = ReadFile(log).substr(from);
        all += std::string("--- film ") + file + "\n" + now; return Count(now, "grain removal: off, too slow here"); };
    const GrainSet grain(lt_counts_); const int before = told("930");   // nobody measured it: it runs
    const std::string said = ReadFile(log); const auto between = [&](const std::string& a, const std::string& b) { const size_t at = said.rfind(a), end = at == said.npos ? at : said.find(b, at); return end == said.npos ? std::string() : said.substr(at + a.size(), end - at - a.size()); };
    const std::string card = between("d3d11: measured costs of ", " (driver "), driver = between(card + " (driver ", "):");   // whose figures the plan counts, in the engine's own words
    const bool there = !card.empty() && !driver.empty() && pm::test::GrainFilmsOn(card, pm::learned::kCore, driver, pm::cost_file::NowMs(), W, H, 100);   // three times what a film of 24 a second has
    const int one = told("931"), seek = told("931"), two = told("932");
    if (one != 1 || seek || two != 1) std::printf("%s\n", all.c_str());   // what the engine said
    CHECK_MSG(there && !before && one == 1 && !seek && two == 1, "why the grain stays (%s, %d): said %d times before it was too slow, %d in the first film, %d behind a seek, %d in the next film", card.c_str(), there, before, one, seek, two);
}

// a host that shows the film's own pictures itself (IINA, VLC on the Mac): the made ones keep their grain too. With the user's grain removal on (GrainSet); small, so that any PC has the time for it
static void TestOwnPictures(logic_test::Counts& lt_counts_, const pmeng_api* api)
{
    for (const bool own : { false, true }) {
        pmeng_device dev = pmSized<pmeng_device>(); dev.mem = PMENG_MEM_CPU;
        pmeng_stream st = pmSized<pmeng_stream>(); st.width = 320; st.height = 180; st.fmt = PMENG_FMT_YUV420P; st.fps_num = 24; st.fps_den = 1;
        pmeng_output out = pmSized<pmeng_output>(); char err[512] = {}; void* h = api->open(&dev, &st, own ? "smoother=2\nbackend=portable-cpu\nown_pictures=1\n" : "smoother=2\nbackend=portable-cpu\n", &out, err, sizeof(err));
        CHECK_MSG(h && !std::strstr(out.description, "grain removal: on") == own, "own_pictures=%d with grain removal on: %s", own, h ? out.description : err); if (h) api->close(h);
    }
}
