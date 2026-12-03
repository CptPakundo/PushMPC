// SPDX-License-Identifier: GPL-3.0-or-later
// VFG-EMA (see include/pmml/vfg_ema.h): the weight table, the graph builders, SHA-256 for golden graph checks.
#include "pmml/vfg_ema.h"

#include "VfgEma32OnnxBuilder.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <unordered_map>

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
    if (padW < 32 || padH < 32 || padW % 32 || padH % 32) { if (err) *err = "VFG-EMA: the padded size must be a multiple of 32"; return false; }
    std::string e;
    bool ok = false;
    if (graph == "backbone") ok = vd::buildFgxEma32BackboneOnnx(w.t, uint32_t(padH), uint32_t(padW), *out, e);
    else if (graph == "flowhead") ok = vd::buildFgxEma32FlowHeadOnnx(w.t, uint32_t(padH), uint32_t(padW), *out, e);
    else e = "VFG-EMA: no graph " + graph;
    if (!ok && err) *err = e;
    return ok;
}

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
