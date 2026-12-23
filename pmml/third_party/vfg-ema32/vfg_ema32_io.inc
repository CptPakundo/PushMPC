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
    for (int i = 0; i < 3; ++i) {
        const std::string f = gb.opts.floatPlanes ? planes[i] : gb.addNode("Cast", { planes[i] }, "", "", { makeAttrInt("to", ONNX_FLOAT) });
        p[i] = gb.addNode("Mul", { f, invMax });
    }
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
        const std::string scaled = gb.addNode("Mul", { gb.addNode("Clip", { x, zero, one }), mx });
        // float codes are rounded by the host (WebGPU has no Round)
        if (gb.opts.floatPlanes) gb.addNode("Identity", { scaled }, name);
        else gb.addNode("Cast", { gb.addNode("Round", { scaled }) }, name, "", { makeAttrInt("to", kOnnxUint16) });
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

std::vector<PbWriter> ioPlaneInputs(const std::string& prefix, bool yuv, int64_t H, int64_t W, std::string (&names)[3], int64_t type) {
    static const char* rgbN[3] = { "r", "g", "b" };
    static const char* yuvN[3] = { "y", "u", "v" };
    std::vector<PbWriter> v;
    for (int i = 0; i < 3; ++i) {
        names[i] = prefix + "_" + (yuv ? yuvN[i] : rgbN[i]);
        const bool sub = yuv && i > 0;
        v.push_back(makeValueInfo(names[i], type, { 1, 1, sub ? H / 2 : H, sub ? W / 2 : W }));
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
    const int64_t planeType = options.floatPlanes ? ONNX_FLOAT : kOnnxUint16;
    std::vector<PbWriter> inputs = ioPlaneInputs("a", yuv, H, W, a, planeType);
    for (auto& v : ioPlaneInputs("b", yuv, H, W, b, planeType)) inputs.push_back(std::move(v));
    inputs.push_back(makeValueInfo("colour", ONNX_FLOAT, { 8 }));
    const std::string fa = ioToRgb(gb, a, yuv, "colour", H, W), fb = ioToRgb(gb, b, yuv, "colour", H, W);
    gb.addNode("Identity", { fa }, "frame_a");
    gb.addNode("Identity", { fb }, "frame_b");
    // network input: clipped (upstream samples UNORM textures), resized at pixel centres, edge-padded by index tables.
    // Each frame is clipped on its own before the concat: with one Clip after Concat(frame_a, frame_b), DirectML
    // (ORT 1.24.4 as pinned and 1.20.1, DML 1.15.4, NVIDIA and AMD) returned frame_a / frame_b clipped too (P704).
    const std::string ca = gb.addNode("Clip", { fa, ioScalar(gb, 0.0f, "io_zero"), ioScalar(gb, 1.0f, "io_one") });
    const std::string cb = gb.addNode("Clip", { fb, ioScalar(gb, 0.0f, "io_zero"), ioScalar(gb, 1.0f, "io_one") });
    std::string ab = gb.addNode("Concat", { ca, cb }, "", "", { makeAttrInt("axis", 0) });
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

bool buildFgxMergeOnnx(const FgxFlowGeometry& g, bool yuv, const FgxBuildOptions& options, std::vector<uint8_t>& outBytes, std::string& error) {
    if (g.srcW < 2 || g.srcH < 2 || (yuv && (g.srcW % 2 || g.srcH % 2)) || g.flowW == 0 || g.flowH == 0 || g.padW < g.flowW + g.padL ||
        g.padH < g.flowH + g.padT) {
        error = "VFG-EMA merge: bad geometry";
        return false;
    }
    OnnxBuilder gb("mg_");
    gb.opts = options;
    const int64_t H = g.srcH, W = g.srcW;
    const int64_t netType = options.fp32 ? ONNX_FLOAT : ONNX_FLOAT16;
    auto toF32 = [&](const std::string& x) { return options.fp32 ? x : gb.addNode("Cast", { x }, "", "", { makeAttrInt("to", ONNX_FLOAT) }); };
    // flow and mask: the real (unpadded) area, upsampled at pixel centres to the full size; flow in full-size pixels
    auto crop = [&](const std::string& x) {
        return gb.sliceAxes(x, { int64_t(g.padT), int64_t(g.padL) }, { int64_t(g.padT + g.flowH), int64_t(g.padL + g.flowW) }, { 2, 3 });
    };
    std::vector<float> scale(8);
    for (int i = 0; i < 8; ++i) scale[size_t(i)] = (i % 2 == 0) ? float(g.srcW) / float(g.flowW) : float(g.srcH) / float(g.flowH);
    const std::string flowUp = gb.addNode("Mul", { gb.resizeBilinear4D(crop(toF32("flow")), 1, 8, H, W), gb.constFp32(scale, { 1, 8, 1, 1 }, "mg_flow_scale") });
    const std::string weights = gb.addNode("Softmax", { gb.resizeBilinear4D(crop(toF32("mask")), 1, 4, H, W) }, "", "", { makeAttrInt("axis", 1) });
    // grid = pixel / (size - 1) * 2 - 1 (align corners): x + dx at the border clamp, as the shader's clamp(ox + dx, 0, W - 1)
    std::vector<float> bx(static_cast<size_t>(W)), by(static_cast<size_t>(H));
    for (int64_t x = 0; x < W; ++x) bx[size_t(x)] = 2.0f * float(x) / float(W - 1) - 1.0f;
    for (int64_t y = 0; y < H; ++y) by[size_t(y)] = 2.0f * float(y) / float(H - 1) - 1.0f;
    const std::string cbx = gb.constFp32(bx, { 1, 1, 1, W }, "mg_base_x"), cby = gb.constFp32(by, { 1, 1, H, 1 }, "mg_base_y");
    const std::string kx = ioScalar(gb, 2.0f / float(W - 1), "mg_kx"), ky = ioScalar(gb, 2.0f / float(H - 1), "mg_ky");
    std::string sum;
    std::string pbx, pby;   // gatherWarp: pixel positions
    if (options.gatherWarp) {
        std::vector<float> px(static_cast<size_t>(W)), py(static_cast<size_t>(H));
        for (int64_t x = 0; x < W; ++x) px[size_t(x)] = float(x);
        for (int64_t y = 0; y < H; ++y) py[size_t(y)] = float(y);
        pbx = gb.constFp32(px, { 1, 1, 1, W }, "mg_pix_x");
        pby = gb.constFp32(py, { 1, 1, H, 1 }, "mg_pix_y");
    }
    for (int k = 0; k < 4; ++k) {
        const std::string fx = gb.sliceAxes(flowUp, { 2 * k }, { 2 * k + 1 }, { 1 }), fy = gb.sliceAxes(flowUp, { 2 * k + 1 }, { 2 * k + 2 }, { 1 });
        if (options.gatherWarp) {
            const std::string warped = gatherWarpF32(gb, (k % 2 == 0) ? "frame_a" : "frame_b", gb.addNode("Add", { fx, pbx }), gb.addNode("Add", { fy, pby }), 3, H, W);
            const std::string term = gb.addNode("Mul", { warped, gb.sliceAxes(weights, { k }, { k + 1 }, { 1 }) });
            sum = sum.empty() ? term : gb.addNode("Add", { sum, term });
            continue;
        }
        const std::string gx = gb.addNode("Add", { gb.addNode("Mul", { fx, kx }), cbx }), gy = gb.addNode("Add", { gb.addNode("Mul", { fy, ky }), cby });
        const std::string grid = gb.transpose(gb.addNode("Concat", { gx, gy }, "", "", { makeAttrInt("axis", 1) }), { 0, 2, 3, 1 });
        const std::string src = (k % 2 == 0) ? "frame_a" : "frame_b";
        const std::string warped = gb.addNode("GridSample", { src, grid }, "", "mg_warp" + std::to_string(k), {
            makeAttrString("mode", "bilinear"),
            makeAttrString("padding_mode", "border"),
            makeAttrInt("align_corners", 1),
        });
        const std::string term = gb.addNode("Mul", { warped, gb.sliceAxes(weights, { k }, { k + 1 }, { 1 }) });
        sum = sum.empty() ? term : gb.addNode("Add", { sum, term });
    }
    static const char* rgbN[3] = { "out_r", "out_g", "out_b" };
    static const char* yuvN[3] = { "out_y", "out_u", "out_v" };
    const std::string outs[3] = { yuv ? yuvN[0] : rgbN[0], yuv ? yuvN[1] : rgbN[1], yuv ? yuvN[2] : rgbN[2] };
    ioFromRgb(gb, sum, yuv, "colour", outs);
    std::vector<PbWriter> outputs;
    for (int i = 0; i < 3; ++i) {
        const bool sub = yuv && i > 0;
        outputs.push_back(makeValueInfo(outs[i], options.floatPlanes ? ONNX_FLOAT : kOnnxUint16, { 1, 1, sub ? H / 2 : H, sub ? W / 2 : W }));
    }
    outBytes = gb.serializeModel(yuv ? "vfg_merge_yuv" : "vfg_merge_rgb",
        {
            makeValueInfo("frame_a", ONNX_FLOAT, { 1, 3, H, W }),
            makeValueInfo("frame_b", ONNX_FLOAT, { 1, 3, H, W }),
            makeValueInfo("flow", netType, { 1, 8, int64_t(g.padH), int64_t(g.padW) }),
            makeValueInfo("mask", netType, { 1, 4, int64_t(g.padH), int64_t(g.padW) }),
            makeValueInfo("colour", ONNX_FLOAT, { 8 }),
        }, outputs, 17);
    return true;
}

// PushMPC: FP16 convolutions as the network builds them (OnnxBuilder::conv2d, so options.padChannels applies), one per
// entry of cins: x<i> [1, cins[i], h, w] -> y<i> [1, cout, h, w], 3x3, stride 1, pad 1, with the given weights
// [cout][cins[i]][3][3] and bias [cout] (FP16 bits); for the on-machine Conv check (pmml vfgEmaConvCheck)
bool buildFgxConvProbeOnnx(const FgxBuildOptions& options, const std::vector<int64_t>& cins, int64_t cout, int64_t h, int64_t w,
                           const std::vector<std::vector<uint16_t>>& weights, const std::vector<std::vector<uint16_t>>& biases,
                           std::vector<uint8_t>& outBytes) {
    if (cins.empty() || weights.size() != cins.size() || biases.size() != cins.size()) return false;
    OnnxBuilder gb("cp_");
    gb.opts = options;
    std::vector<PbWriter> inputs, outputs;
    for (size_t i = 0; i < cins.size(); ++i) {
        FgxTensor wt, bt;
        wt.dims = { cout, cins[i], 3, 3 };
        wt.fp16 = weights[i];
        bt.dims = { cout };
        bt.fp16 = biases[i];
        if (wt.fp16.size() != size_t(cout * cins[i] * 9) || bt.fp16.size() != size_t(cout)) return false;
        const std::string x = "x" + std::to_string(i), y = "y" + std::to_string(i);
        gb.addNode("Identity", { gb.conv2d(x, wt, &bt, 1, 1, 1, 1, "cp" + std::to_string(i)) }, y);
        inputs.push_back(makeValueInfo(x, ONNX_FLOAT16, { 1, cins[i], h, w }));
        outputs.push_back(makeValueInfo(y, ONNX_FLOAT16, { 1, cout, h, w }));
    }
    outBytes = gb.serializeModel("vfg_conv_probe", inputs, outputs, 17);
    return true;
}
