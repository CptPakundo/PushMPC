// SPDX-License-Identifier: GPL-3.0-or-later
// PushMPC: the graphs around the network, included at the end of VfgEma32OnnxBuilder.cpp (OnnxBuilder is file-local).
//   pack:  16-bit planes (RGB or YUV 4:2:0) + colour -> frame_a, frame_b (RGB float, full size) and imgs_pad (the
//          network input: clipped to 0..1, bilinear half-pixel resize to the flow size, edge-replicated to the padded
//          size; FP16 unless fp32), as upstream's VfgAmdPreprocess.hlsl
//   merge: frame_a, frame_b, flow, mask -> 16-bit planes: flow and mask cropped and bilinearly upsampled (half pixel),
//          the flow scaled to full-size pixels, 4 backward warps (bilinear, border, align corners), a softmax of the 4
//          masks, the weighted sum, as upstream's VfgAmdFinalMerge.hlsl
// The colour conversion is pmml's make_graphs.py to_rgb / from_rgb. colour = Colour::packed():
// kr, kb, yOff, yScale, cOff, cScale, maxValue, 0.

namespace {

constexpr int64_t kOnnxUint16 = 4;

std::string ioColour(OnnxBuilder& gb, const std::string& colour, int i) {
    return gb.addNode("Gather", { colour, gb.constI64({ i }, "io_ci" + std::to_string(i)) });
}

std::string ioScalar(OnnxBuilder& gb, float v, const std::string& name) {
    return gb.constFp32({ v }, {}, name);
}

// planes -> RGB float [1, 3, H, W] (not clipped)
std::string ioToRgb(OnnxBuilder& gb, const std::string (&planes)[3], bool yuv, const std::string& colour, int64_t H, int64_t W) {
    const std::string invMax = gb.addNode("Reciprocal", { ioColour(gb, colour, 6) });
    std::string p[3];
    for (int i = 0; i < 3; ++i) p[i] = gb.addNode("Mul", { gb.addNode("Cast", { planes[i] }, "", "", { makeAttrInt("to", ONNX_FLOAT) }), invMax });
    if (!yuv) return gb.addNode("Concat", { p[0], p[1], p[2] }, "", "", { makeAttrInt("axis", 1) });
    const std::string kr = ioColour(gb, colour, 0), kb = ioColour(gb, colour, 1), yo = ioColour(gb, colour, 2), ys = ioColour(gb, colour, 3),
                      co = ioColour(gb, colour, 4), cs = ioColour(gb, colour, 5);
    const std::string one = ioScalar(gb, 1.0f, "io_one"), two = ioScalar(gb, 2.0f, "io_two");
    const std::string uv = gb.resizeBilinear4D(gb.addNode("Concat", { p[1], p[2] }, "", "", { makeAttrInt("axis", 1) }), 1, 2, H, W);
    const std::string yl = gb.addNode("Div", { gb.addNode("Sub", { p[0], yo }), ys });
    const std::string uvc = gb.addNode("Div", { gb.addNode("Sub", { uv, co }), cs });
    const std::string cb = gb.sliceAxes(uvc, { 0 }, { 1 }, { 1 }), cr = gb.sliceAxes(uvc, { 1 }, { 2 }, { 1 });
    const std::string kg = gb.addNode("Sub", { gb.addNode("Sub", { one, kr }), kb });
    const std::string r = gb.addNode("Add", { yl, gb.addNode("Mul", { cr, gb.addNode("Mul", { two, gb.addNode("Sub", { one, kr }) }) }) });
    const std::string b = gb.addNode("Add", { yl, gb.addNode("Mul", { cb, gb.addNode("Mul", { two, gb.addNode("Sub", { one, kb }) }) }) });
    const std::string g = gb.addNode("Div", { gb.addNode("Sub", { gb.addNode("Sub", { yl, gb.addNode("Mul", { kr, r }) }), gb.addNode("Mul", { kb, b }) }), kg });
    return gb.addNode("Concat", { r, g, b }, "", "", { makeAttrInt("axis", 1) });
}

// RGB float [1, 3, H, W] -> planes (rounded, clipped), named outs
void ioFromRgb(OnnxBuilder& gb, const std::string& rgb, bool yuv, const std::string& colour, const std::string (&outs)[3]) {
    const std::string mx = ioColour(gb, colour, 6);
    const std::string zero = ioScalar(gb, 0.0f, "io_zero"), one = ioScalar(gb, 1.0f, "io_one"), two = ioScalar(gb, 2.0f, "io_two");
    auto code = [&](const std::string& x, const std::string& name) {
        const std::string q = gb.addNode("Round", { gb.addNode("Mul", { gb.addNode("Clip", { x, zero, one }), mx }) });
        gb.addNode("Cast", { q }, name, "", { makeAttrInt("to", kOnnxUint16) });
    };
    std::string ch[3];
    for (int i = 0; i < 3; ++i) ch[i] = gb.sliceAxes(rgb, { i }, { i + 1 }, { 1 });
    if (!yuv) {
        for (int i = 0; i < 3; ++i) code(ch[i], outs[i]);
        return;
    }
    const std::string kr = ioColour(gb, colour, 0), kb = ioColour(gb, colour, 1), yo = ioColour(gb, colour, 2), ys = ioColour(gb, colour, 3),
                      co = ioColour(gb, colour, 4), cs = ioColour(gb, colour, 5);
    const std::string kg = gb.addNode("Sub", { gb.addNode("Sub", { one, kr }), kb });
    const std::string yl = gb.addNode("Add", { gb.addNode("Add", { gb.addNode("Mul", { kr, ch[0] }), gb.addNode("Mul", { kg, ch[1] }) }), gb.addNode("Mul", { kb, ch[2] }) });
    const std::string cb = gb.addNode("Div", { gb.addNode("Sub", { ch[2], yl }), gb.addNode("Mul", { two, gb.addNode("Sub", { one, kb }) }) });
    const std::string cr = gb.addNode("Div", { gb.addNode("Sub", { ch[0], yl }), gb.addNode("Mul", { two, gb.addNode("Sub", { one, kr }) }) });
    code(gb.addNode("Add", { gb.addNode("Mul", { yl, ys }), yo }), outs[0]);
    std::string uv = gb.addNode("AveragePool", { gb.addNode("Concat", { cb, cr }, "", "", { makeAttrInt("axis", 1) }) }, "", "", {
        makeAttrInts("kernel_shape", { 2, 2 }), makeAttrInts("strides", { 2, 2 }), makeAttrInts("pads", { 0, 0, 0, 0 }) });
    uv = gb.addNode("Add", { gb.addNode("Mul", { uv, cs }), co });
    code(gb.sliceAxes(uv, { 0 }, { 1 }, { 1 }), outs[1]);
    code(gb.sliceAxes(uv, { 1 }, { 2 }, { 1 }), outs[2]);
}

std::vector<PbWriter> ioPlaneInputs(const std::string& prefix, bool yuv, int64_t H, int64_t W, std::string (&names)[3]) {
    static const char* rgbN[3] = { "r", "g", "b" };
    static const char* yuvN[3] = { "y", "u", "v" };
    std::vector<PbWriter> v;
    for (int i = 0; i < 3; ++i) {
        names[i] = prefix + "_" + (yuv ? yuvN[i] : rgbN[i]);
        const bool sub = yuv && i > 0;
        v.push_back(makeValueInfo(names[i], kOnnxUint16, { 1, 1, sub ? H / 2 : H, sub ? W / 2 : W }));
    }
    return v;
}

} // namespace

bool buildFgxPackOnnx(const FgxFlowGeometry& g, bool yuv, const FgxBuildOptions& options, std::vector<uint8_t>& outBytes, std::string& error) {
    if (g.srcW < 2 || g.srcH < 2 || (yuv && (g.srcW % 2 || g.srcH % 2)) || g.flowW == 0 || g.flowH == 0 || g.padW < g.flowW || g.padH < g.flowH) {
        error = "VFG-EMA pack: bad geometry";
        return false;
    }
    OnnxBuilder gb("pk_");
    gb.opts = options;
    const int64_t H = g.srcH, W = g.srcW;
    std::string a[3], b[3];
    std::vector<PbWriter> inputs = ioPlaneInputs("a", yuv, H, W, a);
    for (auto& v : ioPlaneInputs("b", yuv, H, W, b)) inputs.push_back(std::move(v));
    inputs.push_back(makeValueInfo("colour", ONNX_FLOAT, { 8 }));
    const std::string fa = ioToRgb(gb, a, yuv, "colour", H, W), fb = ioToRgb(gb, b, yuv, "colour", H, W);
    gb.addNode("Identity", { fa }, "frame_a");
    gb.addNode("Identity", { fb }, "frame_b");
    // network input: clipped (upstream samples UNORM textures), resized at pixel centres, edge-padded by index tables
    std::string ab = gb.addNode("Concat", { fa, fb }, "", "", { makeAttrInt("axis", 0) });
    ab = gb.addNode("Clip", { ab, ioScalar(gb, 0.0f, "io_zero"), ioScalar(gb, 1.0f, "io_one") });
    ab = gb.resizeBilinear4D(ab, 2, 3, g.flowH, g.flowW);
    std::vector<int64_t> rows(g.padH), cols(g.padW);
    for (uint32_t y = 0; y < g.padH; ++y) rows[y] = std::clamp<int64_t>(int64_t(y) - int64_t(g.padT), 0, int64_t(g.flowH) - 1);
    for (uint32_t x = 0; x < g.padW; ++x) cols[x] = std::clamp<int64_t>(int64_t(x) - int64_t(g.padL), 0, int64_t(g.flowW) - 1);
    ab = gb.addNode("Gather", { ab, gb.constI64(rows, "pk_rows") }, "", "", { makeAttrInt("axis", 2) });
    ab = gb.addNode("Gather", { ab, gb.constI64(cols, "pk_cols") }, "", "", { makeAttrInt("axis", 3) });
    if (options.fp32) gb.addNode("Identity", { ab }, "imgs_pad");
    else gb.addNode("Cast", { ab }, "imgs_pad", "", { makeAttrInt("to", ONNX_FLOAT16) });
    outBytes = gb.serializeModel(yuv ? "vfg_pack_yuv" : "vfg_pack_rgb", inputs,
        {
            makeValueInfo("frame_a", ONNX_FLOAT, { 1, 3, H, W }),
            makeValueInfo("frame_b", ONNX_FLOAT, { 1, 3, H, W }),
            makeValueInfo("imgs_pad", options.fp32 ? ONNX_FLOAT : ONNX_FLOAT16, { 2, 3, int64_t(g.padH), int64_t(g.padW) }),
        }, 17);
    return true;
}
