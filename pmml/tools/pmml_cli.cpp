// SPDX-License-Identifier: GPL-3.0-or-later
// pmml_cli: pmml's command line.
//   list   [--runtime DIR] [--flavor F] [--json]                          devices of one ONNX Runtime flavor (+ ncnn)
//   run    --clip in.y4m [--frames N] [--mult 2|4] [--flow-once] ...     held-out frames of a clip: PSNR-Y per t /
//          flow once against the truth, blend and repeat; --dump DIR writes the output planes, --compare DIR checks
//          them against reference.py's dump (min PSNR per plane, --min-db)
//   probe  --size WxH [--pairs N] [--flow-once] ...                     one candidate on synthetic frames: medians (JSON)
//   auto   --size WxH --fps F --mult M [--cache DIR]                     every flavor x EP x tier in its own process,
//          the choice, the cache
//   vfg-graphs --weights LIB --size WxH [--target 540] [--out DIR] [--layout F]   VFG-EMA graphs for a size: SHA-256
//          (+ files; --layout: the table's names and shapes)
//   vfg-flow --weights LIB [--variant V] [--ref-backend B --ref-variant V]   VFG-EMA on a synthetic pair: flow, timings, parity
//   vfg-gelu [--backend B] [--tanh-only]                                   the GELU node on a backend vs the formula
//   vfg-weights --extract LIB [--out F]                                    the weight table alone (cache) + its SHA-256
//   vfg-conv [--backend B]                                               FP16 Conv, input channels not a multiple of 4, vs a reference
//   methods --ids core/anime.artcnn,... [--runtime DIR] [--graphs DIR] [--backend B]   the self-test of the anime upscalers: every model of each method whose files are here is opened and
//          enlarges a small picture; one line of JSON, a word a method (logic/update/trial.h). The component engine tries a newer version of their files with it (app/components/main.cpp)
//   vfg-io [--backend B] [--size WxH] [--target N] [--rgb]                 the pack / merge graphs vs CPU references
// Common: --runtime DIR --models DIR --graphs DIR --backend ort:core:cpu:0 (or cpu, dml, trt-rtx, openvino, qnn,
//         qnn-gpu, coreml, migraphx, ncnn) --tier fast|balanced|quality --motion H --fp16 --host-intermediates
#include "pmml/autobench.h"
#include "pmml/pmml.h"
#include "pmml/upscale.h"
#include "pmml/vfg_ema.h"
#include "y4m.h"
#include "../../logic/update/trial.h"   // the self-test's words
#include "../../base/utf8.h"   // the command line and every file it names as UTF-8 text, as pmml reads them (D26)

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#define pclose _pclose
#endif

namespace {

struct Args {
    std::map<std::string, std::string> kv;
    std::vector<std::string> flags;
    bool has(const std::string& k) const { return kv.count(k) || std::find(flags.begin(), flags.end(), k) != flags.end(); }
    std::string get(const std::string& k, const std::string& d = {}) const { auto it = kv.find(k); return it == kv.end() ? d : it->second; }
};

double psnr(const uint16_t* a, const uint16_t* b, size_t n, double peak) {
    double se = 0;
    for (size_t i = 0; i < n; ++i) { const double d = double(a[i]) - double(b[i]); se += d * d; }
    const double mse = se / double(n);
    return mse < 1e-10 ? 99.0 : 10.0 * std::log10(peak * peak / mse);
}

// TEST ONLY: run --vfg-fbx X --vfg-fby Y (flow bias, network px, added to every warp's x / y), --vfg-fnoise S (iid Gaussian flow
// noise rms), --vfg-mbias c0,c1,c2,c3 (mask logit bias per channel; softmax ignores a uniform one), --vfg-mnoise S, --vfg-seed N:
// changes VFG-EMA's flow / mask before the merge (pmml::vfgEmaTestPerturb) to measure what the correctness gate's limits allow
struct Perturb {
    double fbx = 0, fby = 0, fnoise = 0, mnoise = 0, mbias[4] = {0, 0, 0, 0};
    uint64_t seed = 1, calls = 0;
} g_perturb;
double perturbGauss(uint64_t* s) {   // splitmix64 + Box-Muller: the same numbers on every platform
    auto next = [&]() { uint64_t z = (*s += 0x9E3779B97F4A7C15ull); z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull; z = (z ^ (z >> 27)) * 0x94D049BB133111EBull; return z ^ (z >> 31); };
    const double u1 = (double(next() >> 11) + 1.0) / 9007199254740993.0, u2 = double(next() >> 11) / 9007199254740992.0;
    return std::sqrt(-2.0 * std::log(u1)) * std::cos(6.283185307179586 * u2);
}
void perturbApply(std::vector<float>* flow, std::vector<float>* mask) {
    const Perturb& p = g_perturb;
    uint64_t s = p.seed * 0x100000001B3ull + (++g_perturb.calls);
    const size_t fp = flow->size() / 8, mp = mask->size() / 4;
    for (size_t i = 0; i < flow->size(); ++i)
        (*flow)[i] += float(((i / fp) % 2 == 0 ? p.fbx : p.fby) + (p.fnoise > 0 ? p.fnoise * perturbGauss(&s) : 0.0));
    for (size_t i = 0; i < mask->size(); ++i) (*mask)[i] += float(p.mbias[std::min<size_t>(i / mp, 3)] + (p.mnoise > 0 ? p.mnoise * perturbGauss(&s) : 0.0));
}
bool perturbSetup(const Args& a) {
    const char* keys[] = {"--vfg-fbx", "--vfg-fby", "--vfg-fnoise", "--vfg-mbias", "--vfg-mnoise"};
    if (std::none_of(std::begin(keys), std::end(keys), [&](const char* k) { return a.has(k); })) return false;
    g_perturb.fbx = std::atof(a.get("--vfg-fbx", "0").c_str());
    g_perturb.fby = std::atof(a.get("--vfg-fby", "0").c_str());
    g_perturb.fnoise = std::atof(a.get("--vfg-fnoise", "0").c_str());
    g_perturb.mnoise = std::atof(a.get("--vfg-mnoise", "0").c_str());
    g_perturb.seed = std::strtoull(a.get("--vfg-seed", "1").c_str(), nullptr, 10);
    std::stringstream mb(a.get("--vfg-mbias", "0,0,0,0"));
    std::string c;
    for (int i = 0; i < 4 && std::getline(mb, c, ','); ++i) g_perturb.mbias[i] = std::atof(c.c_str());
    pmml::vfgEmaTestPerturb = perturbApply;
    return true;
}
void perturbReport() {
    const auto& s = pmml::vfgEmaTestPerturbStats;
    const auto& p = g_perturb;
    auto rms = [](double sq, size_t n) { return n ? std::sqrt(sq / double(n)) : 0.0; };
    std::printf("PMML_PERTURB {\"fbx\": %g, \"fby\": %g, \"fnoise\": %g, \"mbias\": [%g, %g, %g, %g], \"mnoise\": %g, \"seed\": %llu, \"calls\": %d, "
                "\"flow_rms\": %.6f, \"flow_mean\": %.6f, \"mask_rms\": %.6f, \"mask_mean\": %.6f}\n",
                p.fbx, p.fby, p.fnoise, p.mbias[0], p.mbias[1], p.mbias[2], p.mbias[3], p.mnoise, (unsigned long long)p.seed, s.calls,
                rms(s.flowSq, s.flowN), s.flowN ? s.flowSum / double(s.flowN) : 0.0, rms(s.maskSq, s.maskN), s.maskN ? s.maskSum / double(s.maskN) : 0.0);
}

std::string exePath(const char* argv0) {
#ifdef _WIN32
    wchar_t buf[MAX_PATH * 2];
    const DWORD n = GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf)));
    return n ? pm::stored::Bytes({buf, n}) : argv0;
#else
    return argv0;
#endif
}

std::vector<std::string> flavors(const std::string& runtimeDir) {
    std::vector<std::string> v;
    for (const char* f : {"core", "directml", "migraphx"}) {
        std::error_code ec;
        if (std::filesystem::exists(pm::stored::Path(runtimeDir + "/ort/" + f), ec)) v.push_back(f);
    }
    return v;
}

pmml::Options options(const Args& a, std::string* err) {
    pmml::Options o;
    o.runtimeDir = a.get("--runtime", "runtime");
    o.modelsDir = a.get("--models", o.runtimeDir + "/models");
    o.graphsDir = a.get("--graphs", o.runtimeDir + "/graphs");
    o.cacheDir = a.get("--cache", "");
    o.ncnnModelsDir = a.get("--ncnn-models", "");
    if (!pmml::Backend::parse(a.get("--backend", "cpu"), &o.backend)) *err = "bad --backend " + a.get("--backend");
    o.tier = a.get("--tier", "balanced");
    o.motionHeight = std::atoi(a.get("--motion", "0").c_str());
    o.fp16 = a.has("--fp16");
    o.hostIntermediates = a.has("--host-intermediates");
    o.syncTiming = a.has("--sync-timing");
    o.vfgWeights = a.get("--vfg-weights", "");
    return o;
}

// a moving textured pattern (for probes: content does not change the cost)
void synthetic(int w, int h, int shift, std::vector<uint16_t>* y, std::vector<uint16_t>* u, std::vector<uint16_t>* v) {
    y->resize(size_t(w) * h); u->assign(size_t(w / 2) * (h / 2), 128); v->assign(size_t(w / 2) * (h / 2), 128);
    for (int r = 0; r < h; ++r)
        for (int c = 0; c < w; ++c) {
            const int x = c - shift;
            (*y)[size_t(r) * w + c] = uint16_t(40 + ((x * 7 + r * 3) & 127) + (((x >> 4) + (r >> 4)) & 1) * 60);
        }
}

int cmdList(const Args& a) {
    std::string log;
    const std::string rt = a.get("--runtime", "runtime");
    if (a.has("--flavor")) {
#ifdef _WIN32
        _putenv_s("PMML_FLAVOR", a.get("--flavor").c_str());
#else
        setenv("PMML_FLAVOR", a.get("--flavor").c_str(), 1);
#endif
    }
    auto devs = pmml::listDevices(rt, &log);
    std::fputs(log.c_str(), stderr);
    for (const auto& d : devs) {
        if (a.has("--json"))
            std::printf("PMML_DEVICE {\"backend\": \"%s\", \"name\": \"%s\", \"type\": \"%s\", \"vendorId\": %u, \"deviceId\": %u, \"driver\": \"%s\", \"note\": \"%s\"}\n",
                        d.backend.key().c_str(), d.name.c_str(), d.type.c_str(), d.vendorId, d.deviceId, d.driver.c_str(), d.note.c_str());
        else
            std::printf("%-28s %-4s %-40s ven %04x dev %04x driver %s %s\n", d.backend.key().c_str(), d.type.c_str(), d.name.c_str(), d.vendorId, d.deviceId, d.driver.c_str(), d.note.c_str());
    }
    return devs.empty() ? 1 : 0;
}

int cmdRun(const Args& a) {
    std::string err;
    pmml::Options o = options(a, &err);
    if (!err.empty()) { std::fprintf(stderr, "%s\n", err.c_str()); return 2; }
    Y4m clip;
    if (!clip.read(a.get("--clip"), std::atoi(a.get("--frames", "9").c_str()), &err)) { std::fprintf(stderr, "%s\n", err.c_str()); return 2; }
    o.width = clip.w; o.height = clip.h;
    o.colour = pmml::Colour::limited(clip.bits);
    const bool perturbed = perturbSetup(a);   // test only
    auto ip = pmml::Interpolator::create(o, &err);
    if (!ip) { std::fprintf(stderr, "create: %s\n", err.c_str()); return 3; }
    std::printf("%s\n", ip->describe().c_str());
    const int mult = std::atoi(a.get("--mult", "4").c_str());
    const bool once = a.has("--flow-once");
    const double peak = double((1 << clip.bits) - 1);
    const std::string dump = a.get("--dump"), compare = a.get("--compare");
    const double minDb = std::atof(a.get("--min-db", "40").c_str());
    std::vector<double> got, blend, repeat, cmp;
    std::vector<uint16_t> oy(size_t(clip.w) * clip.h), ou(oy.size() / 4), ov(oy.size() / 4);
    double ms = 0;
    int outputs = 0;
    for (size_t k = 0; k + mult < clip.frames.size(); k += size_t(mult)) {
        const auto& f0 = clip.frames[k];
        const auto& f1 = clip.frames[k + size_t(mult)];
        pmml::Frame A, B;
        A.plane[0] = f0.y.data(); A.plane[1] = f0.u.data(); A.plane[2] = f0.v.data();
        B.plane[0] = f1.y.data(); B.plane[1] = f1.u.data(); B.plane[2] = f1.v.data();
        A.stride[0] = B.stride[0] = clip.w; A.stride[1] = A.stride[2] = B.stride[1] = B.stride[2] = clip.w / 2;
        if (!ip->setPair(A, B, once ? mult - 1 : 1, &err)) { std::fprintf(stderr, "setPair: %s\n", err.c_str()); return 4; }
        for (int j = 1; j < mult; ++j) {
            const float t = float(j) / float(mult);
            pmml::OutFrame O;
            O.plane[0] = oy.data(); O.plane[1] = ou.data(); O.plane[2] = ov.data();
            O.stride[0] = clip.w; O.stride[1] = O.stride[2] = clip.w / 2;
            const auto s0 = ip->stats();
            if (!ip->render(t, O, &err)) { std::fprintf(stderr, "render: %s\n", err.c_str()); return 5; }
            const auto s1 = ip->stats();
            ms += s1.synthMs + (s1.networkRuns != s0.networkRuns ? s1.netMs : 0);
            ++outputs;
            const auto& truth = clip.frames[k + size_t(j)].y;
            got.push_back(psnr(oy.data(), truth.data(), oy.size(), peak));
            std::vector<uint16_t> bl(oy.size());
            for (size_t i = 0; i < bl.size(); ++i) bl[i] = uint16_t(std::lround(f0.y[i] * (1 - t) + f1.y[i] * t));
            blend.push_back(psnr(bl.data(), truth.data(), bl.size(), peak));
            repeat.push_back(psnr((t < 0.5f ? f0.y : f1.y).data(), truth.data(), oy.size(), peak));
            char name[128];
            const char* kind = once && mult > 2 ? "once" : "per_t";
            for (int p = 0; p < 3; ++p) {
                std::snprintf(name, sizeof name, "/f%03d_t%d_%s_%c.u16", int(k), j, kind, "yuv"[p]);
                const std::vector<uint16_t>& plane = p == 0 ? oy : p == 1 ? ou : ov;
                if (!dump.empty()) { FILE* f = pm::stored::Open(dump + name, "wb"); if (f) { std::fwrite(plane.data(), 2, plane.size(), f); std::fclose(f); } }
                if (!compare.empty()) {
                    FILE* f = pm::stored::Open(compare + name, "rb");
                    if (!f) { std::fprintf(stderr, "no reference %s\n", (compare + name).c_str()); return 6; }
                    std::vector<uint16_t> ref(plane.size());
                    const size_t n = std::fread(ref.data(), 2, ref.size(), f);
                    std::fclose(f);
                    if (n != ref.size()) { std::fprintf(stderr, "short reference %s\n", name); return 6; }
                    cmp.push_back(psnr(plane.data(), ref.data(), ref.size(), peak));
                }
            }
        }
    }
    auto mean = [](const std::vector<double>& v) { double s = 0; for (double x : v) s += x; return v.empty() ? 0 : s / double(v.size()); };
    if (perturbed) perturbReport();
    const auto st = ip->stats();
    std::printf("PMML_RUN {\"backend\": \"%s\", \"tier\": \"%s\", \"mult\": %d, \"flowOnce\": %d, \"psnr_y\": %.2f, \"blend_y\": %.2f, \"repeat_y\": %.2f, "
                "\"vs_reference_min\": %.2f, \"outputs\": %d, \"ms_per_output\": %.2f, \"pack_ms\": %.2f, \"net_ms\": %.2f, \"synth_ms\": %.2f, \"network\": \"%dx%d\"}\n",
                o.backend.key().c_str(), o.tier.c_str(), mult, once ? 1 : 0, mean(got), mean(blend), mean(repeat),
                cmp.empty() ? 0.0 : *std::min_element(cmp.begin(), cmp.end()), outputs, outputs ? ms / outputs : 0.0, st.packMs, st.netMs, st.synthMs, st.netW, st.netH);
    if (!cmp.empty() && *std::min_element(cmp.begin(), cmp.end()) < minDb) { std::fprintf(stderr, "FAIL: below %.1f dB against the reference\n", minDb); return 7; }
    if (mean(got) <= mean(repeat)) { std::fprintf(stderr, "FAIL: not better than repeating the nearer frame\n"); return 8; }   // a blend can win on slow, finely textured content
    return 0;
}

double median(std::vector<double> v) { if (v.empty()) return 0; std::sort(v.begin(), v.end()); return v[v.size() / 2]; }

int cmdProbe(const Args& a) {
    std::string err;
    pmml::Options o = options(a, &err);
    pmml::ProbeResult r;
    r.candidate.backend = o.backend;
    r.candidate.tier = o.tier;
    r.candidate.flowOnce = a.has("--flow-once");
    const std::string size = a.get("--size", "1920x1080");
    o.width = std::atoi(size.c_str());
    o.height = std::atoi(size.substr(size.find('x') + 1).c_str());
    const int pairs = std::max(3, std::atoi(a.get("--pairs", "8").c_str()));
    o.syncTiming = true;
    // VFG-EMA: the correctness gate first (vfgEmaCorrectnessGate); a backend that fails it is never timed or picked
    if (err.empty() && o.tier.rfind("vfg", 0) == 0) {
        std::string tried;
        if (o.vfgWeights.empty()) o.vfgWeights = pmml::vfgEmaFindWeights(o.runtimeDir, &tried);
        if (o.vfgWeights.empty()) err = "no weights (looked at " + tried + ")";
        auto w = o.vfgWeights.empty() ? nullptr : pmml::vfgEmaLoadWeights(o.vfgWeights, &err);
        if (w) {
            std::string note;
            auto v = pmml::vfgEmaVariantMeasured(o.runtimeDir, o.backend, &note);
            auto g = pmml::vfgEmaCorrectnessGate(*w, o.runtimeDir, o.backend, v);
            // WebGPU on an adapter without shader-f16 refuses FP16 shaders ("requires f16"): the float32 variant
            if (!g.pass && !v.fp32 && g.reason.find("requires f16") != std::string::npos) {
                v.fp32 = true;
                note += std::string(note.empty() ? "" : "; ") + "FP16 refused by the device: fp32 variant";
                g = pmml::vfgEmaCorrectnessGate(*w, o.runtimeDir, o.backend, v);
            }
            r.candidate.variant = pmml::vfgEmaVariantName(v);
            // the flow bias at this source size and tier (the gate itself checked it at 1 full-res px per net px)
            const double scale = pmml::vfgEmaFullResPerNetPx(o.width, o.height, o.tier);
            if (g.pass && !pmml::vfgEmaGateFlowOk(g.flowBias, g.flowNoise, scale)) {
                g.pass = false;
                g.reason = "the flow bias " + std::to_string(g.flowBias) + " px x " + std::to_string(scale) + " full-res px per px is over "
                         + std::to_string(pmml::kVfgGateFlowBiasFullPx) + " full-res px at " + std::to_string(o.width) + "x" + std::to_string(o.height)
                         + " (" + g.summary + ")";
            }
            g.summary += "; " + std::to_string(scale) + " full-res px per network px at this size";
            r.describe = "variant " + r.candidate.variant + (note.empty() ? "" : " (" + note + ")") + "; " + g.summary;
            std::printf("PMML_VFG_GATE %s %s: %s\n", o.backend.key().c_str(), g.pass ? "pass" : "FAIL", g.pass ? g.summary.c_str() : g.reason.c_str());
            if (!g.pass) err = "correctness gate: " + g.reason;
            else o.vfgVariant = r.candidate.variant;
        } else err = "VFG-EMA weights: " + err;
    }
    if (err.empty()) {
        auto t0 = std::chrono::steady_clock::now();
        auto ip = pmml::Interpolator::create(o, &err);
        r.initMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (ip) {
            r.describe = r.describe.empty() ? ip->describe() : ip->describe() + "; " + r.describe;
            std::vector<uint16_t> y0, u0, v0, y1, u1, v1, oy(size_t(o.width) * o.height), ou(oy.size() / 4), ov(oy.size() / 4);
            synthetic(o.width, o.height, 0, &y0, &u0, &v0);
            synthetic(o.width, o.height, 24, &y1, &u1, &v1);
            pmml::Frame A, B;
            A.plane[0] = y0.data(); A.plane[1] = u0.data(); A.plane[2] = v0.data();
            B.plane[0] = y1.data(); B.plane[1] = u1.data(); B.plane[2] = v1.data();
            A.stride[0] = B.stride[0] = o.width; A.stride[1] = A.stride[2] = B.stride[1] = B.stride[2] = o.width / 2;
            pmml::OutFrame O;
            O.plane[0] = oy.data(); O.plane[1] = ou.data(); O.plane[2] = ov.data();
            O.stride[0] = o.width; O.stride[1] = O.stride[2] = o.width / 2;
            std::vector<double> pack, net, syn;
            bool ok = true;
            for (int i = 0; i < pairs + 2 && ok; ++i) {   // two warm-up pairs (EP planning, JIT, clocks)
                ok = ip->setPair(i & 1 ? B : A, i & 1 ? A : B, r.candidate.flowOnce ? 3 : 1, &err);
                for (int j = 0; ok && j < (r.candidate.flowOnce ? 3 : 1); ++j) ok = ip->render(0.25f * float(j + 1), O, &err);
                if (ok && i >= 2) { const auto s = ip->stats(); pack.push_back(s.packMs); net.push_back(s.netMs); syn.push_back(s.synthMs); }
            }
            const auto s = ip->stats();
            r.ok = ok;
            r.packMs = median(pack); r.netMs = median(net); r.synthMs = median(syn);
            r.netW = s.netW; r.netH = s.netH;
        }
    }
    r.error = err;
    std::printf("PMML_PROBE %s\n", pmml::toJson(r).c_str());
    return r.ok ? 0 : 1;
}

// raw: pmml::RawSession (pushcore's hook) on a synthetic packed tensor, against the same model on the CPU EP of the
// same ONNX Runtime flavor; prints PSNR per output (0..1 picture, grids, mask)
int cmdRaw(const Args& a) {
    std::string err;
    pmml::Options o = options(a, &err);
    const std::string model = a.get("--model");
    const std::string size = a.get("--size", "640x384");
    const int w = std::atoi(size.c_str()), h = std::atoi(size.substr(size.find('x') + 1).c_str());
    const std::vector<std::pair<std::string, int64_t>> dims = {{"batch", 1}, {"height", h}, {"width", w}};
    std::vector<float> in(size_t(7) * w * h);
    for (int c = 0; c < 6; ++c)
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const int sx = x - (c >= 3 ? 12 : 0);
                in[(size_t(c) * h + y) * w + x] = 0.3f + 0.2f * std::sin(sx / 7.0f) * std::cos(y / 9.0f) + ((sx > 100 && sx < 160 && y > 80 && y < 140) ? 0.4f : 0.f);
            }
    std::fill(in.begin() + size_t(6) * w * h, in.end(), 0.5f);
    const size_t plane = size_t(w) * h;
    const size_t counts[4] = {plane * 3, plane * 2, plane * 2, plane};
    auto runOne = [&](const pmml::Backend& b, std::vector<std::vector<float>>& outs) -> bool {
        auto s = pmml::RawSession::create(o.runtimeDir, b, model, dims, o.cacheDir, &err);
        if (!s) return false;
        std::printf("%s: %s, %zu outputs\n", b.key().c_str(), s->describe().c_str(), s->outputCount());
        outs.assign(4, {});
        std::vector<float*> ptr; std::vector<size_t> bytes;
        for (int i = 0; i < 4; ++i) { outs[size_t(i)].resize(counts[i]); ptr.push_back(outs[size_t(i)].data()); bytes.push_back(counts[i] * 4); }
        return s->run(in.data(), {1, 7, h, w}, ptr, bytes, &err);
    };
    std::vector<std::vector<float>> got, ref;
    if (!runOne(o.backend, got)) { std::fprintf(stderr, "raw: %s\n", err.c_str()); return 3; }
    pmml::Backend cpu = o.backend; cpu.ep = "cpu"; cpu.device = 0;
    if (!runOne(cpu, ref)) { std::fprintf(stderr, "raw (cpu): %s\n", err.c_str()); return 3; }
    double worst = 99;
    for (int i = 0; i < 4; ++i) {
        double se = 0;
        for (size_t k = 0; k < counts[i]; ++k) { const double d = got[size_t(i)][k] - ref[size_t(i)][k]; se += d * d; }
        const double mse = se / double(counts[i]);
        const double db = mse < 1e-14 ? 99.0 : 10 * std::log10((i == 1 || i == 2 ? 4.0 : 1.0) / mse);
        worst = std::min(worst, db);
        std::printf("PMML_RAW output %d: %.2f dB against the CPU EP\n", i, db);
    }
    const double minDb = std::atof(a.get("--min-db", "40").c_str());
    return worst >= minDb ? 0 : 7;
}

// a picture with a slope and an edge, small and even: what comes back at twice (four times) its size must be that picture
std::string upscales(const pmml::UpscaleOptions& at, const pmml::UpscaleModel& m, double& off) {   // "" = it does, else why not; off: how far its picture is from this one, of 255 on average
    pmml::UpscaleOptions o = at; o.model = m.id; o.io = pmml::UpscaleIo::Rgba8; o.width = 64; o.height = 48;
    std::string err; const auto up = pmml::Upscaler::create(o, &err); if (!up) return err.empty() ? "it does not open" : err;
    std::vector<uint8_t> in(size_t(o.width) * o.height * 4, 255), out(size_t(up->outWidth()) * up->outHeight() * 4, 0);
    for (int y = 0; y < o.height; ++y) for (int x = 0; x < o.width; ++x) for (int c = 0; c < 3; ++c) in[(size_t(y) * o.width + x) * 4 + c] = uint8_t(x < o.width / 2 ? 40 + 2 * y : 200 - x);
    if (!up->runRgba(in.data(), ptrdiff_t(o.width) * 4, out.data(), ptrdiff_t(up->outWidth()) * 4, &err)) return err.empty() ? "it makes no picture" : err;
    off = 0; const int s = up->outWidth() / o.width;
    for (int y = 0; y < o.height; ++y) for (int x = 0; x < o.width; ++x) for (int c = 0; c < 3; ++c) {
        double mean = 0; for (int j = 0; j < s; ++j) for (int i = 0; i < s; ++i) mean += out[(size_t(y * s + j) * up->outWidth() + x * s + i) * 4 + c];
        off += std::abs(mean / (s * s) - in[(size_t(y) * o.width + x) * 4 + c]);
    }
    constexpr double kFar = 12;   // of 255, on average: a black or a grey picture is 60 and more away from this one, the pinned models up to 3 (12-26)
    off /= double(o.width) * o.height * 3;
    char t[64]; std::snprintf(t, sizeof t, "its picture is %.0f of 255 off", off); return off > kFar ? t : "";
}
int cmdMethods(const Args& a) {
    namespace up = pm::update; std::string err; const pmml::Options o = options(a, &err); pmml::UpscaleOptions at; at.runtimeDir = o.runtimeDir; at.graphsDir = o.graphsDir; at.cacheDir = o.cacheDir; at.backend = o.backend;
    std::stringstream ids(a.get("--ids")); std::string say = "{\"tests\": 1";
    for (std::string id; std::getline(ids, id, ',');) {
        const std::string family = id.substr(id.find_last_of('.') + 1); std::string ran, why;
        for (const pmml::UpscaleModel& m : pmml::upscaleModels()) if (family == m.family) {
            std::error_code e; if (!std::filesystem::exists(pm::stored::Path(o.graphsDir + "/anime-sr/" + m.file), e)) continue;
            double off = 0; char gap[16]; if (const std::string no = upscales(at, m, off); no.empty()) std::snprintf(gap, sizeof gap, " (%.1f)", off), ran += (ran.empty() ? "" : ", ") + std::string(m.id) + gap; else why += (why.empty() ? "" : "; ") + std::string(m.id) + ": " + no;
        }
        say += ", \"" + std::string(up::kMethodField) + pm::JsonEscape(id) + "\": \"" + pm::JsonEscape(!why.empty() ? std::string(up::kRefused) + "; " + why : !ran.empty() ? std::string(up::kPass) + "; " + ran + " on " + o.backend.key() : std::string(up::kNone) + "; no files here") + "\"";
    }
    std::printf("%s}\n", say.c_str());
    return 0;
}

std::vector<std::string> runLines(const std::string& cmd, const char* prefix) {
    std::vector<std::string> out;
#ifdef _WIN32
    FILE* p = _wpopen(pm::stored::Wide("\"" + cmd + "\"").c_str(), L"r");   // cmd.exe /c strips the outer quotes; UTF-16, as main reads it
#else
    FILE* p = popen(cmd.c_str(), "r");
#endif
    if (!p) return out;
    char buf[8192];
    while (std::fgets(buf, sizeof buf, p)) {
        std::string l(buf);
        while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
        if (l.rfind(prefix, 0) == 0) out.push_back(l.substr(std::strlen(prefix)));
    }
    pclose(p);
    return out;
}

std::string q(const std::string& s) { return "\"" + s + "\""; }

int cmdAuto(const Args& a, const char* argv0) {
    const std::string self = exePath(argv0);
    const std::string rt = a.get("--runtime", "runtime");
    const std::string size = a.get("--size", "1920x1080");
    const int mult = std::atoi(a.get("--mult", "5").c_str());
    const std::string cacheDir = a.get("--cache", rt);
    const std::string common = " --runtime " + q(rt) + " --models " + q(a.get("--models", rt + "/models")) + " --graphs " + q(a.get("--graphs", rt + "/graphs")) +
                               (a.has("--ncnn-models") ? " --ncnn-models " + q(a.get("--ncnn-models")) : "") +
                               (cacheDir.empty() ? "" : " --cache " + q(cacheDir));
    std::vector<pmml::ProbeResult> results;
    std::string cacheKeyText;
    const std::string cacheFile = cacheDir + "/pmml-autobench.json";
    // VFG-EMA's candidates when its weights are there (no weights: not measured, so not cached as failed). Windows has
    // pushcore's DirectML route for it (P60); pmml's own route there only with --vfg
    std::string vfgTried;
    const std::string vfgWeights = a.has("--vfg-weights") ? a.get("--vfg-weights") : pmml::vfgEmaFindWeights(rt, &vfgTried);
    std::error_code ec;
#ifdef _WIN32
    const bool vfgOs = a.has("--vfg");
#else
    const bool vfgOs = true;
#endif
    const bool vfg = vfgOs && !vfgWeights.empty() && std::filesystem::exists(pm::stored::Path(vfgWeights), ec);
    if (!vfg) std::printf("vfg     VFG-EMA not measured: %s\n", !vfgOs ? "Windows needs --vfg (pushcore has its own route)"
                                                         : vfgWeights.empty() ? ("no weights (looked at " + vfgTried + ")").c_str() : "no weights at --vfg-weights");
    for (const auto& fl : flavors(rt)) {
        auto devLines = runLines(q(self) + " list --json --flavor " + fl + " --runtime " + q(rt) + " 2>&1", "PMML_DEVICE ");
        std::vector<pmml::DeviceInfo> devs;
        for (const auto& l : devLines) {
            pmml::DeviceInfo d;
            std::string key;
            const auto b = l.find("\"backend\": \"") + 12;
            key = l.substr(b, l.find('"', b) - b);
            if (!pmml::Backend::parse(key, &d.backend)) continue;
            const auto t = l.find("\"type\": \"") + 9;
            d.type = l.substr(t, l.find('"', t) - t);
            const auto n = l.find("\"name\": \"") + 9;
            d.name = l.substr(n, l.find('"', n) - n);
            const auto dr = l.find("\"driver\": \"") + 11;
            d.driver = l.substr(dr, l.find('"', dr) - dr);
            if (d.type != "CPU" && cacheKeyText.empty()) cacheKeyText = pmml::cacheKey(d.name, 0, 0, d.driver, std::atoi(size.c_str()), std::atoi(size.substr(size.find('x') + 1).c_str()));
            devs.push_back(d);
            std::printf("device  %s  %s  %s %s\n", key.c_str(), d.type.c_str(), d.name.c_str(), d.driver.c_str());
        }
        if (!a.has("--refresh") && !cacheKeyText.empty() && results.empty()) {
            std::vector<pmml::ProbeResult> cached;
            // a vfg* row that ran but lost its gate variant (gated under an older rule, kVfgGateRule) re-probes the size
            const bool hit = pmml::cacheLoad(cacheFile, cacheKeyText, &cached);
            const bool stale = hit && std::any_of(cached.begin(), cached.end(), [](const pmml::ProbeResult& x) { return pmml::isVfgTier(x.candidate.tier) && x.ok && x.candidate.variant.empty(); });
            if (stale) std::printf("cache   %s: a VFG-EMA row was gated under an older rule, probing again\n", cacheKeyText.c_str());
            else if (hit) { std::printf("cache   %s (%zu results)\n", cacheKeyText.c_str(), cached.size()); results = cached; break; }
        }
        for (const auto& c : pmml::candidatesFor(devs, vfg)) {
            const std::string cmd = q(self) + " probe --backend " + c.backend.key() + " --tier " + c.tier + (c.flowOnce ? " --flow-once" : "") + " --size " + size +
                                    " --pairs " + a.get("--pairs", "6") + common + (pmml::isVfgTier(c.tier) ? " --vfg-weights " + q(vfgWeights) : "") + " 2>&1";
            auto lines = runLines(cmd, "PMML_PROBE ");
            pmml::ProbeResult r;
            r.candidate = c;
            if (lines.empty() || !pmml::fromJson(lines.back(), &r)) { r.ok = false; r.error = "the probe process ended without a result (driver or EP fault)"; }
            std::printf("probe   %-40s %s pack %.2f net %.2f synth %.2f ms  cost %dx %.2f ms %s\n", c.key().c_str(), r.ok ? "ok  " : "FAIL", r.packMs, r.netMs, r.synthMs,
                        mult, r.costMs(mult), r.ok ? "" : r.error.c_str());
            std::fflush(stdout);
            results.push_back(r);
        }
    }
    if (!cacheKeyText.empty() && !results.empty()) pmml::cacheStore(cacheFile, cacheKeyText, results);
    const auto ran = std::count_if(results.begin(), results.end(), [](const pmml::ProbeResult& r) { return r.ok; });
    std::printf("PMML_AUTO %d of %zu ran\n", int(ran), results.size());
    return ran ? 0 : 1;
}

// vfg-graphs: VFG-EMA's graphs for one picture size: the weight table read from --weights, the graphs built, their
// SHA-256 (golden checks across builds and OSes) and, with --out DIR, the .onnx files
int cmdVfgGraphs(const Args& a) {
    std::string err;
    auto w = pmml::vfgEmaLoadWeights(a.get("--weights"), &err);
    if (!w) { std::fprintf(stderr, "vfg-graphs: %s\n", err.c_str()); return 1; }
    const std::string size = a.get("--size", "1920x1080");
    const int width = std::atoi(size.c_str()), height = std::atoi(size.substr(size.find('x') + 1).c_str());
    const auto g = pmml::vfgEmaGeometry(width, height, std::atoi(a.get("--target", "540").c_str()));
    if (a.has("--layout")) {   // the table's names and shapes as C++ initialisers (tests/unit/vfg_ema32_layout.inc)
        FILE* f = pm::stored::Open(a.get("--layout"), "wb");
        if (!f) { std::fprintf(stderr, "vfg-graphs: cannot write %s\n", a.get("--layout").c_str()); return 1; }
        for (const auto& t : pmml::vfgEmaLayout(*w)) {
            std::fprintf(f, "{\"%s\", {", t.first.c_str());
            for (size_t i = 0; i < t.second.size(); ++i) std::fprintf(f, "%s%lld", i ? ", " : "", (long long)t.second[i]);
            std::fprintf(f, "}},\n");
        }
        std::fclose(f);
    }
    std::printf("weights %zu tensors; flow %dx%d padded %dx%d (l %d r %d t %d b %d)\n", pmml::vfgEmaTensorCount(*w), g.flowW, g.flowH, g.padW, g.padH,
                g.padL, g.padR, g.padT, g.padB);
    for (const char* name : {"backbone", "flowhead"}) {
        std::vector<uint8_t> bytes;
        if (!pmml::vfgEmaBuild(*w, name, g.padW, g.padH, &bytes, &err)) { std::fprintf(stderr, "vfg-graphs: %s\n", err.c_str()); return 1; }
        std::printf("%-9s %s %zu bytes\n", name, pmml::sha256Hex(bytes.data(), bytes.size()).c_str(), bytes.size());
        if (a.has("--out")) {
            const std::string path = a.get("--out") + "/" + name + "-" + std::to_string(g.padW) + "x" + std::to_string(g.padH) + ".onnx";
            FILE* f = pm::stored::Open(path, "wb");
            if (!f || std::fwrite(bytes.data(), 1, bytes.size(), f) != bytes.size()) { std::fprintf(stderr, "vfg-graphs: cannot write %s\n", path.c_str()); if (f) std::fclose(f); return 1; }
            std::fclose(f);
        }
    }
    return 0;
}

// vfg-flow: VFG-EMA's network on one backend and graph variant, on a synthetic pair (a texture moved 12 px right and
// 5 px down): the flow it finds, timings, and with --ref-backend B the difference to another backend / the upstream
// graphs (--ref-variant default|tanh-gelu|gather-warp|fp32|pad-channels|head-probe, comma-separated;
// head-probe on both sides also compares the flow head's intermediates)
pmml::VfgEmaBuildOptions variantOf(const std::string& s) { return pmml::vfgEmaVariantParse(s); }

// vfg-conv: FP16 Conv with input channels that are not a multiple of 4, unpadded and padded, against the
// double-precision reference; and the padChannels decision vfgEmaVariantMeasured takes from it on this backend
int cmdVfgConv(const Args& a) {
    std::string err;
    pmml::Options o = options(a, &err);
    if (!err.empty()) { std::fprintf(stderr, "vfg-conv: %s\n", err.c_str()); return 2; }
    int rc = 0;
    for (int pad = 0; pad < 2; ++pad) {
        double worst = 0;
        std::string per;
        if (!pmml::vfgEmaConvCheck(o.runtimeDir, o.backend, pad != 0, &worst, &per, &err)) {
            std::printf("PMML_VFG_CONV %s %s: FAIL %s\n", o.backend.key().c_str(), pad ? "padded" : "unpadded", err.c_str());
            rc = 3;
            continue;
        }
        std::printf("PMML_VFG_CONV %s %s: relative rms %s (worst %.3g, limit %.3g: %s)\n", o.backend.key().c_str(), pad ? "padded" : "unpadded", per.c_str(), worst,
                    pmml::kVfgConvLimit, worst <= pmml::kVfgConvLimit ? "ok" : "WRONG");
    }
    std::string note;
    const auto v = pmml::vfgEmaVariantMeasured(o.runtimeDir, o.backend, &note);
    std::printf("PMML_VFG_VARIANT %s: %s (%s)\n", o.backend.key().c_str(), pmml::vfgEmaVariantName(v).c_str(), note.empty() ? "table" : note.c_str());
    return rc;
}

int cmdVfgFlow(const Args& a) {
    std::string err;
    pmml::Options o = options(a, &err);
    if (!err.empty()) { std::fprintf(stderr, "vfg-flow: %s\n", err.c_str()); return 2; }
    auto w = pmml::vfgEmaLoadWeights(a.get("--weights"), &err);
    if (!w) { std::fprintf(stderr, "vfg-flow: %s\n", err.c_str()); return 1; }
    const std::string size = a.get("--size", "1920x1080");
    const auto g = pmml::vfgEmaGeometry(std::atoi(size.c_str()), std::atoi(size.substr(size.find('x') + 1).c_str()), std::atoi(a.get("--target", "540").c_str()));
    const int pw = g.padW, ph = g.padH;
    std::vector<float> imgs(size_t(2) * 3 * ph * pw);
    for (int f = 0; f < 2; ++f)
        for (int c = 0; c < 3; ++c)
            for (int y = 0; y < ph; ++y)
                for (int x = 0; x < pw; ++x) {
                    const int sx = x - f * 12, sy = y - f * 5;
                    const float v = 0.25f + 0.2f * std::sin(sx / 9.0f + c) * std::cos(sy / 11.0f) + ((((sx >> 5) + (sy >> 5)) & 1) ? 0.3f : 0.f);
                    imgs[((size_t(f) * 3 + c) * ph + y) * pw + x] = v;
                }
    const float t = float(std::atof(a.get("--t", "0.5").c_str()));
    std::unique_ptr<pmml::VfgEmaFlowRunner> runner[2];
    int which = 0;
    auto runOne = [&](const pmml::Backend& b, const pmml::VfgEmaBuildOptions& v, std::vector<float>* flow, std::vector<float>* mask) -> bool {
        auto& r = runner[which++];
        r = pmml::VfgEmaFlowRunner::create(*w, v, o.runtimeDir, b, pw, ph, &err);
        if (!r) return false;
        if (!r->setPair(imgs.data(), &err) || !r->flow(t, flow, mask, &err)) return false;
        if (!r->flow(t, flow, mask, &err)) return false;   // second run: the timing without first-run setup
        std::printf("%s: backbone %.1f ms, head %.1f ms\n", r->describe().c_str(), r->backboneMs, r->headMs);
        return true;
    };
    std::vector<float> flow, mask;
    if (!runOne(o.backend, variantOf(a.get("--variant", "default")), &flow, &mask)) { std::fprintf(stderr, "vfg-flow: %s\n", err.c_str()); return 3; }
    // the flow of the moved texture inside the picture (away from the border): prev->t is -t * motion, curr->t (1-t) * motion
    double sum[8] = {};
    size_t n = 0;
    for (int y = ph / 4; y < ph * 3 / 4; ++y)
        for (int x = pw / 4; x < pw * 3 / 4; ++x, ++n)
            for (int c = 0; c < 8; ++c) sum[c] += flow[(size_t(c) * ph + y) * pw + x];
    std::printf("PMML_VFG_FLOW mean flow (x,y) pairs: ");
    for (int c = 0; c < 8; c += 2) std::printf("(%.2f, %.2f) ", sum[c] / double(n), sum[c + 1] / double(n));
    std::printf("\n");
    if (a.has("--ref-backend")) {
        pmml::Backend rb;
        if (!pmml::Backend::parse(a.get("--ref-backend"), &rb)) { std::fprintf(stderr, "vfg-flow: bad --ref-backend\n"); return 2; }
        std::vector<float> rf, rm;
        if (!runOne(rb, variantOf(a.get("--ref-variant", "default")), &rf, &rm)) { std::fprintf(stderr, "vfg-flow (ref): %s\n", err.c_str()); return 3; }
        auto diff = [](const std::vector<float>& p, const std::vector<float>& q, double* maxAbs) {
            double se = 0;
            *maxAbs = 0;
            for (size_t i = 0; i < p.size(); ++i) { const double d = double(p[i]) - q[i]; se += d * d; *maxAbs = std::max(*maxAbs, std::fabs(d)); }
            return std::sqrt(se / double(p.size()));
        };
        double mf = 0, mm = 0;
        const double rmsF = diff(flow, rf, &mf), rmsM = diff(mask, rm, &mm);
        std::printf("PMML_VFG_PARITY flow rms %.4f px max %.3f px; mask rms %.4f max %.3f\n", rmsF, mf, rmsM, mm);
        // where it parts: each backbone output, then the head on the reference's backbone outputs
        std::vector<std::pair<std::string, std::vector<float>>> fa, fr;
        runner[0]->features(&fa);
        runner[1]->features(&fr);
        for (size_t i = 0; i < fa.size() && i < fr.size(); ++i) {
            double m = 0, ref2 = 0;
            for (float x : fr[i].second) ref2 += double(x) * x;
            const double r = diff(fa[i].second, fr[i].second, &m);
            std::printf("PMML_VFG_PARITY backbone %s rms %.4f (reference rms %.4f) max %.3f\n", fa[i].first.c_str(), r,
                        std::sqrt(ref2 / double(fr[i].second.size())), m);
        }
        std::vector<float> hf, hm;
        if (runner[0]->flowFrom(t, fr, &hf, &hm, &err)) {
            const double rf2 = diff(hf, rf, &mf), rm2 = diff(hm, rm, &mm);
            std::printf("PMML_VFG_PARITY head on the reference backbone: flow rms %.4f px max %.3f; mask rms %.4f max %.3f\n", rf2, mf, rm2, mm);
            std::vector<std::pair<std::string, std::vector<float>>> pa, pr;   // with head-probe in both variants
            runner[0]->probes(&pa);
            runner[1]->probes(&pr);
            for (size_t i = 0; i < pa.size() && i < pr.size(); ++i) {
                double m = 0, ref2 = 0;
                for (float x : pr[i].second) ref2 += double(x) * x;
                const double r = diff(pa[i].second, pr[i].second, &m);
                std::printf("PMML_VFG_PARITY %s rms %.4f (reference rms %.4f) max %.3f\n", pa[i].first.c_str(), r, std::sqrt(ref2 / double(pr[i].second.size())), m);
            }
        }
    }
    return 0;
}

// vfg-gelu: the GELU node on one backend (FastGelu and/or the tanh formula) against the formula in double precision
int cmdVfgGelu(const Args& a) {
    std::string err;
    pmml::Options o = options(a, &err);
    if (!err.empty()) { std::fprintf(stderr, "vfg-gelu: %s\n", err.c_str()); return 2; }
    int rc = 0;
    for (int tanhGelu = 0; tanhGelu < 2; ++tanhGelu) {
        if (a.has("--tanh-only") && !tanhGelu) continue;
        double worst = 0;
        if (!pmml::vfgEmaGeluCheck(o.runtimeDir, o.backend, tanhGelu != 0, &worst, &err)) {
            std::printf("PMML_VFG_GELU %s %s: FAIL %s\n", o.backend.key().c_str(), tanhGelu ? "tanh-formula" : "FastGelu", err.c_str());
            rc = 3;
            continue;
        }
        std::printf("PMML_VFG_GELU %s %s: worst error %.2e (x in -200..200 and edge values)\n", o.backend.key().c_str(), tanhGelu ? "tanh-formula" : "FastGelu", worst);
        if (worst > 4e-3) rc = 7;
    }
    return rc;
}

// vfg-io: the graphs around the network (pack; merge) on a backend against their CPU references, synthetic frames
int cmdVfgIo(const Args& a) {
    std::string err;
    pmml::Options o = options(a, &err);
    if (!err.empty()) { std::fprintf(stderr, "vfg-io: %s\n", err.c_str()); return 2; }
    const std::string size = a.get("--size", "1920x1080");
    const int w = std::atoi(size.c_str()), h = std::atoi(size.substr(size.find('x') + 1).c_str()), target = std::atoi(a.get("--target", "540").c_str());
    const bool yuv = !a.has("--rgb");
    const double minDb = std::atof(a.get("--min-db", "60").c_str());
    double dbF = 0, dbI = 0;
    if (!pmml::vfgEmaPackCheck(o.runtimeDir, o.backend, w, h, target, yuv, &dbF, &dbI, &err)) { std::printf("PMML_VFG_IO pack FAIL %s\n", err.c_str()); return 3; }
    std::printf("PMML_VFG_IO pack %s %s %dx%d@%d: frames %.1f dB, imgs_pad %.1f dB against the CPU reference\n", o.backend.key().c_str(), yuv ? "yuv" : "rgb", w, h,
                target, dbF, dbI);
    double dbM = 0;
    if (!pmml::vfgEmaMergeCheck(o.runtimeDir, o.backend, w, h, target, yuv, &dbM, &err)) { std::printf("PMML_VFG_IO merge FAIL %s\n", err.c_str()); return 3; }
    std::printf("PMML_VFG_IO merge %s %s %dx%d@%d: planes %.1f dB against the CPU reference\n", o.backend.key().c_str(), yuv ? "yuv" : "rgb", w, h, target, dbM);
    return dbF >= minDb && dbI >= minDb && dbM >= minDb ? 0 : 7;
}

}  // namespace

int main(int argc, char** argv) {
    // unbuffered: some EP libraries end the process from their unload without flushing stdout (WebGPU 0.5.0 on Windows)
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::vector<std::string> args(argv, argv + argc);   // UTF-8 text, as pmml reads every name
#ifdef _WIN32
    // argv is in the code page there: the UTF-16 command line instead, through the one codec (D26)
    if (wchar_t** w = CommandLineToArgvW(GetCommandLineW(), &argc)) { args.clear(); for (int i = 0; i < argc; ++i) args.push_back(pm::stored::Bytes(w[i])); LocalFree(w); }
#endif
    if (argc < 2) { std::fprintf(stderr, "pmml_cli list|run|probe|auto [options] (pmml %s)\n", pmml::kVersion); return 2; }
    Args a;
    for (int i = 2; i < argc; ++i) {
        std::string k = args[i];
        if (k.rfind("--", 0) != 0) continue;
        if (i + 1 < argc && args[i + 1].rfind("--", 0) != 0) a.kv[k] = args[++i];
        else a.flags.push_back(k);
    }
    const std::string cmd = args[1];
    if (cmd == "list") return cmdList(a);
    if (cmd == "run") return cmdRun(a);
    if (cmd == "probe") return cmdProbe(a);
    if (cmd == "raw") return cmdRaw(a);
    if (cmd == "auto") return cmdAuto(a, args[0].c_str());
    if (cmd == "vfg-graphs") return cmdVfgGraphs(a);
    if (cmd == "vfg-flow") return cmdVfgFlow(a);
    if (cmd == "vfg-gelu") return cmdVfgGelu(a);
    if (cmd == "vfg-conv") return cmdVfgConv(a);
    if (cmd == "vfg-weights") {   // --extract FILE [--out F]: the table cache (default <runtime>/models/fgxema32.table)
        const std::string out = a.get("--out", a.get("--runtime", "runtime") + "/models/fgxema32.table");
        std::string sha, err;
        size_t n = 0;
        if (!a.has("--extract") || !pmml::vfgEmaExtractTable(a.get("--extract"), out, &sha, &n, &err)) { std::fprintf(stderr, "vfg-weights: %s\n", err.empty() ? "--extract FILE" : err.c_str()); return 1; }
        auto w = pmml::vfgEmaLoadWeights(out, &err);
        if (!w) { std::fprintf(stderr, "vfg-weights: the cache does not load: %s\n", err.c_str()); return 1; }
        std::printf("PMML_VFG_WEIGHTS table %zu bytes, %zu tensors, sha256 %s -> %s\n", n, pmml::vfgEmaTensorCount(*w), sha.c_str(), out.c_str());
        return 0;
    }
    if (cmd == "methods") return cmdMethods(a);
    if (cmd == "vfg-io") return cmdVfgIo(a);
    std::fprintf(stderr, "unknown command %s\n", cmd.c_str());
    return 2;
}
