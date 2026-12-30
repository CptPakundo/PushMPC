// pm_enlarged_test.h: pm_pcsr_test's rows on the one graph (8): VLC's filter and VLC's output on one device, as the bridge sees them. The filter takes pictures of the film's own size;
// the output says what it draws; what hangs on the pictures then, and when nothing does
#pragma once
#include <algorithm>
#include <map>

static pm_pc_pair_fn pair_;
static pm_pc_came_fn came_;
static pm_pc_flush_fn flush_;
static pm_pc_copy_d3d11_fn copy_;
constexpr int64_t kSecond = 10000000, kPicture = (kSecond + 12) / 24;   // 100 ns; 24 pictures a second
constexpr int kDrawn = 1, kNotDrawn = 3, kDark = 60, kLight = 180;
constexpr ULONGLONG kGraphMs = 30000;  // until another graph runs, on a full PC too

static ComPtr<ID3D11Texture2D> Nv12(uint32_t w, uint32_t h, bool mark, int luma = -1)
{
    D3D11_TEXTURE2D_DESC d = {}; d.Width = w; d.Height = h; d.MipLevels = d.ArraySize = 1; d.Format = DXGI_FORMAT_NV12; d.SampleDesc.Count = 1; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    std::vector<uint8_t> px; D3D11_SUBRESOURCE_DATA init = {};
    if (luma >= 0) { px.assign(size_t(w) * h * 3 / 2, 128); memset(px.data(), luma, size_t(w) * h); init = { px.data(), w, 0 }; }
    ComPtr<ID3D11Texture2D> t; g_dev->CreateTexture2D(&d, luma >= 0 ? &init : nullptr, &t);
    if (mark) pm_enlarged_mark(t.Get());
    return t;
}
static double MeanLuma(ID3D11Resource* r)
{
    ComPtr<ID3D11Texture2D> t, s; r->QueryInterface(IID_PPV_ARGS(&t)); D3D11_TEXTURE2D_DESC d = {}; t->GetDesc(&d); const UINT w = d.Width, h = d.Height;
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; g_dev->CreateTexture2D(&d, nullptr, &s); g_ctx->CopyResource(s.Get(), t.Get());
    D3D11_MAPPED_SUBRESOURCE m = {}; double sum = 0; if (FAILED(g_ctx->Map(s.Get(), 0, D3D11_MAP_READ, 0, &m))) return -1;
    for (UINT y = 0; y < h; y += 4) for (UINT x = 0; x < w; x += 4) sum += static_cast<const uint8_t*>(m.pData)[size_t(y) * m.RowPitch + x];
    g_ctx->Unmap(s.Get(), 0); return sum / (double((h + 3) / 4) * ((w + 3) / 4));
}
static pmpc::EnlargedLook LookOf(const ComPtr<pmpc::Enlarged>& e) { pmpc::EnlargedLook l = {}; if (e) e->Look(&l); return l; }
static double MeanLuma(const ComPtr<pmpc::Enlarged>& e) { const auto l = LookOf(e); if (!l.y) return -1; ComPtr<ID3D11Resource> r; l.y->GetResource(&r); return MeanLuma(r.Get()); }

// VLC's filter: pictures of the film in, pictures of its size out into textures of its own
struct Graph {
    struct Out { int64_t pts; ComPtr<ID3D11Texture2D> t; ComPtr<pmpc::Enlarged> big; };
    pm_pc* pc = nullptr; pm_pc_cfg c{}; int64_t step; int k = 1, pair = 1, most = 1, put = 0; bool mark = true, done = false;
    ComPtr<ID3D11Texture2D> again, film[2]; std::vector<Out> out; pm_pc_tex at{};   // again: the one texture every picture goes into
    explicit Graph(int smoother, uint32_t w = W, uint32_t h = H, int fps = 24) : c(Base(smoother)), step((kSecond + fps / 2) / fps)
    {
        c.fps_num = fps; c.width = w; c.height = h; c.real_out = PM_PC_AUTO; c.waits = 1; char err[300] = "";
        for (int i = 0; i < 2; ++i) film[i] = Nv12(w, h, false, i ? kLight : kDark);
        pc = g_b.open(&c, g_dev.Get(), g_mutex, &k, err, sizeof(err)); most = k; CHECK(pc != nullptr, "the filter opens: %s", err);
    }
    ~Graph() { Close(); }
    void Close() { if (pc) g_b.close(pc); pc = nullptr; }
    pm_pc_info Info() const { pm_pc_info i = {}; i.struct_size = sizeof(i); g_b.output(pc, &i); return i; }
    void Measured(int cls) { c.content_class = cls; char err[300] = ""; const int r = g_b.update(pc, &c, err, sizeof(err)); CHECK(r >= 0, "class %d: %s", cls, err); }
    static const pm_pc_tex* Dest(void* u, int64_t pts) { auto* g = static_cast<Graph*>(u); g->out.push_back({ pts, g->again ? g->again : Nv12(g->c.width, g->c.height, g->mark), nullptr }); g->at = { g->out.back().t.Get(), 0 }; return &g->at; }
    static void Done(void* u, int64_t) { static_cast<Graph*>(u)->done = true; }
    void Put(int n = 1)
    {
        char err[300] = "";
        for (; n > 0; --n, ++put) {
            const size_t had = out.size();
            CHECK(pair_(pc, put * step, put == 0, 1.0, &pair, &most, err, sizeof(err)) >= 0 && g_b.push(pc, film[put & 1].Get(), 0, put * step, put == 0, err, sizeof(err)) == 0, "picture %d: %s", put, err);
            for (int i = 0; i < 6; ++i) if (g_b.pollTex(pc, 5, Dest, Done, this, err, sizeof(err)) < 0) { CHECK(false, "poll: %s", err); break; }
            for (size_t i = had; i < out.size(); ++i) out[i].big = pmpc::EnlargedOf(out[i].t.Get());
        }
    }
    // pictures until the last one is, or is not, there enlarged too
    bool Until(bool big) { const ULONGLONG t0 = GetTickCount64(); do Put(); while ((out.empty() || !!out.back().big != big) && GetTickCount64() - t0 < kGraphMs); return !out.empty() && !!out.back().big == big; }
    int Big(size_t from = 0) const { return int(std::count_if(out.begin() + ptrdiff_t(from), out.end(), [](const Out& o) { return !!o.big; })); }
    int Turns() const { int n = 0; for (size_t i = 1; i < out.size(); ++i) n += !!out[i].big != !!out[i - 1].big; return n; }
};

// every anime model takes so many ms a megapixel on the card the stub core names, as a film measured it: in the store of this test's own data folder while it lives
struct Dear {
    bool stored = false;
    explicit Dear(double ms)
    {
        pm::GpuAdapter on; if (!pm::AdapterOfDevice(g_dev.Get(), on)) return;
        constexpr int kW = 1920, kH = 1080; constexpr size_t kPictures = 240; stored = true;
        for (int i = 0; i < pm::kAnimeSrModels; ++i) { pm::measure::CostKey k; k.method = pm::learned::kAnime; k.level = pm::learned::CardOf(pm::AnimeSrModel(i).id); k.inW = kW; k.inH = kH; k.outW = kW * 2; k.outH = kH * 2;
            pm::cost_file::Update([&](pm::measure::StoredCosts& to) { pm::Costs c; stored = pm::learned::Put(to, c, { "PushCore stub (RTX 5090 class)", pm::DriverText(on.driver) }, k, ms, pm::cost_file::NowMs(), kPictures, 0) && stored; }); }
    }
    ~Dear() { pm::cost_file::Again(); }
};

static void TestOneGraph()
{
    std::printf("== 8. one graph: the filter's makes what the output draws\n");
    pmpc::PcsrCore o; std::string why;
    CHECK(o.Init(g_b, OutSetup(pmpc::PcsrMode::Auto), Logger("one"), why), "init: %s", why.c_str());
    o.Ask(true); CHECK(pmpc::WishOf(g_dev.Get()).width == 1280 && pmpc::WishOf(g_dev.Get()).height == 720, "the output says what it draws");
    {
        Graph g(2); if (!g.pc) return;
        g.Put(8); g.Measured(kNotDrawn); g.Put(8);
        CHECK(!g.Big() && !g.Info().sr && !g.Info().real_out, "a film that is not drawn: %d enlarged, sr %d", g.Big(), g.Info().sr);
        g.Measured(kDrawn); const bool came = g.Until(true); const size_t first = size_t(std::find_if(g.out.begin(), g.out.end(), [](const Graph::Out& x) { return !!x.big; }) - g.out.begin()); g.Put(12);
        const pm_pc_info i = g.Info(); const auto l = LookOf(g.out.back().big);
        std::printf("  drawn: the pictures come enlarged from picture %d of %d on, %ux%u beside %ux%u; anime model %d, x%d\n", int(first), int(g.out.size()), l.w, l.h, i.width, i.height, i.anime_model, i.k);
        CHECK(came && i.sr == 1 && i.sr_method == 6 && i.width == W && i.height == H && i.real_out == 1 && i.k == 2, "drawn: sr %d method %u, %ux%u, x%d", i.sr, i.sr_method, i.width, i.height, i.k);
        CHECK(g.Big(first) == int(g.out.size() - first) && l.w > W && l.w * H == l.h * W && l.bits == 8 && l.matrix == 1, "each picture from there: %d of %d", g.Big(first), int(g.out.size() - first));
        // nothing is lost or comes twice: a made picture for each pair from the first on, and each of the film's from the change on
        int lost = 0, twice = 0; std::map<int64_t, int> n; for (const auto& x : g.out) ++n[(x.pts * 2 + kPicture / 2) / kPicture];
        for (int p = 0; p + 2 < g.put; ++p) lost += !n.count(p * 2 + 1); for (int64_t s = (g.out[first].pts * 2 + kPicture / 2) / kPicture; s < (g.put - 2) * 2; ++s) lost += !n.count(s); for (const auto& [at, times] : n) twice += times > 1;
        CHECK(!lost && !twice, "at the change %d pictures are lost, %d come twice", lost, twice);
        double off = 0; for (size_t x = g.out.size() - 4; x < g.out.size(); ++x) { const int64_t s = (g.out[x].pts * 2 + kPicture / 2) / kPicture; const double want = s & 1 ? (kDark + kLight) / 2 : s / 2 & 1 ? kLight : kDark; off = std::max({ off, std::fabs(MeanLuma(g.out[x].t.Get()) - want), std::fabs(MeanLuma(g.out[x].big) - want) }); }
        CHECK(off < 1.5, "both sizes show the picture of their time: %.1f codes off", off);
        // the output draws it, and its own look for one ends there
        D3D11_TEXTURE2D_DESC td = {}; td.Width = 1280; td.Height = 720; td.MipLevels = td.ArraySize = 1; td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1; td.BindFlags = D3D11_BIND_RENDER_TARGET; ComPtr<ID3D11Texture2D> window; g_dev->CreateTexture2D(&td, nullptr, &window);
        const auto shown = g.out[g.out.size() - 1]; std::vector<uint32_t> px; unsigned pw = 0, ph = 0; DXGI_FORMAT pf;
        CHECK(o.Sent(shown.t.Get()) && o.Got() && o.Draw(g_ctx.Get(), window.Get(), 0, 0, 1280, 720) && ReadPixels(window.Get(), px, pw, ph, pf), "the output draws the picture that came enlarged");
        const double want = (MeanLuma(shown.big) - 16) / 219 * 255, green = px.empty() ? -1 : double(px[size_t(360) * pw + 640] >> 8 & 255); CHECK(std::fabs(green - want) <= 1.5, "drawn: %.0f, want %.1f", green, want);
        CHECK(!o.Sent(g_src.Get()) && !o.Got() && !o.Draw(g_ctx.Get(), window.Get(), 0, 0, 1280, 720), "one that did not is the scaler's");
        const int feeds = o.Stat().opens; Feed(o); CHECK(!o.Running() && o.Stat().opens == feeds, "the output opens nothing beside the filter's graph");
        // textures: only one that is marked; one that is written again loses what hung there
        g.mark = false; g.Put(4); const size_t bare = g.out.size(); CHECK(!g.out[bare - 1].big && !g.out[bare - 2].big, "a texture nobody marked carries none"); g.mark = true; g.Put(4);
        const auto used = g.out.back(); CHECK(!!used.big && copy_(g.pc, g_src.Get(), 0, used.t.Get(), 0) == 0 && !pmpc::EnlargedOf(used.t.Get()), "a stand-in copied into its texture has none");
        g.again = g.out[g.out.size() - 2].t; CHECK(!!g.out[g.out.size() - 2].big, "the texture used again carried one");
        { const size_t from = g.out.size(); const auto keep = std::exchange(g.again, nullptr); o.Ask(false); g.Put(4); o.Ask(true); g.Put(8); CHECK(g.Big(from) == int(g.out.size() - from), "the output asks again after a moment: %d of %d stay enlarged", g.Big(from), int(g.out.size() - from)); g.again = keep; }
        o.Ask(false); const bool gone = g.Until(false); g.Put(6); const pm_pc_info b = g.Info();
        CHECK(gone && !b.sr && !g.out.back().big && !pmpc::EnlargedOf(g.again.Get()) && std::fabs(MeanLuma(g.again.Get()) - MeanLuma(g.out.back().t.Get())) < 1, "the output draws none any more: sr %d, on the texture used again %d", b.sr, !!g.out.back().big);
        g.again = nullptr;
        // the scaler made anew in the film: the older one ends after the new one asked
        { auto next = std::make_unique<pmpc::PcsrCore>(); CHECK(next->Init(g_b, OutSetup(pmpc::PcsrMode::Auto), Logger("next"), why), "init"); o.Ask(true); next->Ask(true); o.Ask(false); CHECK(pmpc::WishOf(g_dev.Get()).width == 1280, "the older output takes the new one's wish"); next.reset(); CHECK(!pmpc::WishOf(g_dev.Get()).width, "nobody asks"); }
        // held to the end: the picture outlives the bridge's instance
        o.Ask(true); CHECK(g.Until(true), "asked for again"); const ComPtr<pmpc::Enlarged> held = g.out.back().big; const double l0 = MeanLuma(held); g.out.clear(); g.Close(); CHECK(std::fabs(MeanLuma(held) - l0) < 0.5, "a picture on its way outlives the filter");
    }
    {   // the card is full in the middle of the film: one change on the screen, and none back until the user changes a setting
        Graph g(2); if (!g.pc) return; g.Measured(kDrawn); CHECK(g.Until(true), "enlarged"); const size_t kept = g.out.size();
        SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_ROOM_MB", L"0"); const bool gone = g.Until(false); g.Put(12); SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_ROOM_MB", nullptr); g.Put(24); const int turns = g.Turns(), sr = g.Info().sr;
        CHECK(kept && gone && turns == 1 + !g.out[0].big && !sr, "no room: the scaler changes %d times, sr %d", turns, sr);
        CHECK(pm::test::SeedSetting(pm::settings::kRow_grainRestore, L"On"), "a setting"); CHECK(g.Until(true), "after a change of the user's it is tried again"); pm::test::SeedSetting(pm::settings::kRow_grainRestore, L"Off");
    }
    for (const bool caller : { false, true }) {   // two films in what runs: the first is refused them, the next may have them. VLC's output says so, or the caller itself
        Graph g(2); if (!g.pc) return; g.c.film = 1; g.Measured(kDrawn); CHECK(g.Until(true), "enlarged"); SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_ROOM_MB", L"0"); const bool gone = g.Until(false); SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_ROOM_MB", nullptr);
        const size_t from = g.out.size(); g.Put(24); const int still = g.Big(from); if (caller) { g.c.film = 2; g.Measured(kDrawn); } else { o.Film(); o.Ask(true); }
        CHECK(gone && !still && g.Until(true), "the next film, said by the %s: refused %d, %d enlarged in the rest of the first, then %d", caller ? "caller" : "output", gone, still, !!g.out.back().big);
    }
    {   // no room from the start: nothing changes at all
        SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_ROOM_MB", L"8"); Graph g(2); if (!g.pc) return; g.Measured(kDrawn); g.Put(24); CHECK(!g.Big() && !g.Info().sr, "too little room for them: %d enlarged", g.Big()); SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_ROOM_MB", nullptr);
    }
    {   // a picture filter of the player's own behind ours: the output draws that one's pictures, and nobody looks at the enlarged ones
        Graph g(2); if (!g.pc) return; g.Measured(kDrawn); CHECK(g.Until(true), "enlarged"); int with = 0, turns = 0; bool was = true; g.out.clear(); constexpr int kFilm = 120; const ULONGLONG t0 = GetTickCount64(); constexpr ULONGLONG kLongMs = 6000;   // so many pictures, and so long: a short stall of many pictures a second says nothing
        for (int i = 0; i < kFilm || (was && GetTickCount64() - t0 < kLongMs); ++i) { g.Put(); for (const auto& o1 : g.out) { with += !!o1.big; turns += was != !!o1.big; was = !!o1.big; } g.out.clear(); g_ctx->Flush(); }
        std::printf("  nobody draws them: %d more were made, then none; sr %d\n", with, g.Info().sr); CHECK(!was && turns == 1 && !g.Info().sr, "nobody draws them: %d made, %d changes, sr %d", with, turns, g.Info().sr);
    }
    {   // the measured class switches them at once the first time, then at most every 30 s, as in every player
        Graph g(2); if (!g.pc) return; g.Measured(kDrawn); const ULONGLONG on = GetTickCount64(); CHECK(g.Until(true), "enlarged"); const size_t from = g.out.size(); g.Measured(kNotDrawn); g.Put(24); const int stay = g.Big(from), all = int(g.out.size() - from); g.out.clear();
        constexpr double kGapS = 30, kMostS = 60; double off = 0; while (off < kMostS) { g.Put(); off = double(GetTickCount64() - on) / 1000; if (!g.out.empty() && !g.out.back().big) break; for (const auto& x : g.out) LookOf(x.big); g.out.clear(); Sleep(50); }
        std::printf("  not drawn any more: %d of %d go on, none from %.1f s after the switch\n", stay, all, off); CHECK(stay == all && all > 24 && off >= kGapS - 1 && off < kMostS, "the class left drawn: %d of %d stay, the switch %.1f s after the first", stay, all, off);
    }
    {   // seek after seek, and nothing shown between them: what a seek drops was not left undrawn by anybody
        Graph g(2); if (!g.pc) return; g.Measured(kDrawn); CHECK(g.Until(true), "enlarged"); g.out.clear(); int dropped = 0; constexpr int kSeeks = 12, kEach = 8;
        for (int s = 0; s < kSeeks; ++s) { g.Put(kEach); dropped += g.Big(); g.out.clear(); g_ctx->Flush(); CHECK(flush_(g.pc) == 0, "a seek"); }
        g.Put(kEach); std::printf("  %d seeks in a row drop %d enlarged pictures nobody saw; behind them %d of %d come enlarged\n", kSeeks, dropped, g.Big(), int(g.out.size())); CHECK(dropped > 100 && g.Big() == int(g.out.size()) && !g.out.empty() && g.Info().sr, "after %d seeks: %d dropped, then %d of %d enlarged, sr %d", kSeeks, dropped, g.Big(), int(g.out.size()), g.Info().sr);
    }
    {   // the anime models were measured slow on this card: at the drawn verdict the pictures give way at once, before the film is late. The upscaler that then finds no room goes, and they are back
        const Dear slow(16); SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_PRESET", L"Visuals"); pmpc::PcsrCore uhd; pmpc::PcsrCore::Setup s = OutSetup(pmpc::PcsrMode::Auto); s.cfg.width = 1920; s.cfg.height = 1080; s.cfg.out_width = 3840; s.cfg.out_height = 2160; o.Ask(false);
        CHECK(slow.stored && uhd.Init(g_b, s, Logger("slow"), why), "stored %d, init: %s", slow.stored, why.c_str()); uhd.Ask(true); Graph g(0, 1920, 1080); if (!g.pc) return; const int before = g.k;
        g.Put(2); g.Measured(kDrawn); const bool big = g.Until(true); g.Put(4); const int fewer = g.most; const bool sr = g.Info().sr != 0;
        SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_ROOM_MB", L"1"); const bool gone = g.Until(false); g.Put(4); const int again = g.most; SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_ROOM_MB", nullptr); SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_PRESET", nullptr);
        std::printf("  the anime upscaler measured slow, Prefer visuals: x%d, then x%d with it, and x%d when it finds no room\n", before, fewer, again);
        CHECK(big && sr && fewer < before, "the pictures give way at the drawn verdict: x%d, then x%d, sr %d", before, fewer, sr); CHECK(gone && again == before && !g.Info().sr, "the upscaler goes: x%d of x%d are back, sr %d", again, before, g.Info().sr);
    }
    // another upscaler picked in PushMPC's settings is the user's word: a drawn film gets no anime one, and keeps its pictures; the anime upscaler for every picture, chosen in the player, runs all the same
    for (const wchar_t* word : { L"NIS", L"FSR", L"RTX" }) {
        CHECK(pm::test::SeedSetting(pm::settings::kRow_upscaler, word), "store %ls", word); o.Ask(true); Graph g(2); if (!g.pc) return; const int before = g.k; g.Put(2); g.Measured(kDrawn); g.Put(24); const pm_pc_info i = g.Info();
        std::printf("  %ls picked, a drawn film: %d of %d pictures enlarged, x%d, then x%d\n", word, g.Big(), int(g.out.size()), before, g.most); CHECK(!g.Big() && !i.sr && g.most == before, "%ls picked: %d enlarged, sr %d, x%d", word, g.Big(), i.sr, g.most);
    }
    { o.Ask(false); pmpc::PcsrCore pin; CHECK(pin.Init(g_b, OutSetup(pmpc::PcsrMode::Anime), Logger("nearer"), why), "init: %s", why.c_str()); pin.Ask(true); Graph g(2); if (!g.pc) return; g.Put(2); g.Measured(kNotDrawn); CHECK(g.Until(true) && g.Info().sr_method == 6, "RTX picked, but the anime upscaler for every picture in the player: it runs"); }
    CHECK(pm::test::SeedSetting(pm::settings::kRow_upscaler, L"Auto"), "store Auto"); o.Ask(true);
    // where the PC cannot do both, the preset's own order says what gives way: by the plan at the drawn verdict, and in a film that falls behind
    int gave = 0, kept = 0;
    for (const wchar_t* preset : { L"Visuals", L"Smoothness" }) for (const int fps : { 24, 60 }) {
        SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_PRESET", preset); const bool visuals = preset[0] == L'V';
        pmpc::PcsrCore uhd; pmpc::PcsrCore::Setup s = OutSetup(pmpc::PcsrMode::Auto); s.cfg.width = 1920; s.cfg.height = 1080; s.cfg.out_width = 3840; s.cfg.out_height = 2160; o.Ask(false); CHECK(uhd.Init(g_b, s, Logger("uhd"), why), "init: %s", why.c_str()); uhd.Ask(true);
        Graph g(0, 1920, 1080, fps); if (!g.pc) return; const int before = g.k; g.Put(2); g.Measured(kDrawn); const bool big = visuals && g.Until(true); if (!visuals) g.Put(12); const pm_pc_info i = g.Info();
        std::printf("  1080p%d to 4K, Auto's count, Prefer %ls: x%d, then x%d %s the anime upscaler\n", fps, preset, before, g.most, i.sr ? "with" : "without");
        if (visuals) {
            CHECK(big && i.sr && g.most <= before, "Prefer visuals, %d pictures a second: the upscaler runs: x%d, then x%d, sr %d", fps, before, g.most, i.sr);
            // no picture comes in its time, 60 ms waited for each, as the filter tells it
            // at x2 the cheaper made pictures go before the last of them: another graph, whose own pictures are judged anew
            const int fits = g.most; const ULONGLONG t0 = GetTickCount64();
            while (g.most >= fits && GetTickCount64() - t0 < 2 * kGraphMs) { g.Put(); for (int j = 1; j < g.pair; ++j) came_(g.pc, (g.put - 2) * g.step + g.step * j / g.pair, 0, 60); Sleep(20); }
            g.Until(true); const pm_pc_info late = g.Info(); std::printf("    it falls behind: x%d, then x%d %s the anime upscaler, after %.0f s and %d graphs\n", fits, g.most, late.sr ? "with" : "without", double(GetTickCount64() - t0) / 1000, late.updates - i.updates);
            gave += g.most < fits && late.sr && late.sr_method == 6 && g.out.back().big;
        }
        else { kept += !i.sr; CHECK(g.most == before, "Prefer smoothness, %d pictures a second: the pictures stay: x%d, then x%d, sr %d", fps, before, g.most, i.sr); }
    }
    {   // the user's own choice, the anime upscaler for every picture: on any content, and under Prefer smoothness too it is the pictures that give way
        SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_PRESET", L"Smoothness"); pmpc::PcsrCore pin; pmpc::PcsrCore::Setup s = OutSetup(pmpc::PcsrMode::Anime); s.cfg.width = 1920; s.cfg.height = 1080; s.cfg.out_width = 3840; s.cfg.out_height = 2160; o.Ask(false); CHECK(pin.Init(g_b, s, Logger("pinned"), why), "init: %s", why.c_str()); pin.Ask(true);
        Graph g(0, 1920, 1080); if (!g.pc) return; g.Put(2); g.Measured(kNotDrawn); const bool big = g.Until(true); const int fits = g.most; const ULONGLONG t0 = GetTickCount64();
        while (g.most >= fits && GetTickCount64() - t0 < kGraphMs) { g.Put(); for (int j = 1; j < g.pair; ++j) came_(g.pc, (g.put - 2) * g.step + g.step * j / g.pair, 0, 60); Sleep(20); }
        g.Until(true); const pm_pc_info late = g.Info(); std::printf("  the anime upscaler for every picture, a film that is not drawn, Prefer smoothness: x%d, behind x%d %s it\n", fits, g.most, late.sr ? "with" : "without");
        CHECK(big && g.most < fits && late.sr && late.sr_method == 6 && g.out.back().big, "pinned: enlarged %d, x%d then x%d, sr %d", big, fits, g.most, late.sr);
    }
    CHECK(gave == 2 && kept, "where both do not fit: Prefer visuals kept the upscaler and gave pictures up in %d of 2 films, Prefer smoothness gave the upscaler up in %d", gave, kept);
    SetEnvironmentVariableW(L"PUSHMPC_TEST_PC_PRESET", nullptr);
}
