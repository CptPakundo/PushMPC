// Rows of pm_pc_abi_test.cpp, which includes this once behind its helpers
#pragma once
// 9. the output info's generation (pushcore_abi.h), the stub core called directly: an HDR open with the rewritten block
// (PUSHCORE_STUB_HDR_META); a live multiplier change is a new generation that the hosts' SyncOutputInfo takes with the new
// multiplier; an apply with nothing changed is none
static void TestOutputInfo()
{
    constexpr uint32_t kBt2020 = 9, kPq = 16, kPeak = 360, kLight = 420;   // the block below, as the stub reports it
    std::printf("== 9. output info generation (stub core direct)\n");
    const pm::Core core = pm::LoadCore(pm::CoreFile(g_stub), L"");
    const PushCoreApi* api = &core.api;
    ComPtr<ID3D11Device> dev;
    const D3D_FEATURE_LEVEL fl[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    if (!core || FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, fl, 2, D3D11_SDK_VERSION, &dev, nullptr, nullptr))) {
        CHECK(false, "stub api / WARP device %s", core.why.c_str()); return;
    }
    SetEnvironmentVariableW(L"PUSHCORE_STUB_HDR_META", L"360,50,420,180");
    auto ps = pmSized<PushCoreSettings>(); ps.multiplier = 4;
    auto cfg = pmSized<PushCoreConfig>(); cfg.callerNow = PUSHCORE_NOW; cfg.settings = &ps;
    PushCoreStreamInfo si = {}; si.structSize = sizeof(si); si.width = W; si.height = H; si.format = PUSHCORE_INPUT_P010;
    si.range = 1; si.matrix = si.primaries = kBt2020; si.transfer = kPq; si.displayHdr = 1;
    char err[256] = {};
    PushCore* c = api->open(&cfg, &si, dev.Get(), err, sizeof(err));
    SetEnvironmentVariableW(L"PUSHCORE_STUB_HDR_META", nullptr);
    if (!c) { CHECK(false, "stub open: %s", err); return; }
    PushCoreOutputInfo cur = {}; auto oi = pmSized<PushCoreOutputInfo>();
    auto noLog = [](const std::string&) {};
    CHECK(SyncOutputInfo(api, c, cur, noLog) && cur.generation >= 1 && cur.multiplier == 4, "open: generation %u multiplier %u", cur.generation, cur.multiplier);
    CHECK(cur.hdrMetaRewritten == 1 && cur.hdr10Metadata.maxMasteringLuminance == kPeak && cur.hdr10Metadata.maxContentLightLevel == kLight, "open: the rewritten block");
    const uint32_t g0 = cur.generation;
    ps.multiplier = 2;
    CHECK(api->setSettings(c, &ps) == PUSHCORE_OK && api->applySettings(c) == PUSHCORE_OK, "live multiplier 4 -> 2");
    CHECK(SyncOutputInfo(api, c, cur, noLog) && cur.generation == g0 + 1 && cur.multiplier == 2 && cur.hdrMetaRewritten == 1,
          "live multiplier: generation %u (open %u), multiplier %u", cur.generation, g0, cur.multiplier);
    CHECK(api->applySettings(c) == PUSHCORE_OK && api->outputInfo(c, &oi) == PUSHCORE_OK && oi.generation == g0 + 1, "nothing changed: no new generation (%u)", oi.generation);
    // Colour vision assist on, off, on: the core's word is told each time as a new generation; another strength of it is none
    uint32_t last = oi.generation; const uint32_t green = pm::vision::WordOf({ pm::vision::Kind::Green, 100 }), half = pm::vision::WordOf({ pm::vision::Kind::Green, 50 });
    for (const uint32_t word : { green, half, 0u, green }) {
        const bool was = cur.recoloured != 0; ps.colourVision = word; ps.extMask = word ? ps.extMask | PUSHCORE_EXT_COLOUR_VISION : ps.extMask & ~PUSHCORE_EXT_COLOUR_VISION;
        CHECK(api->setSettings(c, &ps) == PUSHCORE_OK && api->applySettings(c) == PUSHCORE_OK && SyncOutputInfo(api, c, cur, noLog) && cur.recoloured == uint32_t(word != 0) && cur.generation == last + uint32_t(was != (word != 0)), "the assist %x: recoloured %u, generation %u after %u", word, cur.recoloured, cur.generation, last);
        last = cur.generation; }
    {   // a core of number 7 writes its own struct, 592 bytes: what lies behind them stays 0
        constexpr uint32_t kSeven = 592; PushCoreOutputInfo mine = pmSized<PushCoreOutputInfo>(), its = cur; its.recoloured = 1; pmGive(&mine, &its, kSeven);
        CHECK(offsetof(PushCoreOutputInfo, recoloured) >= kSeven && mine.recoloured == 0 && mine.generation == cur.generation, "a core of number 7: recoloured %x", mine.recoloured); }
    std::printf("  generation %u -> %u, multiplier 4 -> %u\n", g0, cur.generation, cur.multiplier);
    api->close(c);
}
