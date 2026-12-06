// SPDX-License-Identifier: GPL-3.0-or-later
// VFG-EMA (see include/pmml/vfg_ema.h): the weight table, the graph builders, SHA-256 for golden graph checks.
#include "pmml/vfg_ema.h"

#include "VfgEma32OnnxBuilder.h"
#include "internal.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <sstream>
#include <unordered_map>

namespace veyra::pipeline::amd_vfg_detail {
// vfg_ema32_io.inc (PushMPC's own part of the vendored builder)
bool buildFgxConvProbeOnnx(const FgxBuildOptions& options, const std::vector<int64_t>& cins, int64_t cout, int64_t h, int64_t w,
                           const std::vector<std::vector<uint16_t>>& weights, const std::vector<std::vector<uint16_t>>& biases,
                           std::vector<uint8_t>& outBytes);
}

namespace pmml {

namespace vd = veyra::pipeline::amd_vfg_detail;

struct VfgEmaWeights {
    std::unordered_map<std::string, vd::FgxTensor> t;
};

std::shared_ptr<const VfgEmaWeights> vfgEmaLoadWeights(const std::string& path, std::string* err) {
    auto w = std::make_shared<VfgEmaWeights>();
    std::string e;
    if (!vd::loadFgxEma32Weights(std::filesystem::u8path(path), w->t, e)) {
        if (err) *err = e;
        return nullptr;
    }
    return w;
}

std::string vfgEmaFindWeights(const std::string& runtimeDir, std::string* tried) {
    std::vector<std::string> c;
    auto env = [](const char* n) { const char* v = std::getenv(n); return std::string(v ? v : ""); };
    if (!env("PMML_VFG_WEIGHTS").empty()) {   // the override: used as it is (a wrong path fails to load, it is not skipped)
        if (tried) *tried = env("PMML_VFG_WEIGHTS");
        return env("PMML_VFG_WEIGHTS");
    }
    const std::string rt = runtimeDir.empty() ? std::string() : runtimeDir + "/";
    if (!rt.empty()) c.push_back(rt + "models/fgxema32.table");
#ifdef _WIN32
    const std::string dll = "runtime/nvidia-vfg/nvVFXVideoFrameGeneration.dll";
    if (!rt.empty()) c.push_back(rt + "../" + dll);   // pmml beside runtime\ in %LOCALAPPDATA%\PushMPC
    if (!env("LOCALAPPDATA").empty()) c.push_back(env("LOCALAPPDATA") + "/PushMPC/" + dll);
    // the AMD package (AMD, Intel and other GPUs) installs the same file (same SHA-256 pin) in runtime\amd-vfg
    const std::string amd = "runtime/amd-vfg/nvVFXVideoFrameGeneration.dll";
    if (!rt.empty()) c.push_back(rt + "../" + amd);
    if (!env("LOCALAPPDATA").empty()) c.push_back(env("LOCALAPPDATA") + "/PushMPC/" + amd);
#else
    const std::string so = "nvidia-vfx/nvvfx/libs/libnvVFXVideoFrameGeneration.so";
    if (!rt.empty()) c.push_back(rt + "../" + so);   // pmml beside nvidia-vfx in <data>/pushmpc
    if (!env("HOME").empty()) c.push_back(env("HOME") + "/.local/share/pushmpc/" + so);
#endif
    std::string t;
    for (const auto& p : c) {
        t += (t.empty() ? "" : ";") + p;
        std::error_code ec;
        if (std::filesystem::is_regular_file(std::filesystem::u8path(p), ec)) {
            if (tried) *tried = t;
            return p;
        }
    }
    if (tried) *tried = t;
    return {};
}

// one candidate header at h: the table's end, or an error. NVIDIA's Linux library also holds the magic as an x86
// immediate in its code (before the table), so a candidate that does not parse is skipped, not fatal.
static bool vfgEmaTableAt(const uint8_t* data, size_t bytes, size_t h, size_t* end, std::string* err) {
    if (bytes - h < 16) { if (err) *err = "no FGXEMA32 table in the file"; return false; }
    uint32_t version = 0, count = 0;
    std::memcpy(&version, data + h + 8, 4);
    std::memcpy(&count, data + h + 12, 4);
    if (version != 1 || count == 0 || count > 4096) { if (err) *err = "unsupported FGXEMA32 header"; return false; }
    size_t pos = h + 16;
    for (uint32_t i = 0; i < count; ++i) {
        if (bytes - pos < 84) { if (err) *err = "truncated FGXEMA32 tensor header"; return false; }
        uint32_t nameLen = 0;
        uint64_t nbytes = 0;
        std::memcpy(&nameLen, data + pos, 4);
        std::memcpy(&nbytes, data + pos + 76, 8);
        pos += 84;
        if (nameLen == 0 || nameLen > 512 || nameLen > bytes - pos || nbytes > bytes - pos - nameLen) { if (err) *err = "malformed FGXEMA32 tensor entry"; return false; }
        pos += nameLen + size_t(nbytes);
    }
    *end = pos;
    return true;
}

bool vfgEmaTableExtent(const uint8_t* data, size_t bytes, size_t* begin, size_t* end, std::string* err) {
    static const char magic[] = "FGXEMA32";
    std::string first;   // the first candidate's error is the one reported when none parses
    for (const uint8_t* h = data; (h = std::search(h, data + bytes, magic, magic + 8)) != data + bytes; ++h) {
        std::string e;
        if (vfgEmaTableAt(data, bytes, size_t(h - data), end, &e)) { *begin = size_t(h - data); return true; }
        if (first.empty()) first = e;
    }
    if (err) *err = first.empty() ? "no FGXEMA32 table in the file" : first;
    return false;
}

bool vfgEmaExtractTable(const std::string& src, const std::string& out, std::string* sha, size_t* tableBytes, std::string* err) {
    std::ifstream f(std::filesystem::u8path(src), std::ios::binary);
    if (!f) { if (err) *err = "cannot read " + src; return false; }
    std::vector<uint8_t> all((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    size_t b = 0, e = 0;
    if (!vfgEmaTableExtent(all.data(), all.size(), &b, &e, err)) return false;
    const std::string digest = sha256Hex(all.data() + b, e - b);
    const auto tmp = std::filesystem::u8path(out + ".tmp");
    {
        std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
        if (!o || !o.write(reinterpret_cast<const char*>(all.data() + b), std::streamsize(e - b))) { if (err) *err = "cannot write " + out; return false; }
    }
    std::error_code ec;
    std::filesystem::rename(tmp, std::filesystem::u8path(out), ec);
    if (ec) { if (err) *err = "cannot write " + out + ": " + ec.message(); return false; }
    std::ofstream(std::filesystem::u8path(out + ".sha256"), std::ios::trunc) << digest << "\n";
    if (sha) *sha = digest;
    if (tableBytes) *tableBytes = e - b;
    return true;
}

size_t vfgEmaTensorCount(const VfgEmaWeights& w) { return w.t.size(); }

std::vector<std::pair<std::string, std::vector<int64_t>>> vfgEmaLayout(const VfgEmaWeights& w) {
    std::vector<std::pair<std::string, std::vector<int64_t>>> r;
    for (const auto& kv : w.t) r.push_back({kv.first, kv.second.dims});
    std::sort(r.begin(), r.end());
    return r;
}

VfgEmaGeometry vfgEmaGeometry(int width, int height, int targetShort) {
    const auto g = vd::computeFgxFlowGeometry(uint32_t(width), uint32_t(height), uint32_t(targetShort));
    VfgEmaGeometry r;
    r.srcW = int(g.srcW); r.srcH = int(g.srcH); r.flowW = int(g.flowW); r.flowH = int(g.flowH); r.padW = int(g.padW); r.padH = int(g.padH);
    r.padL = int(g.padL); r.padR = int(g.padR); r.padT = int(g.padT); r.padB = int(g.padB);
    return r;
}

bool vfgEmaBuild(const VfgEmaWeights& w, const std::string& graph, int padW, int padH, std::vector<uint8_t>* out, std::string* err) {
    return vfgEmaBuild(w, graph, padW, padH, VfgEmaBuildOptions{}, out, err);
}

bool vfgEmaBuild(const VfgEmaWeights& w, const std::string& graph, int padW, int padH, const VfgEmaBuildOptions& opt, std::vector<uint8_t>* out,
                 std::string* err) {
    if (padW < 32 || padH < 32 || padW % 32 || padH % 32) { if (err) *err = "VFG-EMA: the padded size must be a multiple of 32"; return false; }
    vd::FgxBuildOptions bo;
    bo.tanhGelu = opt.tanhGelu;
    bo.padChannels = opt.padChannels;
    bo.headProbe = opt.headProbe;
    bo.gatherWarp = opt.gatherWarp;
    bo.fp32 = opt.fp32;
    std::string e;
    bool ok = false;
    if (graph == "backbone") ok = vd::buildFgxEma32BackboneOnnx(w.t, uint32_t(padH), uint32_t(padW), bo, *out, e);
    else if (graph == "flowhead") ok = vd::buildFgxEma32FlowHeadOnnx(w.t, uint32_t(padH), uint32_t(padW), bo, *out, e);
    else e = "VFG-EMA: no graph " + graph;
    if (!ok && err) *err = e;
    return ok;
}

namespace {

uint16_t toHalf(float f) {
    uint32_t x;
    std::memcpy(&x, &f, 4);
    const uint32_t sign = (x >> 16) & 0x8000u;
    x &= 0x7fffffffu;
    if (x >= 0x7f800000u) return uint16_t(sign | 0x7c00u | (x > 0x7f800000u ? 0x200u : 0u));
    if (x >= 0x477ff000u) return uint16_t(sign | 0x7c00u);   // rounds past 65504
    if (x < 0x38800000u) {                                     // subnormal or zero
        if (x < 0x33000000u) return uint16_t(sign);
        const uint32_t e = x >> 23, m = (x & 0x7fffffu) | 0x800000u;
        // value = m * 2^(e-150); the half subnormal unit is 2^-24: h = m * 2^(e-126), rounded to nearest even
        const int rs = int(126 - e);
        uint32_t h = m >> rs;
        const uint32_t rem = m & ((1u << rs) - 1u), halfway = 1u << (rs - 1);
        if (rem > halfway || (rem == halfway && (h & 1u))) ++h;
        return uint16_t(sign | h);
    }
    uint32_t h = ((x - 0x38000000u) >> 13);
    const uint32_t rem = x & 0x1fffu;
    if (rem > 0x1000u || (rem == 0x1000u && (h & 1u))) ++h;
    return uint16_t(sign | h);
}

float fromHalf(uint16_t h) {
    const uint32_t sign = uint32_t(h & 0x8000u) << 16, e = (h >> 10) & 31u, m = h & 0x3ffu;
    uint32_t x;
    if (e == 0) {
        if (!m) x = sign;
        else { float f = float(m) * (1.0f / 16777216.0f); std::memcpy(&x, &f, 4); x |= sign; }
    } else if (e == 31) x = sign | 0x7f800000u | (m << 13);
    else x = sign | ((e + 112u) << 23) | (m << 13);
    float f;
    std::memcpy(&f, &x, 4);
    return f;
}

detail::GraphTensor tensorOf(const std::string& name, const std::vector<int64_t>& shape, const float* v, size_t n, bool fp32) {
    detail::GraphTensor t;
    t.name = name;
    t.shape = shape;
    if (fp32) {
        t.type = 1;
        t.data.resize(n * 4);
        std::memcpy(t.data.data(), v, n * 4);
    } else {
        t.type = 10;
        t.data.resize(n * 2);
        for (size_t i = 0; i < n; ++i) { const uint16_t h = toHalf(v[i]); std::memcpy(&t.data[i * 2], &h, 2); }
    }
    return t;
}

void toFloats(const detail::GraphTensor& t, std::vector<float>* out) {
    if (t.type == 1) {
        out->resize(t.data.size() / 4);
        std::memcpy(out->data(), t.data.data(), t.data.size());
        return;
    }
    out->resize(t.data.size() / 2);
    for (size_t i = 0; i < out->size(); ++i) { uint16_t h; std::memcpy(&h, &t.data[i * 2], 2); (*out)[i] = fromHalf(h); }
}

// a plane of 16-bit codes (rows of w with a stride) as a tensor: UINT16, or float codes (floatPlanes)
detail::GraphTensor planeTensor(const std::string& name, const uint16_t* src, ptrdiff_t stride, int w, int h, bool asFloat) {
    detail::GraphTensor t;
    t.name = name;
    t.type = asFloat ? 1 : 4;
    t.shape = {1, 1, h, w};
    t.data.resize(size_t(w) * h * (asFloat ? 4 : 2));
    for (int y = 0; y < h; ++y) {
        if (!asFloat) { std::memcpy(&t.data[size_t(y) * w * 2], src + y * stride, size_t(w) * 2); continue; }
        float* d = reinterpret_cast<float*>(&t.data[size_t(y) * w * 4]);
        for (int x = 0; x < w; ++x) d[x] = float(src[y * stride + x]);
    }
    return t;
}

// an output plane (UINT16 or float codes) into rows of w with a stride
bool planeOut(const detail::GraphTensor& t, uint16_t* dst, ptrdiff_t stride, int w, int h) {
    const bool f = t.type == 1;
    if (t.data.size() != size_t(w) * h * (f ? 4 : 2)) return false;
    for (int y = 0; y < h; ++y) {
        if (!f) { std::memcpy(dst + y * stride, &t.data[size_t(y) * w * 2], size_t(w) * 2); continue; }
        const float* s = reinterpret_cast<const float*>(&t.data[size_t(y) * w * 4]);
        for (int x = 0; x < w; ++x) dst[y * stride + x] = uint16_t(std::clamp(std::lround(s[x]), 0L, 65535L));
    }
    return true;
}

class FlowRunner final : public VfgEmaFlowRunner {
public:
    bool init(const VfgEmaWeights& w, const VfgEmaBuildOptions& opt, const std::string& runtimeDir, const Backend& b, int padW, int padH, std::string* err) {
        opt_ = opt; padW_ = padW; padH_ = padH;
        std::vector<uint8_t> bytes;
        if (!vfgEmaBuild(w, "backbone", padW, padH, opt, &bytes, err)) return false;
        backbone_ = detail::createOrtGraph(runtimeDir, b, bytes, {}, err, true);
        if (!backbone_) return false;
        if (!vfgEmaBuild(w, "flowhead", padW, padH, opt, &bytes, err)) return false;
        head_ = detail::createOrtGraph(runtimeDir, b, bytes, {}, err, true);
        if (!head_) return false;
        describe_ = "VFG-EMA " + std::to_string(padW) + "x" + std::to_string(padH) + (opt.fp32 ? " fp32" : " fp16") + (opt.tanhGelu ? " tanh-gelu" : "") + (opt.padChannels ? " pad-channels" : "") +
                    (opt.gatherWarp ? " gather-warp" : "") + " on " + backbone_->describe();
        return true;
    }
    bool setPair(const float* imgsPad, std::string* err) override {
        const size_t n = size_t(2) * 3 * padH_ * padW_;
        imgs_ = tensorOf("imgs_pad", {2, 3, padH_, padW_}, imgsPad, n, opt_.fp32);
        const double t0 = detail::nowMs();
        if (!backbone_->run({imgs_}, &feats_, err)) return false;
        backboneMs = detail::nowMs() - t0;
        return true;
    }
    bool flow(float t, std::vector<float>* flow, std::vector<float>* mask, std::string* err) override {
        std::vector<detail::GraphTensor> in = {imgs_, tensorOf("timestep", {1, 1, 1, 1}, &t, 1, opt_.fp32)};
        for (const auto& f : feats_) in.push_back(f);
        std::vector<detail::GraphTensor> out;
        const double t0 = detail::nowMs();
        if (!head_->run(in, &out, err)) return false;
        headMs = detail::nowMs() - t0;
        probes_.clear();
        for (const auto& o : out) {
            if (o.name == "flow") toFloats(o, flow);
            else if (o.name == "mask") toFloats(o, mask);
            else if (o.name.rfind("probe_", 0) == 0) { std::vector<float> v; toFloats(o, &v); probes_.push_back({o.name, std::move(v)}); }
        }
        return flow->size() == size_t(8) * padH_ * padW_ && mask->size() == size_t(4) * padH_ * padW_;
    }
    void features(std::vector<std::pair<std::string, std::vector<float>>>* out) const override {
        out->clear();
        for (const auto& f : feats_) { std::vector<float> v; toFloats(f, &v); out->push_back({f.name, std::move(v)}); }
    }
    bool flowFrom(float t, const std::vector<std::pair<std::string, std::vector<float>>>& feats, std::vector<float>* flow, std::vector<float>* mask,
                  std::string* err) override {
        std::vector<detail::GraphTensor> saved = feats_;
        for (size_t i = 0; i < feats_.size() && i < feats.size(); ++i)
            feats_[i] = tensorOf(feats_[i].name, feats_[i].shape, feats[i].second.data(), feats[i].second.size(), opt_.fp32);
        const bool ok = this->flow(t, flow, mask, err);
        feats_ = saved;
        return ok;
    }
    void probes(std::vector<std::pair<std::string, std::vector<float>>>* out) const override { *out = probes_; }
    std::string describe() const override { return describe_; }

private:
    VfgEmaBuildOptions opt_;
    int64_t padW_ = 0, padH_ = 0;
    std::unique_ptr<detail::GraphSession> backbone_, head_;
    detail::GraphTensor imgs_;
    std::vector<detail::GraphTensor> feats_;
    std::vector<std::pair<std::string, std::vector<float>>> probes_;
    std::string describe_;
};

}  // namespace

bool vfgEmaGeluCheck(const std::string& runtimeDir, const Backend& b, bool tanhGelu, double* worst, std::string* err) {
    std::vector<float> x;
    for (int i = -4000; i <= 4000; ++i) x.push_back(float(i) * 0.05f);   // -200 .. 200, every 0.05
    for (float s : {1e-4f, 3e-3f, 0.7f, 39.9f, 40.5f, 65504.f}) { x.push_back(s); x.push_back(-s); }
    vd::FgxBuildOptions bo;
    bo.tanhGelu = tanhGelu;
    std::vector<uint8_t> bytes;
    vd::buildFgxGeluProbeOnnx(bo, int64_t(x.size()), bytes);
    auto s = detail::createOrtGraph(runtimeDir, b, bytes, {}, err, true);
    if (!s) return false;
    std::vector<detail::GraphTensor> out;
    if (!s->run({tensorOf("x", {int64_t(x.size())}, x.data(), x.size(), false)}, &out, err)) return false;
    std::vector<float> y;
    if (out.empty()) { if (err) *err = "no output"; return false; }
    toFloats(out[0], &y);
    *worst = 0;
    for (size_t i = 0; i < x.size(); ++i) {
        const double xi = fromHalf(toHalf(x[i]));
        const double ref = 0.5 * xi * (1.0 + std::tanh(0.7978845608028654 * (xi + 0.044715 * xi * xi * xi)));
        const double e = std::fabs(double(y[i]) - ref) / std::max(1.0, std::fabs(ref));
        *worst = std::isfinite(e) ? std::max(*worst, e) : 1e30;
    }
    return true;
}

std::unique_ptr<VfgEmaFlowRunner> VfgEmaFlowRunner::create(const VfgEmaWeights& w, const VfgEmaBuildOptions& opt, const std::string& runtimeDir, const Backend& b,
                                                           int padW, int padH, std::string* err) {
    auto r = std::make_unique<FlowRunner>();
    if (!r->init(w, opt, runtimeDir, b, padW, padH, err)) return nullptr;
    return r;
}

namespace {

float bilinearClamped(const float* p, int w, int h, float x, float y) {
    const float fx = std::floor(x), fy = std::floor(y);
    const float ax = x - fx, ay = y - fy;
    auto at = [&](int xx, int yy) { return p[size_t(std::clamp(yy, 0, h - 1)) * w + std::clamp(xx, 0, w - 1)]; };
    const int x0 = int(fx), y0 = int(fy);
    return (at(x0, y0) * (1 - ax) + at(x0 + 1, y0) * ax) * (1 - ay) + (at(x0, y0 + 1) * (1 - ax) + at(x0 + 1, y0 + 1) * ax) * ay;
}

double psnrOf(const float* a, const float* b, size_t n) {
    double se = 0;
    for (size_t i = 0; i < n; ++i) { const double d = double(a[i]) - b[i]; se += d * d; }
    const double mse = se / double(n);
    return mse < 1e-20 ? 200.0 : 10.0 * std::log10(1.0 / mse);
}

// a synthetic pair of 16-bit planes: gradients, a checker edge and fine texture; the second frame moved (13, 6) px
void synthPlanes(int w, int h, bool yuv, const Colour& c, int f, std::vector<uint16_t> (&pl)[3]) {
    const int cw = yuv ? w / 2 : w, ch = yuv ? h / 2 : h;
    const float mx = c.maxValue;
    for (int p = 0; p < 3; ++p) {
        const int pw = p ? cw : w, ph = p ? ch : h, sc = p && yuv ? 2 : 1;
        pl[p].resize(size_t(pw) * ph);
        for (int y = 0; y < ph; ++y)
            for (int x = 0; x < pw; ++x) {
                const float X = float(x * sc - f * 13), Y = float(y * sc - f * 6);
                float v = 0.5f + 0.3f * std::sin(X / 23.f + p) * std::cos(Y / 17.f) + 0.1f * std::sin(X * 0.9f + Y * 0.7f) + (((int(X) >> 6) + (int(Y) >> 6)) & 1 ? 0.15f : -0.15f);
                if (yuv && p) v = 0.5f + (v - 0.5f) * 0.4f;
                pl[p][size_t(y) * pw + x] = uint16_t(std::lround(std::clamp(v, 0.f, 1.f) * mx));
            }
    }
}

}  // namespace

bool vfgEmaBuildPack(int width, int height, int targetShort, bool yuv, const VfgEmaBuildOptions& opt, std::vector<uint8_t>* out, std::string* err) {
    vd::FgxBuildOptions bo;
    bo.fp32 = opt.fp32;
    bo.floatPlanes = opt.floatPlanes;
    std::string e;
    if (!vd::buildFgxPackOnnx(vd::computeFgxFlowGeometry(uint32_t(width), uint32_t(height), uint32_t(targetShort)), yuv, bo, *out, e)) {
        if (err) *err = e;
        return false;
    }
    return true;
}

void vfgEmaPackRef(const float* rgbA, const float* rgbB, const VfgEmaGeometry& g, float* imgsPad) {
    const size_t plane = size_t(g.srcW) * g.srcH;
    std::vector<float> clipped(plane);
    for (int f = 0; f < 2; ++f)
        for (int c = 0; c < 3; ++c) {
            const float* src = (f ? rgbB : rgbA) + plane * c;
            for (size_t i = 0; i < plane; ++i) clipped[i] = std::clamp(src[i], 0.f, 1.f);
            float* dst = imgsPad + (size_t(f) * 3 + c) * g.padH * g.padW;
            for (int py = 0; py < g.padH; ++py) {
                const int fy = std::clamp(py - g.padT, 0, g.flowH - 1);
                const float sy = (float(fy) + 0.5f) * float(g.srcH) / float(g.flowH) - 0.5f;
                for (int px = 0; px < g.padW; ++px) {
                    const int fx = std::clamp(px - g.padL, 0, g.flowW - 1);
                    const float sx = (float(fx) + 0.5f) * float(g.srcW) / float(g.flowW) - 0.5f;
                    dst[size_t(py) * g.padW + px] = bilinearClamped(clipped.data(), g.srcW, g.srcH, sx, sy);
                }
            }
        }
}

bool vfgEmaPackCheck(const std::string& runtimeDir, const Backend& b, int width, int height, int targetShort, bool yuv, double* dbFrames, double* dbImgs,
                     std::string* err) {
    return vfgEmaPackCheck(runtimeDir, b, vfgEmaVariantFor(b), width, height, targetShort, yuv, dbFrames, dbImgs, err);
}

bool vfgEmaPackCheck(const std::string& runtimeDir, const Backend& b, const VfgEmaBuildOptions& opt, int width, int height, int targetShort, bool yuv,
                     double* dbFrames, double* dbImgs, std::string* err) {
    const Colour c = Colour::limited(10);
    const auto g = vfgEmaGeometry(width, height, targetShort);
    std::vector<uint8_t> bytes;
    if (!vfgEmaBuildPack(width, height, targetShort, yuv, opt, &bytes, err)) return false;
    auto s = detail::createOrtGraph(runtimeDir, b, bytes, {}, err, true);
    if (!s) return false;
    std::vector<uint16_t> pl[2][3];
    std::vector<detail::GraphTensor> in;
    static const char* rgbN[3] = {"r", "g", "b"};
    static const char* yuvN[3] = {"y", "u", "v"};
    for (int f = 0; f < 2; ++f) {
        synthPlanes(width, height, yuv, c, f, pl[f]);
        for (int p = 0; p < 3; ++p) {
            const bool sub = yuv && p;
            const int pw = sub ? width / 2 : width, ph = sub ? height / 2 : height;
            in.push_back(planeTensor(std::string(f ? "b_" : "a_") + (yuv ? yuvN[p] : rgbN[p]), pl[f][p].data(), pw, pw, ph, opt.floatPlanes));
        }
    }
    const auto packed = c.packed();
    in.push_back(tensorOf("colour", {8}, packed.data(), 8, true));
    std::vector<detail::GraphTensor> out;
    if (!s->run(in, &out, err)) return false;
    const size_t plane = size_t(width) * height;
    std::vector<float> ref[2];
    for (int f = 0; f < 2; ++f) {
        Frame fr;
        for (int p = 0; p < 3; ++p) { fr.plane[p] = pl[f][p].data(); fr.stride[p] = (yuv && p) ? width / 2 : width; }
        ref[f].resize(plane * 3);
        detail::planesToRgb(fr, yuv ? PlaneFormat::Yuv420 : PlaneFormat::Rgb, c, width, height, ref[f].data());
    }
    std::vector<float> imgsRef(size_t(2) * 3 * g.padH * g.padW);
    vfgEmaPackRef(ref[0].data(), ref[1].data(), g, imgsRef.data());
    *dbFrames = 200; *dbImgs = 0;
    bool seen[3] = {};
    for (const auto& o : out) {
        std::vector<float> v;
        toFloats(o, &v);
        if (o.name == "frame_a" || o.name == "frame_b") {
            const auto& r = ref[o.name == "frame_b"];
            if (v.size() != r.size()) { if (err) *err = o.name + ": wrong size"; return false; }
            *dbFrames = std::min(*dbFrames, psnrOf(v.data(), r.data(), v.size()));
            seen[o.name == "frame_b"] = true;
        } else if (o.name == "imgs_pad") {
            if (v.size() != imgsRef.size()) { if (err) *err = "imgs_pad: wrong size"; return false; }
            *dbImgs = psnrOf(v.data(), imgsRef.data(), v.size());
            seen[2] = true;
        }
    }
    if (!seen[0] || !seen[1] || !seen[2]) { if (err) *err = "pack: missing outputs"; return false; }
    return true;
}

bool vfgEmaBuildMerge(int width, int height, int targetShort, bool yuv, const VfgEmaBuildOptions& opt, std::vector<uint8_t>* out, std::string* err) {
    vd::FgxBuildOptions bo;
    bo.fp32 = opt.fp32;
    bo.floatPlanes = opt.floatPlanes;
    bo.gatherWarp = opt.gatherWarp;
    std::string e;
    if (!vd::buildFgxMergeOnnx(vd::computeFgxFlowGeometry(uint32_t(width), uint32_t(height), uint32_t(targetShort)), yuv, bo, *out, e)) {
        if (err) *err = e;
        return false;
    }
    return true;
}

void vfgEmaMergeRef(const float* rgbA, const float* rgbB, const float* flow, const float* mask, const VfgEmaGeometry& g, float* rgbOut) {
    const size_t plane = size_t(g.srcW) * g.srcH, pplane = size_t(g.padW) * g.padH;
    const float scaleX = float(g.srcW) / float(g.flowW), scaleY = float(g.srcH) / float(g.flowH);
    for (int oy = 0; oy < g.srcH; ++oy)
        for (int ox = 0; ox < g.srcW; ++ox) {
            // flow and mask at this pixel: bilinear at pixel centres (half pixel) in the real area, clamped
            const float fx = std::clamp((float(ox) + 0.5f) * (float(g.flowW) / float(g.srcW)) - 0.5f, 0.f, float(g.flowW - 1));
            const float fy = std::clamp((float(oy) + 0.5f) * (float(g.flowH) / float(g.srcH)) - 0.5f, 0.f, float(g.flowH - 1));
            const int ix0 = int(std::floor(fx)), iy0 = int(std::floor(fy));
            const int ix1 = std::min(ix0 + 1, g.flowW - 1), iy1 = std::min(iy0 + 1, g.flowH - 1);
            const float wx = fx - float(ix0), wy = fy - float(iy0);
            auto samp = [&](const float* p, int c) {
                const float* q = p + pplane * c;
                const size_t r0 = size_t(iy0 + g.padT) * g.padW, r1 = size_t(iy1 + g.padT) * g.padW;
                const float v00 = q[r0 + ix0 + g.padL], v10 = q[r0 + ix1 + g.padL], v01 = q[r1 + ix0 + g.padL], v11 = q[r1 + ix1 + g.padL];
                return (v00 + (v10 - v00) * wx) + ((v01 + (v11 - v01) * wx) - (v00 + (v10 - v00) * wx)) * wy;
            };
            float m[4], mMax = -1e30f;
            for (int k = 0; k < 4; ++k) { m[k] = samp(mask, k); mMax = std::max(mMax, m[k]); }
            float e[4], sum = 0;
            for (int k = 0; k < 4; ++k) { e[k] = std::exp(m[k] - mMax); sum += e[k]; }
            float rgb[3] = {};
            for (int k = 0; k < 4; ++k) {
                const float sx = std::clamp(float(ox) + samp(flow, 2 * k) * scaleX, 0.f, float(g.srcW - 1));
                const float sy = std::clamp(float(oy) + samp(flow, 2 * k + 1) * scaleY, 0.f, float(g.srcH - 1));
                const float* src = (k % 2 == 0) ? rgbA : rgbB;
                for (int c = 0; c < 3; ++c) rgb[c] += bilinearClamped(src + plane * c, g.srcW, g.srcH, sx, sy) * e[k];
            }
            for (int c = 0; c < 3; ++c) rgbOut[plane * c + size_t(oy) * g.srcW + ox] = rgb[c] / sum;
        }
}

bool vfgEmaMergeCheck(const std::string& runtimeDir, const Backend& b, int width, int height, int targetShort, bool yuv, double* db, std::string* err) {
    return vfgEmaMergeCheck(runtimeDir, b, vfgEmaVariantFor(b), width, height, targetShort, yuv, db, err);
}

bool vfgEmaMergeCheck(const std::string& runtimeDir, const Backend& b, const VfgEmaBuildOptions& opt, int width, int height, int targetShort, bool yuv,
                      double* db, std::string* err) {
    const Colour c = Colour::limited(10);
    const auto g = vfgEmaGeometry(width, height, targetShort);
    std::vector<uint8_t> bytes;
    if (!vfgEmaBuildMerge(width, height, targetShort, yuv, opt, &bytes, err)) return false;
    auto s = detail::createOrtGraph(runtimeDir, b, bytes, {}, err, true);
    if (!s) return false;
    const size_t plane = size_t(width) * height, pplane = size_t(g.padW) * g.padH;
    std::vector<uint16_t> pl[2][3];
    std::vector<float> rgb[2];
    for (int f = 0; f < 2; ++f) {
        synthPlanes(width, height, yuv, c, f, pl[f]);
        Frame fr;
        for (int p = 0; p < 3; ++p) { fr.plane[p] = pl[f][p].data(); fr.stride[p] = (yuv && p) ? width / 2 : width; }
        rgb[f].resize(plane * 3);
        detail::planesToRgb(fr, yuv ? PlaneFormat::Yuv420 : PlaneFormat::Rgb, c, width, height, rgb[f].data());
    }
    // flow (in flow-size pixels): smooth motion, plus a band pushed 400 px past the borders; masks: smooth logits
    std::vector<float> flow(pplane * 8), mask(pplane * 4);
    for (int y = 0; y < g.padH; ++y)
        for (int x = 0; x < g.padW; ++x) {
            const size_t i = size_t(y) * g.padW + x;
            for (int k = 0; k < 8; ++k) {
                float v = 6.f * std::sin(x / 37.f + k) * std::cos(y / 29.f - k) + (k % 2 ? -2.5f : 3.f);
                if (y > g.padH / 3 && y < g.padH / 3 + 12) v += (k % 4 < 2 ? -400.f : 400.f);
                flow[pplane * k + i] = fromHalf(toHalf(v));   // the values an FP16 head gives
            }
            for (int k = 0; k < 4; ++k) mask[pplane * k + i] = fromHalf(toHalf(3.f * std::sin(x / 19.f * (k + 1)) * std::cos(y / 23.f + k)));
        }
    std::vector<detail::GraphTensor> in = {tensorOf("frame_a", {1, 3, height, width}, rgb[0].data(), plane * 3, true),
                                           tensorOf("frame_b", {1, 3, height, width}, rgb[1].data(), plane * 3, true),
                                           tensorOf("flow", {1, 8, g.padH, g.padW}, flow.data(), flow.size(), opt.fp32),
                                           tensorOf("mask", {1, 4, g.padH, g.padW}, mask.data(), mask.size(), opt.fp32)};
    const auto packed = c.packed();
    in.push_back(tensorOf("colour", {8}, packed.data(), 8, true));
    std::vector<detail::GraphTensor> out;
    if (!s->run(in, &out, err)) return false;
    std::vector<float> refRgb(plane * 3);
    vfgEmaMergeRef(rgb[0].data(), rgb[1].data(), flow.data(), mask.data(), g, refRgb.data());
    std::vector<uint16_t> ref[3];
    OutFrame of;
    for (int p = 0; p < 3; ++p) {
        const int pw = (yuv && p) ? width / 2 : width, ph = (yuv && p) ? height / 2 : height;
        ref[p].resize(size_t(pw) * ph);
        of.plane[p] = ref[p].data();
        of.stride[p] = pw;
    }
    detail::rgbToPlanes(refRgb.data(), yuv ? PlaneFormat::Yuv420 : PlaneFormat::Rgb, c, width, height, of);
    if (out.size() != 3) { if (err) *err = "merge: " + std::to_string(out.size()) + " outputs"; return false; }
    *db = 200;
    for (int p = 0; p < 3; ++p) {
        const int pw = (yuv && p) ? width / 2 : width, ph = (yuv && p) ? height / 2 : height;
        std::vector<uint16_t> got(ref[p].size());
        if (!planeOut(out[size_t(p)], got.data(), pw, pw, ph)) { if (err) *err = "merge: output " + out[size_t(p)].name + " has the wrong size"; return false; }
        double se = 0;
        for (size_t i = 0; i < ref[p].size(); ++i) {
            const uint16_t v = got[i];
            const double d = (double(v) - ref[p][i]) / c.maxValue;
            se += d * d;
        }
        const double mse = se / double(ref[p].size());
        *db = std::min(*db, mse < 1e-20 ? 200.0 : 10.0 * std::log10(1.0 / mse));
    }
    return true;
}

// --- the interpolator (tiers vfg540 / vfg448 / vfg384) -------------------------------------------------------------------
// pack (planes -> RGB frames + network input) and the backbone once per pair; the flow head and merge per t. Every EP
// gets the graph variant it can run (the EP -> variant table below; PMML_VFG_VARIANT=tanh-gelu,gather-warp,fp32 or
// "default" overrides it). Intermediates go through host memory in this first version.
VfgEmaBuildOptions vfgEmaVariantFor(const Backend& b) {
    VfgEmaBuildOptions v;
    const std::string ep = b.ep;
    // no com.microsoft domain (FastGelu): TensorRT-RTX, OpenVINO, CoreML, QNN; MIGraphX also lacks GridSample
    if (ep == "trt-rtx" || ep == "openvino" || ep == "coreml" || ep.rfind("qnn", 0) == 0 || ep == "migraphx") v.tanhGelu = true;
    // DirectML (ORT 1.24.4 as pinned and 1.20.1, DML 1.15.4): the flow head with GridSample warps does not compile on the RTX 5090
    // (DmlGraphFusionHelper 80070057); with gather warps it builds and passes the correctness gate on NVIDIA and AMD (P704)
    if (ep == "migraphx" || ep == "dml") v.gatherWarp = true;
    // 16-bit plane codes as float: every EP but the CPU and DirectML (TensorRT-RTX rejects a graph with UINT16 inputs whole)
    if (ep != "cpu" && ep != "dml") v.floatPlanes = true;
    // WebGPU: padded conv channels by default; vfgEmaVariantMeasured decides it by vfgEmaConvCheck on the machine.
    // Measured so far (12-03, WebGPU EP 0.5.0, one adapter: RTX 5090 on D3D12/Dawn): the flow head's first conv
    // (135 input channels) gave wrong sums unpadded; padding every conv with more than 4 input channels fixed the head.
    // In isolation (vfgEmaConvCheck, 12-04) only the 135-channel conv is wrong there (relative rms 1.38); 95 and 7 input
    // channels are right unpadded. Metal and Vulkan adapters and other EP versions are unmeasured.
    if (ep == "webgpu") v.padChannels = true;
    const char* env = std::getenv("PMML_VFG_VARIANT");
    if (env && *env) {
        const bool probe = v.headProbe;
        v = vfgEmaVariantParse(env);
        v.headProbe = probe;
    }
    return v;
}

std::string vfgEmaVariantName(const VfgEmaBuildOptions& v) {
    std::string s;
    auto add = [&](bool on, const char* n) { if (on) s += (s.empty() ? "" : ",") + std::string(n); };
    add(v.tanhGelu, "tanh-gelu");
    add(v.gatherWarp, "gather-warp");
    add(v.fp32, "fp32");
    add(v.floatPlanes, "float-planes");
    add(v.padChannels, "pad-channels");
    add(v.headProbe, "head-probe");
    return s.empty() ? "default" : s;
}

VfgEmaBuildOptions vfgEmaVariantParse(const std::string& s) {
    VfgEmaBuildOptions v;
    v.tanhGelu = s.find("tanh-gelu") != std::string::npos;
    v.gatherWarp = s.find("gather-warp") != std::string::npos;
    v.fp32 = s.find("fp32") != std::string::npos;
    v.floatPlanes = s.find("float-planes") != std::string::npos;
    v.padChannels = s.find("pad-channels") != std::string::npos;
    v.headProbe = s.find("head-probe") != std::string::npos;
    return v;
}

bool vfgEmaConvCheck(const std::string& runtimeDir, const Backend& b, bool padChannels, double* worstRel, std::string* perCount, std::string* err) {
    static const std::vector<int64_t> cins = {135, 95, 7};
    const int64_t cout = 128, H = 24, W = 40;
    uint32_t seed = 12345u;
    auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return float(seed >> 8) / float(1u << 24) * 2.f - 1.f; };   // -1 .. 1
    std::vector<std::vector<uint16_t>> wts, biases;
    std::vector<std::vector<float>> xs;
    std::vector<detail::GraphTensor> in;
    for (size_t i = 0; i < cins.size(); ++i) {
        const int64_t cin = cins[i];
        const float ws = 1.f / std::sqrt(float(cin * 9));
        std::vector<uint16_t> w(static_cast<size_t>(cout * cin * 9)), bias(static_cast<size_t>(cout));
        for (auto& x : w) x = toHalf(rnd() * ws);
        for (auto& x : bias) x = toHalf(rnd() * 0.1f);
        std::vector<float> x(size_t(cin * H * W));
        for (auto& v : x) v = fromHalf(toHalf(rnd()));
        in.push_back(tensorOf("x" + std::to_string(i), {1, cin, H, W}, x.data(), x.size(), false));
        wts.push_back(std::move(w)); biases.push_back(std::move(bias)); xs.push_back(std::move(x));
    }
    vd::FgxBuildOptions bo;
    bo.padChannels = padChannels;
    std::vector<uint8_t> bytes;
    if (!vd::buildFgxConvProbeOnnx(bo, cins, cout, H, W, wts, biases, bytes)) { if (err) *err = "conv probe: bad sizes"; return false; }
    auto s = detail::createOrtGraph(runtimeDir, b, bytes, {}, err, true);
    if (!s) return false;
    std::vector<detail::GraphTensor> out;
    if (!s->run(in, &out, err)) return false;
    if (out.size() != cins.size()) { if (err) *err = "conv probe: " + std::to_string(out.size()) + " outputs"; return false; }
    *worstRel = 0;
    std::ostringstream d;
    for (size_t i = 0; i < cins.size(); ++i) {
        const int64_t cin = cins[i];
        std::vector<float> y;
        toFloats(out[i], &y);
        if (y.size() != size_t(cout * H * W)) { if (err) *err = "conv probe: wrong output size"; return false; }
        double se = 0, sr = 0;
        for (int64_t o = 0; o < cout; ++o)
            for (int64_t yy = 0; yy < H; ++yy)
                for (int64_t xx = 0; xx < W; ++xx) {
                    double acc = fromHalf(biases[i][size_t(o)]);
                    for (int64_t c = 0; c < cin; ++c)
                        for (int64_t ky = 0; ky < 3; ++ky) {
                            const int64_t sy = yy + ky - 1;
                            if (sy < 0 || sy >= H) continue;
                            for (int64_t kx = 0; kx < 3; ++kx) {
                                const int64_t sx = xx + kx - 1;
                                if (sx < 0 || sx >= W) continue;
                                acc += double(fromHalf(wts[i][size_t(((o * cin + c) * 3 + ky) * 3 + kx)])) * xs[i][size_t((c * H + sy) * W + sx)];
                            }
                        }
                    const double dlt = double(y[size_t((o * H + yy) * W + xx)]) - acc;
                    se += dlt * dlt;
                    sr += acc * acc;
                }
        const double rel = std::sqrt(se / std::max(sr, 1e-30));
        const double r = std::isfinite(rel) ? rel : 1e30;
        d << (i ? ", " : "") << "Cin " << cin << " " << r;
        *worstRel = std::max(*worstRel, r);
    }
    if (perCount) *perCount = d.str();
    return true;
}

VfgEmaBuildOptions vfgEmaVariantMeasured(const std::string& runtimeDir, const Backend& b, std::string* note) {
    VfgEmaBuildOptions v = vfgEmaVariantFor(b);
    const char* env = std::getenv("PMML_VFG_VARIANT");
    if (env && *env) { if (note) *note = "variant from PMML_VFG_VARIANT"; return v; }
    if (b.ep != "webgpu") { if (note) note->clear(); return v; }
    static std::mutex m;
    static std::map<std::string, std::pair<bool, std::string>> memo;   // runtime + backend -> padChannels, note
    const std::string key = runtimeDir + "|" + b.key();
    std::lock_guard<std::mutex> lk(m);
    auto it = memo.find(key);
    if (it == memo.end()) {
        double plain = 0, padded = 0;
        std::string dPlain, dPadded, e1, e2;
        const bool okPlain = vfgEmaConvCheck(runtimeDir, b, false, &plain, &dPlain, &e1);
        const bool goodPlain = okPlain && plain <= kVfgConvLimit;
        std::ostringstream n;
        n << "Conv check: unpadded " << (okPlain ? dPlain : "failed (" + e1 + ")");
        bool pad = false;
        if (!goodPlain) {
            const bool okPad = vfgEmaConvCheck(runtimeDir, b, true, &padded, &dPadded, &e2);
            n << "; padded " << (okPad ? dPadded : "failed (" + e2 + ")");
            pad = true;   // wrong unpadded: padded (if that is wrong too, the correctness gate rejects the candidate)
        }
        n << " (limit " << kVfgConvLimit << ") -> " << (pad ? "padded conv channels" : "no padding");
        it = memo.emplace(key, std::make_pair(pad, n.str())).first;
    }
    v.padChannels = it->second.first;
    if (note) *note = it->second.second;
    return v;
}

VfgEmaTestPerturbFn vfgEmaTestPerturb = nullptr;
VfgEmaTestPerturbStats vfgEmaTestPerturbStats;

namespace { int vfgTarget(const std::string& tier); }

void vfgEmaFlowSplit(const std::vector<float>& flow, const std::vector<float>& ref, int channels, double* bias, double* noise) {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    *bias = *noise = nan;
    if (channels <= 0 || channels % 2 || flow.size() != ref.size() || flow.empty() || flow.size() % size_t(channels)) return;
    const size_t plane = flow.size() / size_t(channels);
    double sum[2] = { 0, 0 }, sq[2] = { 0, 0 }, worst = 0;
    for (int c = 0; c < channels; ++c) {
        double cs = 0;   // this channel's sum: warp c / 2, axis c & 1
        for (size_t i = 0; i < plane; ++i) {
            const size_t k = size_t(c) * plane + i;
            const double d = double(flow[k]) - ref[k];   // NaN / inf stay NaN / inf
            cs += d;
            sq[c & 1] += d * d;
        }
        sum[c & 1] += cs;
        const double m = std::fabs(cs / double(plane));
        if (!std::isfinite(m)) return;
        worst = std::max(worst, m);
    }
    const double n = double(plane) * (channels / 2);
    const double mx = sum[0] / n, my = sum[1] / n;
    if (!std::isfinite(mx) || !std::isfinite(my) || !std::isfinite(sq[0]) || !std::isfinite(sq[1])) return;
    // per warp and axis: opposite shifts in two warps must not cancel (P722)
    *bias = worst;
    // rms about each axis' mean: E[d^2] - mean^2 per axis, averaged over the two axes
    *noise = std::sqrt(std::max(0.0, (sq[0] / n - mx * mx + sq[1] / n - my * my) / 2));
}

double vfgEmaFullResPerNetPx(int width, int height, const std::string& tier) {
    const int target = vfgTarget(tier);
    if (!target || width <= 0 || height <= 0) return 0;
    const auto g = vfgEmaGeometry(width, height, target);
    if (g.flowW <= 0 || g.flowH <= 0) return 0;
    return std::max(1.0, std::max(double(width) / g.flowW, double(height) / g.flowH));
}

bool vfgEmaGateFlowOk(double bias, double noise, double fullResPerNetPx) {
    return fullResPerNetPx > 0 && bias * fullResPerNetPx <= kVfgGateFlowBiasFullPx && noise <= kVfgGateFlowNoise;   // false for NaN
}

VfgEmaGateResult vfgEmaCorrectnessGate(const VfgEmaWeights& w, const std::string& runtimeDir, const Backend& b, const VfgEmaBuildOptions& opt) {
    VfgEmaGateResult r;
    const int pw = 320, ph = 192;
    std::vector<float> imgs(size_t(2) * 3 * ph * pw);
    for (int f = 0; f < 2; ++f)
        for (int c = 0; c < 3; ++c)
            for (int y = 0; y < ph; ++y)
                for (int x = 0; x < pw; ++x) {
                    const int sx = x - f * 12, sy = y - f * 5;
                    imgs[((size_t(f) * 3 + c) * ph + y) * pw + x] =
                        0.25f + 0.2f * std::sin(sx / 9.0f + c) * std::cos(sy / 11.0f) + ((((sx >> 5) + (sy >> 5)) & 1) ? 0.3f : 0.f);
                }
    std::string err;
    auto runOne = [&](const Backend& be, const VfgEmaBuildOptions& v, std::vector<float>* flow, std::vector<float>* mask) {
        auto fr = VfgEmaFlowRunner::create(w, v, runtimeDir, be, pw, ph, &err);
        return fr && fr->setPair(imgs.data(), &err) && fr->flow(0.5f, flow, mask, &err);
    };
    VfgEmaBuildOptions netOpt = opt;
    netOpt.headProbe = false;
    std::vector<float> flow, mask, rf, rm;
    if (!runOne(b, netOpt, &flow, &mask)) { r.reason = "the network did not run on " + b.key() + ": " + err; return r; }
    Backend cpu = b;
    cpu.ep = "cpu";
    cpu.device = 0;
    if (!runOne(cpu, VfgEmaBuildOptions{}, &rf, &rm)) { r.reason = "the CPU EP reference did not run: " + err; return r; }
    auto rms = [](const std::vector<float>& p, const std::vector<float>& q) {
        if (p.size() != q.size() || p.empty()) return std::numeric_limits<double>::quiet_NaN();
        double se = 0;
        for (size_t i = 0; i < p.size(); ++i) { const double d = double(p[i]) - q[i]; se += d * d; }   // NaN / inf stay NaN / inf
        return std::sqrt(se / double(p.size()));
    };
    r.flowRms = rms(flow, rf);
    vfgEmaFlowSplit(flow, rf, 8, &r.flowBias, &r.flowNoise);
    r.maskRms = rms(mask, rm);
    // the bias at 1 full-res px per net px here (no source size); the probe checks it at the real scale
    const bool netOk = vfgEmaGateFlowOk(r.flowBias, r.flowNoise, 1.0) && r.maskRms <= kVfgGateMaskRms;   // false for NaN
    std::string ioErr;
    const bool packRan = vfgEmaPackCheck(runtimeDir, b, opt, 320, 180, 180, true, &r.framesDb, &r.imgsDb, &ioErr);
    std::string mergeErr;
    const bool mergeRan = vfgEmaMergeCheck(runtimeDir, b, opt, 320, 180, 180, true, &r.mergeDb, &mergeErr);
    const bool ioOk = packRan && mergeRan && r.framesDb >= kVfgGateIoDb && r.imgsDb >= kVfgGateIoDb && r.mergeDb >= kVfgGateIoDb;
    std::ostringstream s;
    s.precision(4);
    s << "gate vs the CPU EP: flow rms " << r.flowRms << " px, bias " << r.flowBias << " px (limit " << kVfgGateFlowBiasFullPx << " full-res px), noise "
      << r.flowNoise << " px (limit " << kVfgGateFlowNoise << "), mask rms " << r.maskRms << " (limit " << kVfgGateMaskRms
      << "); pack " << r.framesDb << " / " << r.imgsDb << " dB, merge " << r.mergeDb << " dB (limit " << kVfgGateIoDb << ")";
    r.summary = s.str();
    if (!netOk) r.reason = "the network's output differs from the CPU EP's (" + r.summary + ")";
    else if (!packRan) r.reason = "the pack graph did not run: " + ioErr;
    else if (!mergeRan) r.reason = "the merge graph did not run: " + mergeErr;
    else if (!ioOk) r.reason = "the pack / merge graphs differ from their references (" + r.summary + ")";
    r.pass = r.reason.empty();
    return r;
}

namespace {

int vfgTarget(const std::string& tier) {
    if (tier == "vfg540") return 540;
    if (tier == "vfg448") return 448;
    if (tier == "vfg384") return 384;
    return 0;
}

class VfgEmaInterpolator final : public Interpolator {
public:
    bool init(const Options& o, std::string* err) {
        o_ = o;
        const int target = vfgTarget(o.tier);
        if (!target) { if (err) *err = "VFG-EMA: unknown tier " + o.tier + " (vfg540, vfg448, vfg384)"; return false; }
        std::string tried;
        const std::string weights = o.vfgWeights.empty() ? vfgEmaFindWeights(o.runtimeDir, &tried) : o.vfgWeights;
        if (weights.empty()) { if (err) *err = "VFG-EMA: no weights (Options.vfgWeights; looked at " + tried + ")"; return false; }
        const double t0 = detail::nowMs();
        auto w = vfgEmaLoadWeights(weights, err);
        if (!w) return false;
        g_ = vfgEmaGeometry(o.width, o.height, target);
        yuv_ = o.format == PlaneFormat::Yuv420;
        std::string variantNote;
        const char* env = std::getenv("PMML_VFG_VARIANT");
        if (!o.vfgVariant.empty() && !(env && *env)) {
            opt_ = vfgEmaVariantParse(o.vfgVariant);
            variantNote = "variant " + o.vfgVariant + " (passed the correctness gate in the probe)";
        } else opt_ = vfgEmaVariantMeasured(o.runtimeDir, o.backend, &variantNote);
        colour_ = o.colour.packed();
        std::vector<uint8_t> bytes;
        auto make = [&](std::unique_ptr<detail::GraphSession>* s) {
            *s = detail::createOrtGraph(o.runtimeDir, o.backend, bytes, o.cacheDir, err, true);
            return *s != nullptr;
        };
        if (!vfgEmaBuildPack(o.width, o.height, target, yuv_, opt_, &bytes, err) || !make(&pack_)) return false;
        if (!vfgEmaBuild(*w, "backbone", g_.padW, g_.padH, opt_, &bytes, err) || !make(&backbone_)) return false;
        if (!vfgEmaBuild(*w, "flowhead", g_.padW, g_.padH, opt_, &bytes, err) || !make(&head_)) return false;
        if (!vfgEmaBuildMerge(o.width, o.height, target, yuv_, opt_, &bytes, err) || !make(&merge_)) return false;
        std::ostringstream d;
        d << "pmml VFG-EMA " << o.tier << " (flow " << g_.flowW << "x" << g_.flowH << ", padded " << g_.padW << "x" << g_.padH << ") for " << o.width << "x"
          << o.height << (opt_.fp32 ? ", fp32" : ", fp16") << (opt_.tanhGelu ? ", tanh GELU" : "") << (opt_.gatherWarp ? ", gather warp" : "") << (opt_.padChannels ? ", padded conv channels" : "") << " on "
          << pack_->describe() << ", intermediates in host memory, sessions in " << int(detail::nowMs() - t0) << " ms" << (variantNote.empty() ? "" : "; " + variantNote);
        describe_ = d.str();
        return true;
    }

    bool setPair(const Frame& a, const Frame& b, int phases, std::string* err) override {
        (void)phases;   // the backbone runs once per pair; the head per t (the network has no flow-once form)
        static const char* rgbN[3] = {"r", "g", "b"};
        static const char* yuvN[3] = {"y", "u", "v"};
        std::vector<detail::GraphTensor> in;
        for (int f = 0; f < 2; ++f) {
            const Frame& fr = f ? b : a;
            for (int p = 0; p < 3; ++p) {
                const int pw = (yuv_ && p) ? o_.width / 2 : o_.width, ph = (yuv_ && p) ? o_.height / 2 : o_.height;
                in.push_back(planeTensor(std::string(f ? "b_" : "a_") + (yuv_ ? yuvN[p] : rgbN[p]), fr.plane[p], fr.stride[p], pw, ph, opt_.floatPlanes));
            }
        }
        in.push_back(tensorOf("colour", {8}, colour_.data(), 8, true));
        const double t0 = detail::nowMs();
        std::vector<detail::GraphTensor> out;
        if (!pack_->run(in, &out, err)) return false;
        frames_.clear();
        imgs_ = {};
        for (auto& t : out) {
            if (t.name == "imgs_pad") imgs_ = std::move(t);
            else frames_.push_back(std::move(t));   // frame_a, frame_b
        }
        if (frames_.size() != 2 || imgs_.data.empty()) { if (err) *err = "VFG-EMA pack: missing outputs"; return false; }
        if (!backbone_->run({imgs_}, &feats_, err)) return false;
        stats_.packMs = detail::nowMs() - t0;
        return true;
    }

    bool render(float t, const OutFrame& out, std::string* err) override {
        std::vector<detail::GraphTensor> in = {imgs_, tensorOf("timestep", {1, 1, 1, 1}, &t, 1, opt_.fp32)};
        for (const auto& f : feats_) in.push_back(f);
        std::vector<detail::GraphTensor> fm;
        double t0 = detail::nowMs();
        if (!head_->run(in, &fm, err)) return false;
        stats_.netMs = detail::nowMs() - t0;
        ++stats_.networkRuns;
        if (vfgEmaTestPerturb) testPerturb(&fm);   // test only (pmml_cli); null in the players
        std::vector<detail::GraphTensor> mi = {frames_[0], frames_[1]};
        for (auto& x : fm) mi.push_back(std::move(x));   // flow, mask
        mi.push_back(tensorOf("colour", {8}, colour_.data(), 8, true));
        std::vector<detail::GraphTensor> planes;
        t0 = detail::nowMs();
        if (!merge_->run(mi, &planes, err)) return false;
        stats_.synthMs = detail::nowMs() - t0;
        ++stats_.synthRuns;
        if (planes.size() != 3) { if (err) *err = "VFG-EMA merge: missing outputs"; return false; }
        for (int p = 0; p < 3; ++p) {
            const int pw = (yuv_ && p) ? o_.width / 2 : o_.width, ph = (yuv_ && p) ? o_.height / 2 : o_.height;
            if (!planeOut(planes[size_t(p)], out.plane[p], out.stride[p], pw, ph)) { if (err) *err = "VFG-EMA merge: wrong plane size"; return false; }
        }
        return true;
    }

    // packMs: pack + backbone (once per pair); netMs: the flow head; synthMs: the merge (both per t)
    Stats stats() const override {
        Stats s = stats_;
        s.netW = g_.flowW; s.netH = g_.flowH; s.padW = g_.padW; s.padH = g_.padH;
        return s;
    }
    std::string describe() const override { return describe_; }

private:
    // vfgEmaTestPerturb on the head's flow / mask, written back in their own type; the realized change into vfgEmaTestPerturbStats
    static void testPerturb(std::vector<detail::GraphTensor>* fm) {
        detail::GraphTensor *ft = nullptr, *mt = nullptr;
        for (auto& x : *fm) {
            if (x.name == "flow") ft = &x;
            else if (x.name == "mask") mt = &x;
        }
        if (!ft || !mt) return;
        std::vector<float> f0, m0, f, m;
        toFloats(*ft, &f0);
        toFloats(*mt, &m0);
        f = f0;
        m = m0;
        vfgEmaTestPerturb(&f, &m);
        if (f.size() != f0.size() || m.size() != m0.size()) return;
        auto put = [](const std::vector<float>& v, detail::GraphTensor* t) {
            if (t->type == 1) { std::memcpy(t->data.data(), v.data(), v.size() * 4); return; }
            for (size_t i = 0; i < v.size(); ++i) { const uint16_t h = toHalf(v[i]); std::memcpy(&t->data[i * 2], &h, 2); }
        };
        put(f, ft);
        put(m, mt);
        toFloats(*ft, &f);
        toFloats(*mt, &m);
        auto& s = vfgEmaTestPerturbStats;
        for (size_t i = 0; i < f.size(); ++i) { const double d = double(f[i]) - f0[i]; s.flowSq += d * d; s.flowSum += d; }
        for (size_t i = 0; i < m.size(); ++i) { const double d = double(m[i]) - m0[i]; s.maskSq += d * d; s.maskSum += d; }
        s.flowN += f.size();
        s.maskN += m.size();
        ++s.calls;
    }

    Options o_;
    VfgEmaGeometry g_;
    VfgEmaBuildOptions opt_;
    bool yuv_ = true;
    std::array<float, 8> colour_{};
    std::unique_ptr<detail::GraphSession> pack_, backbone_, head_, merge_;
    detail::GraphTensor imgs_;
    std::vector<detail::GraphTensor> frames_, feats_;
    Stats stats_;
    std::string describe_;
};

}  // namespace

namespace detail {
std::unique_ptr<Interpolator> createVfgEma(const Options& o, std::string* err) {
    auto p = std::make_unique<VfgEmaInterpolator>();
    if (!p->init(o, err)) return nullptr;
    return p;
}
}  // namespace detail

// SHA-256 (FIPS 180-4)
std::string sha256Hex(const void* data, size_t bytes) {
    static const uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
        0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
        0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
        0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
        0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
        0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    auto rotr = [](uint32_t x, int n) { return (x >> n) | (x << (32 - n)); };
    auto block = [&](const uint8_t* p) {
        uint32_t m[64];
        for (int i = 0; i < 16; ++i) m[i] = uint32_t(p[4 * i]) << 24 | uint32_t(p[4 * i + 1]) << 16 | uint32_t(p[4 * i + 2]) << 8 | p[4 * i + 3];
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = rotr(m[i - 15], 7) ^ rotr(m[i - 15], 18) ^ (m[i - 15] >> 3);
            const uint32_t s1 = rotr(m[i - 2], 17) ^ rotr(m[i - 2], 19) ^ (m[i - 2] >> 10);
            m[i] = m[i - 16] + s0 + m[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + m[i];
            const uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    };
    const auto* p = static_cast<const uint8_t*>(data);
    size_t n = bytes;
    for (; n >= 64; n -= 64, p += 64) block(p);
    uint8_t tail[128] = {};
    std::memcpy(tail, p, n);
    tail[n] = 0x80;
    const size_t len = n < 56 ? 64 : 128;
    const uint64_t bits = uint64_t(bytes) * 8;
    for (int i = 0; i < 8; ++i) tail[len - 1 - i] = uint8_t(bits >> (8 * i));
    block(tail);
    if (len == 128) block(tail + 64);
    static const char* hex = "0123456789abcdef";
    std::string s;
    for (uint32_t v : h)
        for (int i = 28; i >= 0; i -= 4) s += hex[(v >> i) & 15];
    return s;
}

}  // namespace pmml
