#pragma once
// a part of held_test.cpp, read after its Check()
// The areas left alone (logic/picture/areas.h) as the compose's last step, SDR's and HDR10's formats, over a frame as made and over a held flash:
// inside the real frame before bit for bit, outside nothing changed, on the edge the one weight; another box on the same pass
static void TestAreas()
{
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    const D3D_FEATURE_LEVEL fl[] = { D3D_FEATURE_LEVEL_11_1 };
    pushmpc::HoldCompose hc;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, fl, 1, D3D11_SDK_VERSION, &dev, nullptr, &ctx)) || !hc.init(dev.Get())) { Check(false, "areas: WARP device and pass " + hc.why()); return; }
    const uint32_t W = 1280, H = 1440;   // the soft edge is 2.7 pixels
    for (const DXGI_FORMAT format : { DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R10G10B10A2_UNORM }) {
        const uint32_t bits = format == DXGI_FORMAT_R8G8B8A8_UNORM ? 8 : 10, rgb = (1u << 3 * bits) - 1;
        std::mt19937 rng(5); std::vector<uint32_t> px[3];   // A, B, the generated frame
        ComPtr<ID3D11Texture2D> tex[3];
        D3D11_TEXTURE2D_DESC d{}; d.Width = W; d.Height = H; d.MipLevels = 1; d.ArraySize = 1; d.Format = format; d.SampleDesc = {1, 0}; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const auto fill = [&](int i) { const D3D11_SUBRESOURCE_DATA s{ px[i].data(), W * 4, 0 }; dev->CreateTexture2D(&d, &s, tex[i].ReleaseAndGetAddressOf()); };
        for (int i = 0; i < 3; ++i) { px[i].resize(size_t(W) * H); for (auto& v : px[i]) v = uint32_t(rng()); fill(i); }
        for (const char* text : { "10,20.5,30,40;BottomRight", "0,0,100,3", "12.5,33,20,10" }) for (const bool flash : { false, true }) {
            pushmpc::HoldCompose::Pass p; p.flags = pushmpc::HoldCompose::kAreas; p.areas = *pm::areas::Read(text); p.t = 0.75f;
            if (flash) p.flags |= pushmpc::HoldCompose::kWhole | pushmpc::HoldCompose::kNearest;
            fill(2);
            bool ok = hc.compose(ctx.Get(), tex[2].Get(), tex[0].Get(), tex[1].Get(), p);
            D3D11_TEXTURE2D_DESC sd = d; sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ComPtr<ID3D11Texture2D> st; dev->CreateTexture2D(&sd, nullptr, &st); ctx->CopyResource(st.Get(), tex[2].Get());
            D3D11_MAPPED_SUBRESOURCE m{}; ok = ok && SUCCEEDED(ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m));
            int in = 0, edge = 0, wrongIn = 0, wrongOut = 0, wrongEdge = 0;
            for (uint32_t y = 0; ok && y < H; ++y) for (uint32_t x = 0; x < W; ++x) {
                const size_t i = size_t(y) * W + x;
                const uint32_t got = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch)[x], a = px[0][i], o = px[flash ? 1 : 2][i];
                const float w = pm::areas::Weight(float(x) + 0.5f, float(y) + 0.5f, W, H, pm::areas::Feather(H), p.areas);
                int worst = (got ^ px[2][i]) & ~rgb ? 1 << bits : 0;   // alpha stays the generated frame's
                for (uint32_t c = 0; c < 3; ++c) {
                    const auto at = [&](uint32_t v) { return int(v >> c * bits & ((1u << bits) - 1)); };
                    worst = std::max(worst, std::abs(at(got) - int(std::lround(at(o) + (at(a) - at(o)) * double(w)))));
                }
                if (w >= 1) { ++in; wrongIn += worst != 0; } else if (w > 0) { ++edge; wrongEdge += worst > 1; } else wrongOut += worst > (flash ? 1 : 0);
            }
            if (ok) ctx->Unmap(st.Get(), 0);
            Check(ok && in > 0 && edge > 0 && wrongIn + wrongOut + wrongEdge == 0, "areas \"" + std::string(text) + "\", " + std::to_string(bits) + " bits, " + (flash ? "over a held flash" : "over a frame as made") + ": " + std::to_string(in) + " pixels inside ("
                + std::to_string(wrongIn) + " not the real frame before), " + std::to_string(edge) + " on the edge (" + std::to_string(wrongEdge) + " wrong), " + std::to_string(wrongOut) + " changed outside");
        }
    }
}
