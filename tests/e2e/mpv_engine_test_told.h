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
