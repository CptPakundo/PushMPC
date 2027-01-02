// Rows of mpv_engine_test.cpp, which includes this once behind its helpers
#pragma once
#include "../../platform/store/system_store.h"   // UpdateSettings, below this run's own root
// Colour vision assist in an HDR film: what is told of each picture goes with the core's word, not with what was asked of it. PQ by the stream's words, in NV12: an older WARP (windows-2022's) has no P010
static void TestD3D11Assist(logic_test::Counts& lt_counts_, const pmeng_api* api)
{
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx; if (!Warp(lt_counts_, "d3d11: the assist", dev, ctx)) return;
    const UINT W = 336, H = 192; ComPtr<ID3D11Texture2D> in;   // a size no other row has: the route's first guess of a film's colours is what the last one of that size, format and rate had
    const UINT slices = NewNV12(dev.Get(), W, H, 1, in); CHECK_MSG(slices, "the assist: this adapter makes no NV12 texture"); if (!slices) return;
    const bool older = EnvOn("PUSHCORE_STUB_OLDER");
    struct Row { const char* option; int kind; bool pass; bool keeps; } const rows[] = { { "on", 2, false, true }, { "off", 0, true, true }, { "on", 2, true, older } };   // in this order: the core that stays warm is not taken over with the settings it has
    for (const Row& r : rows) {
        _putenv_s("PUSHCORE_STUB_NO_VISION", r.pass ? "0" : "1"); const pm::StoreSave stored = pm::UpdateSettings([&](pm::Settings& s) { s.colourVision = r.kind; }); CHECK(stored == pm::StoreSave::Ok || stored == pm::StoreSave::Unchanged);
        pmeng_device pd = pmSized<pmeng_device>(); pd.mem = PMENG_MEM_D3D11; pd.d3d11_device = dev.Get(); pmeng_output out = pmSized<pmeng_output>(); char err[512] = {};
        pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = PMENG_FMT_NV12; st.fps_num = 24; st.fps_den = 1; st.range = 1; st.matrix = 9; st.primaries = 9; st.transfer = 16;
        const std::string opts = std::string("core_dir=") + PME_STUB_DIR + "\nsharper=off\ndisplay_fps=48\ndisplay_hdr=1\nfile=9" + std::to_string(&r - rows) + "\n";
        void* const h = api->open(&pd, &st, opts.c_str(), &out, err, sizeof(err)); CHECK_MSG(h, "the assist %s: open: %s", r.option, err); if (!h) continue;
        pmeng_image im = pmSized<pmeng_image>(); im.mem = PMENG_MEM_D3D11; im.fmt = PMENG_FMT_NV12; im.width = W; im.height = H; im.d3d11_texture = in.Get(); im.range = 1; im.matrix = 9; im.primaries = 9; im.transfer = 16;   // no Dolby Vision in it, as the player says
        CHECK_MSG(api->submit(h, &im, 0, 0) == PMENG_OK, "the assist %s: submit: %s", r.option, api->last_error(h)); api->describe(h, &out);
        std::printf("the assist %s, its pass %s: HDR10+ is %s\n", r.option, r.pass ? "there" : "not made", out.keep_dynamic_hdr ? "handed on" : "dropped");
        CHECK_MSG(out.hdr_output && (out.keep_dynamic_hdr != 0) == r.keeps && !out.replace_static_hdr, "the assist %s, pass %d: HDR %d, keep_dynamic_hdr %d", r.option, int(r.pass), int(out.hdr_output), int(out.keep_dynamic_hdr));
        api->close(h);
    }
    _putenv_s("PUSHCORE_STUB_NO_VISION", "0"); (void)pm::UpdateSettings([](pm::Settings& s) { s.colourVision = 0; });
}
