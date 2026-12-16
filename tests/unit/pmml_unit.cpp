// SPDX-License-Identifier: GPL-3.0-or-later
// pmml unit tests (no runtime, no GPU): sizes, the grid mapping, parsing, Auto's choice and cache, the CPU graphs.
#include "pushmpc/pm_names_c.h"   // PM_DATA_DIR_ENV
#include "internal.h"
#include "pmml/autobench.h"
#include "pmml/pmml.h"
#include "pmml/runtime.h"
#include "../../engine/include/pushmpc/pm_data_root.h"   // pm::MlRuntimeFolder
#include "pmml/upscale.h"
#include "VfgEma32OnnxBuilder.h"
#include "pmml/vfg_ema.h"
#include "../contract/logic_test.h"   // the one test runner: each test below is a module
#include "../../routes/vapoursynth/src/backend.h"   // pmvs::ApplyVfgMethod / BestGatePassed: VFG-EMA's Auto policy on the real cache path
#include "../../logic/auto/policy_set.h"   // userRanks: a user preset in the one loaded set

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <unordered_map>
#include <string>
#include <vector>

#undef NEAR   // windows.h (through backend.h on MSVC)
#define NEAR(a, b, eps) CHECK(std::fabs(double(a) - double(b)) <= (eps))

LOGIC_MODULE(sizes) {
    auto n = pmml::networkSize(3840, 2160, "fast", 0, 128);
    CHECK(n.w == 960 && n.h == 540 && n.padW == 1024 && n.padH == 640);
    n = pmml::networkSize(3840, 2160, "balanced", 0, 128);
    CHECK(n.w == 1280 && n.h == 720 && n.padW == 1280 && n.padH == 768);
    n = pmml::networkSize(3840, 2160, "quality", 0, 64);
    CHECK(n.w == 1920 && n.h == 1080 && n.padW == 1920 && n.padH == 1088);
    n = pmml::networkSize(1280, 720, "balanced", 0, 128);   // never enlarged
    CHECK(n.w == 1280 && n.h == 720);
    n = pmml::networkSize(1280, 720, "fast", 0, 128);       // at most half size
    CHECK(n.w == 640 && n.h == 360 && n.padW == 640 && n.padH == 384);
    n = pmml::networkSize(1920, 1080, "fast", 1080, 64);    // a chosen motion size replaces the tier's cap
    CHECK(n.w == 1920 && n.h == 1080);
    CHECK(pmml::modelRole("quality") == "quality" && pmml::modelRole("balanced") == "fast");
}

LOGIC_MODULE(affine) {
    // identity when the network runs at the full size without padding: the network's grid is already full-size
    pmml::NetworkSize n{1280, 720, 1280, 720};
    auto a = pmml::gridAffine(1280, 720, n);
    NEAR(a[0], 1, 1e-6); NEAR(a[1], 0, 1e-6); NEAR(a[2], 1, 1e-6); NEAR(a[3], 0, 1e-6);
    // half size, padded: a network pixel centre maps to the full-size centre of the same area
    n = {640, 360, 640, 384};
    a = pmml::gridAffine(1280, 720, n);
    const double gx = 2.0 * 10 / (640 - 1) - 1;   // network pixel x = 10 -> full-size x = (10 + 0.5) * 2 - 0.5 = 20.5
    NEAR((a[0] * gx + a[1] + 1) * 0.5 * (1280 - 1), 20.5, 1e-3);
    const double gy = 2.0 * 359 / (384 - 1) - 1;  // the last real network row -> full-size y = 359.5 * 2 - 0.5 = 718.5
    NEAR((a[2] * gy + a[3] + 1) * 0.5 * (720 - 1), 718.5, 1e-3);
}

LOGIC_MODULE(parsing) {
    pmml::Backend b;
    CHECK(pmml::Backend::parse("dml", &b) && b.flavor == "directml" && b.ep == "dml");
    CHECK(pmml::Backend::parse("ort:core:trt-rtx:1", &b) && b.ep == "trt-rtx" && b.device == 1 && b.key() == "ort:core:trt-rtx:1");
    CHECK(pmml::Backend::parse("ncnn", &b) && b.runtime == "ncnn");
    CHECK(!pmml::Backend::parse("tpu", &b));
    pmml::Candidate c;
    CHECK(pmml::Candidate::parse("ort:core:openvino:0|quality|once", &c) && c.tier == "quality" && c.flowOnce && c.backend.ep == "openvino");
    CHECK(c.key() == "ort:core:openvino:0|quality|once");
    {   // VFG-EMA: the variant that passed the gate travels with the result, outside the key
        pmml::ProbeResult pr, back;
        pmml::Candidate::parse("ort:core:webgpu:0|vfg540|pert", &pr.candidate);
        pr.candidate.variant = "float-planes,pad-channels";
        CHECK(pmml::fromJson(pmml::toJson(pr), &back) && back.candidate.variant == "float-planes,pad-channels" && back.candidate.key() == "ort:core:webgpu:0|vfg540|pert");
        pr.candidate.variant.clear();
        CHECK(pmml::fromJson(pmml::toJson(pr), &back) && back.candidate.variant.empty());
        CHECK(pmml::vfgEmaVariantName(pmml::vfgEmaVariantParse("float-planes,pad-channels")) == "float-planes,pad-channels");
        CHECK(pmml::vfgEmaVariantName(pmml::VfgEmaBuildOptions{}) == "default");
    }
    const std::string j = "{\"a\": {\"b.c\": 1, \"d\": [\"x\", \"y\"]}, \"e\": \"f\\\"g\"}";
    CHECK(pmml::detail::jsonStrings(j, "a.d").size() == 2);
    CHECK(pmml::detail::jsonString(j, "e") == "f\"g");
    CHECK(pmml::detail::jsonKeys(j, "a").size() == 2);
}

static pmml::ProbeResult result(const char* key, double pack, double net, double synth) {
    pmml::ProbeResult r;
    pmml::Candidate::parse(key, &r.candidate);
    r.ok = true; r.packMs = pack; r.netMs = net; r.synthMs = synth;
    return r;
}

LOGIC_MODULE(autoChoice) {
    std::vector<pmml::ProbeResult> rs = {
        result("ort:core:trt-rtx:0|quality|pert", 1, 10, 1),   // 5x: 1 + 4 * 11 = 45 ms
        result("ort:core:trt-rtx:0|quality|once", 1, 10, 1),   // 5x: 1 + 10 + 4 = 15 ms
        result("ort:core:trt-rtx:0|balanced|pert", 1, 4, 1),   // 5x: 21 ms
        result("ort:core:trt-rtx:0|fast|pert", 1, 2, 1),
    };
    CHECK(std::fabs(rs[0].costMs(5) - 45) < 1e-9 && std::fabs(rs[1].costMs(5) - 15) < 1e-9);
    // 23.976 fps, 80 %: 33.4 ms. Balanced per t (rank 5) loses to quality flow once (rank 6)
    auto c = pmml::pick(rs, 23.976, 5, "");
    CHECK(c.ok && c.multiplier == 5 && c.candidate.tier == "quality" && c.candidate.flowOnce);
    // at 2x flow once does not apply: quality per t (1 + 11 = 12 ms) fits
    c = pmml::pick(rs, 23.976, 2, "");
    CHECK(c.ok && c.multiplier == 2 && c.candidate.tier == "quality" && !c.candidate.flowOnce);
    // 60 fps: 13.3 ms; 5x: only fast (1 + 4 * 3 = 13 ms) fits
    c = pmml::pick(rs, 60, 5, "");
    CHECK(c.ok && c.multiplier == 5 && c.candidate.tier == "fast");
    // nothing fits: steps down, then fails
    std::vector<pmml::ProbeResult> slow = {result("ort:core:cpu:0|fast|pert", 50, 900, 40)};
    c = pmml::pick(slow, 23.976, 4, "");
    CHECK(!c.ok);
    // a failed probe never wins
    rs[3].ok = false;
    c = pmml::pick(rs, 60, 5, "");
    CHECK(!c.ok || c.candidate.tier != "fast");
}

// f07 residue: the pick reads the host's stored preset, a user preset's own "fg.candidate" ranks row included (presets are data)
LOGIC_MODULE(userRanks) {
    std::string vis;
    for (const auto& f : pm::policy::builtin::kFiles) if (std::string_view(f.id) == "visuals") vis = f.bytes;
    vis.replace(vis.find("\"id\": \"visuals\""), 15, "\"id\": \"mine\"");
    vis.replace(vis.find("\"readOnly\": true"), 16, "\"readOnly\": false");
    vis.insert(vis.rfind('}'), ", \"ranks\": [{\"type\": \"fg.candidate\", \"share\": 0.8, \"classes\": [{\"class\": \"fast\", \"when\": {\"tier\": \"fast\"}, \"rank\": 9}, {\"class\": \"rest\", \"rank\": 1}]}]\n");
    pm::policy::Install(pm::policy::Build({ { "mine", vis } }));
    const std::vector<pmml::ProbeResult> rs = { result("ort:core:trt-rtx:0|quality|pert", 1, 10, 1), result("ort:core:trt-rtx:0|fast|pert", 1, 2, 1) };
    const auto userRanks = pmml::pick(rs, 23.976, 2, "mine"), shipped = pmml::pick(rs, 23.976, 2, "");
    CHECK(pm::policy::Current().report == "ok" && userRanks.ok && userRanks.candidate.tier == "fast" && shipped.ok && shipped.candidate.tier == "quality");
    pm::policy::Install(pm::policy::Build({}));
}

// O4 (qnn-split): an int8 candidate only where the float network does not fit; offered only with both QNN devices
LOGIC_MODULE(int8Split) {
    pmml::Backend b;
    CHECK(pmml::Backend::parse("qnn-split", &b) && b.ep == "qnn-split" && b.flavor == "core");
    pmml::Candidate fp, q;
    CHECK(pmml::Candidate::parse("ort:core:qnn:0|fast|pert", &fp) && pmml::Candidate::parse("ort:core:qnn-split:0|fast|pert", &q));
    CHECK(pmml::rankOf(q, "") < pmml::rankOf(fp, ""));
    pmml::Candidate fpBal; pmml::Candidate::parse("ort:core:qnn:0|balanced|pert", &fpBal);
    CHECK(pmml::rankOf(q, "") < pmml::rankOf(fpBal, ""));
    // both fit at 2x: the float network wins
    std::vector<pmml::ProbeResult> rs = { result("ort:core:qnn:0|fast|pert", 1, 6, 1), result("ort:core:qnn-split:0|fast|pert", 1, 2, 1) };
    auto c = pmml::pick(rs, 23.976, 2, "");
    CHECK(c.ok && c.candidate.backend.ep == "qnn");
    // at 5x only the int8 network fits (fp: 1 + 4 * 7 = 29 ms > 13.3 ms at 60 fps; int8: 1 + 4 * 3 = 13 ms)
    c = pmml::pick(rs, 60, 5, "");
    CHECK(c.ok && c.multiplier == 5 && c.candidate.backend.ep == "qnn-split");
    std::vector<pmml::DeviceInfo> devs(2);
    devs[0].backend.ep = "qnn"; devs[0].type = "NPU"; devs[1].backend.ep = "qnn-gpu"; devs[1].type = "GPU";
    auto cands = pmml::candidatesFor(devs);
    CHECK(std::count_if(cands.begin(), cands.end(), [](const pmml::Candidate& x) { return x.backend.ep == "qnn-split"; }) == 6);
    devs.pop_back();
    cands = pmml::candidatesFor(devs);
    CHECK(std::none_of(cands.begin(), cands.end(), [](const pmml::Candidate& x) { return x.backend.ep == "qnn-split"; }));
}

// D1: VFG-EMA's candidates: one rank (540 = 448 = 384, cheapest that fits) > PushFlow quality; per-t cost with the backbone in pack; never
// picked unmeasured or failed
LOGIC_MODULE(vfgAuto) {
    pmml::Candidate c540, c448, c384, q;
    pmml::Candidate::parse("ort:core:webgpu:0|vfg540|pert", &c540);
    pmml::Candidate::parse("ort:core:webgpu:0|vfg448|pert", &c448);
    pmml::Candidate::parse("ort:core:webgpu:0|vfg384|pert", &c384);
    pmml::Candidate::parse("ort:core:trt-rtx:0|quality|pert", &q);
    // P680: the three flow sizes are a fidelity tie (one rank), the family above every PushFlow tier
    CHECK(pmml::rankOf(c540, "") == pmml::rankOf(c448, "") && pmml::rankOf(c448, "") == pmml::rankOf(c384, "") && pmml::rankOf(c384, "") > pmml::rankOf(q, ""));
    // pack 20 (pack + backbone, once per pair), head 3 + merge 2 per t: 2x 25 ms, 4x 35 ms
    auto r540 = result("ort:core:webgpu:0|vfg540|pert", 20, 3, 2);
    CHECK(std::fabs(r540.costMs(2) - 25) < 1e-9 && std::fabs(r540.costMs(4) - 35) < 1e-9);
    std::vector<pmml::ProbeResult> rife = {result("ort:core:trt-rtx:0|quality|pert", 1, 10, 1), result("ort:core:trt-rtx:0|fast|pert", 1, 2, 1)};
    // unmeasured: VFG-EMA is not in the results, PushFlow is picked
    auto c = pmml::pick(rife, 23.976, 2, "");
    CHECK(c.ok && !pmml::isVfgTier(c.candidate.tier));
    // all three fit at 2x (33.4 ms): VFG over PushFlow quality, and among the tied tiers the cheapest (384: 10 ms)
    std::vector<pmml::ProbeResult> rs = rife;
    rs.push_back(result("ort:core:webgpu:0|vfg384|pert", 8, 1, 1));
    rs.push_back(r540);
    rs.push_back(result("ort:core:webgpu:0|vfg448|pert", 12, 2, 1));
    c = pmml::pick(rs, 23.976, 2, "");
    CHECK(c.ok && c.multiplier == 2 && c.candidate.tier == "vfg384" && c.why.find("fidelity scorecard") != std::string::npos);
    // 4x: 384 (8 + 3 x 2 = 14 ms) is the cheapest that fits
    c = pmml::pick(rs, 23.976, 4, "");
    CHECK(c.ok && c.multiplier == 4 && c.candidate.tier == "vfg384");
    {   // flip arm: the costs decide, not the size: 540 made the cheapest -> 540; 384 then too slow at 4x -> 448 (21 ms)
        auto rc = rs;
        for (auto& r : rc) if (r.candidate.tier == "vfg540") { r.packMs = 5; r.netMs = 1; r.synthMs = 1; }
        c = pmml::pick(rc, 23.976, 2, "");
        CHECK(c.ok && c.candidate.tier == "vfg540");
        for (auto& r : rc) if (r.candidate.tier != "vfg448" && pmml::isVfgTier(r.candidate.tier)) r.packMs = 40;
        c = pmml::pick(rc, 23.976, 4, "");
        CHECK(c.ok && c.multiplier == 4 && c.candidate.tier == "vfg448");
    }
    // failed gates: every vfg result not ok -> PushFlow
    for (auto& r : rs) if (pmml::isVfgTier(r.candidate.tier)) r.ok = false;
    c = pmml::pick(rs, 23.976, 2, "");
    CHECK(c.ok && c.candidate.tier == "quality");
    // candidates: GPU EPs with the graphs (DirectML included, 12-06), only when asked (weights found); never the CPU
    std::vector<pmml::DeviceInfo> devs(4);
    devs[0].backend.ep = "webgpu"; devs[0].type = "GPU";
    devs[1].backend.ep = "trt-rtx"; devs[1].type = "GPU";
    devs[2].backend.ep = "cpu"; devs[2].type = "CPU";
    devs[3].backend.ep = "dml"; devs[3].type = "GPU";
    auto isV = [](const pmml::Candidate& x) { return pmml::isVfgTier(x.tier); };
    auto cands = pmml::candidatesFor(devs, true);
    CHECK(std::count_if(cands.begin(), cands.end(), isV) == 9);
    CHECK(std::count_if(cands.begin(), cands.end(), [&](const pmml::Candidate& x) { return isV(x) && x.backend.ep == "dml"; }) == 3);
    CHECK(std::none_of(cands.begin(), cands.end(), [&](const pmml::Candidate& x) { return isV(x) && (x.backend.ep == "cpu" || x.flowOnce); }));
    cands = pmml::candidatesFor(devs);
    CHECK(std::none_of(cands.begin(), cands.end(), isV));
}

// A10: the weight search order: the override, then the table cache in the runtime, then nothing here
LOGIC_MODULE(vfgWeightsSearch) {
    auto setEnv = [](const char* k, const char* v) {
#ifdef _WIN32
        _putenv_s(k, v);
#else
        if (*v) setenv(k, v, 1); else unsetenv(k);
#endif
    };
    const char* old = std::getenv("PMML_VFG_WEIGHTS");
    const std::string keep = old ? old : "";
    namespace fs = std::filesystem;
    const fs::path rt = fs::temp_directory_path() / "pmml_unit_vfgrt";
    fs::remove_all(rt);
    fs::create_directories(rt / "models");
    setEnv("PMML_VFG_WEIGHTS", "");
    std::string tried;
    const std::string none = pmml::vfgEmaFindWeights(rt.string(), &tried);
    CHECK(tried.find("fgxema32.table") != std::string::npos);
    { FILE* f = std::fopen((rt / "models" / "fgxema32.table").string().c_str(), "wb"); if (f) { std::fputs("x", f); std::fclose(f); } }
    const std::string table = pmml::vfgEmaFindWeights(rt.string());
    CHECK(table.find("fgxema32.table") != std::string::npos);
    CHECK(none.empty() || none.find("nvVFXVideoFrameGeneration") != std::string::npos || none.find("libnvVFXVideoFrameGeneration") != std::string::npos);
#ifdef _WIN32
    {   // P628: AMD / Intel installs hold the weights only in runtime\amd-vfg; NVIDIA's runtime\nvidia-vfg wins when both exist
        const fs::path root = fs::temp_directory_path() / "pmml_unit_vfgroot";
        fs::remove_all(root);
        fs::create_directories(root / "pmml");
        fs::create_directories(root / "runtime" / "amd-vfg");
        auto touch = [](const fs::path& p) { FILE* f = std::fopen(p.string().c_str(), "wb"); if (f) { std::fputs("x", f); std::fclose(f); } };
        const std::string pm = (root / "pmml").string();
        const char* dd = std::getenv(PM_DATA_DIR_ENV);
        const std::string keepDd = dd ? dd : "";
        setEnv(PM_DATA_DIR_ENV, root.string().c_str());   // the data root is this scratch root, never this PC's own install
        std::string t2;
        CHECK(pmml::vfgEmaFindWeights(pm, &t2).empty());
        CHECK(t2.find("runtime/amd-vfg/nvVFXVideoFrameGeneration.dll") != std::string::npos);
        touch(root / "runtime" / "amd-vfg" / "nvVFXVideoFrameGeneration.dll");
        CHECK(pmml::vfgEmaFindWeights(pm).find("../runtime/amd-vfg/") != std::string::npos);
        CHECK(pmml::vfgEmaFindWeights("").find(root.string()) == 0);   // no pmml folder: found through the data root
        fs::create_directories(root / "runtime" / "nvidia-vfg");
        touch(root / "runtime" / "nvidia-vfg" / "nvVFXVideoFrameGeneration.dll");
        CHECK(pmml::vfgEmaFindWeights(pm).find("../runtime/nvidia-vfg/") != std::string::npos);
        setEnv(PM_DATA_DIR_ENV, keepDd.c_str());
        fs::remove_all(root);
    }
#endif
    setEnv("PMML_VFG_WEIGHTS", "/no/such/override");   // the override wins even when missing
    CHECK(pmml::vfgEmaFindWeights(rt.string()) == "/no/such/override");
    setEnv("PMML_VFG_WEIGHTS", keep.c_str());
    // the table extent: junk, a decoy magic (NVIDIA's Linux library holds it as a code immediate before the table),
    // junk, the header (version 1, 2 tensors), each 84-byte header + name + payload, junk
    std::vector<uint8_t> f(37, 0xAB);
    for (char ch : std::string("FGXEMA32")) f.push_back(uint8_t(ch));
    f.insert(f.end(), 29, 0x89);
    const size_t start = f.size();
    auto put32 = [&](uint32_t v) { for (int i = 0; i < 4; ++i) f.push_back(uint8_t(v >> (8 * i))); };
    for (char ch : std::string("FGXEMA32")) f.push_back(uint8_t(ch));
    put32(1); put32(2);
    for (int t = 0; t < 2; ++t) {
        const std::string name = t ? "b.weight" : "a";
        const size_t h = f.size();
        f.resize(h + 84, 0);
        const uint32_t nl = uint32_t(name.size()), nd = 1, dt = 2;
        const uint64_t dim = 3, nb = 6;
        std::memcpy(&f[h], &nl, 4); std::memcpy(&f[h + 4], &nd, 4); std::memcpy(&f[h + 8], &dim, 8); std::memcpy(&f[h + 72], &dt, 4); std::memcpy(&f[h + 76], &nb, 8);
        for (char ch : name) f.push_back(uint8_t(ch));
        for (int i = 0; i < 6; ++i) f.push_back(uint8_t(i));
    }
    const size_t stop = f.size();
    f.insert(f.end(), 50, 0xCD);
    size_t b = 0, e = 0;
    CHECK(pmml::vfgEmaTableExtent(f.data(), f.size(), &b, &e, nullptr) && b == start && e == stop);
    f[stop - 7 - 84 + 76] = 0xFF;   // the second tensor's payload size past the end
    CHECK(!pmml::vfgEmaTableExtent(f.data(), f.size(), &b, &e, nullptr));
    fs::remove_all(rt);
}

LOGIC_MODULE(cache) {
    const std::string file = "pmml_unit_cache.json";
    std::remove(file.c_str());
    std::vector<pmml::ProbeResult> rs = {result("ort:directml:dml:0|balanced|pert", 1.5, 7.25, 2), result("ort:core:cpu:0|fast|once", 3, 300, 30)};
    rs[1].ok = false; rs[1].error = "a \"quoted\" error";
    const std::string k1 = pmml::cacheKey("NVIDIA GeForce RTX 5090", 0x10de, 0x2b85, "32.0.15.9186", 3840, 2160);
    const std::string k2 = pmml::cacheKey("Other", 1, 2, "1.2", 1920, 1080);
    CHECK(k1.find('.') == std::string::npos);
    CHECK(pmml::cacheStore(file, k1, rs));
    CHECK(pmml::cacheStore(file, k2, {rs[0]}));
    std::vector<pmml::ProbeResult> back;
    CHECK(pmml::cacheLoad(file, k1, &back) && back.size() == 2);
    if (back.size() == 2) {
        NEAR(back[0].netMs, 7.25, 1e-9);
        CHECK(back[0].candidate.key() == "ort:directml:dml:0|balanced|pert");
        CHECK(!back[1].ok && back[1].error == "a \"quoted\" error");
    }
    CHECK(pmml::cacheLoad(file, k2, &back) && back.size() == 1);
    CHECK(!pmml::cacheLoad(file, "missing", &back));
    std::remove(file.c_str());
    // P722: a gated vfg row round-trips with the current rule stamp; without it (gated under an older rule) it reads back
    // pre-gate (empty variant); a PushFlow row is never stamped and keeps its fields
    {
        auto v = result("ort:core:webgpu:0|vfg448|pert", 20, 7, 4);
        v.candidate.variant = "default";
        const std::string j = pmml::toJson(v);
        CHECK(j.find("\"gate\": 2") != std::string::npos);
        pmml::ProbeResult r2;
        CHECK(pmml::fromJson(j, &r2) && r2.ok && r2.candidate.variant == "default");
        std::string old = j;
        old.erase(old.find(", \"gate\": 2"), 11);
        CHECK(pmml::fromJson(old, &r2) && r2.ok && r2.candidate.variant.empty());
        CHECK(pmml::toJson(rs[0]).find("\"gate\"") == std::string::npos);
    }
}

// P678: VFG-EMA's Auto policy on the real cache path: a pmml_cli auto cache (rows of a real 640x360 run on WebGPU, describe
// shortened, paths taken out of the errors) read back as the engines do (CachedResults, copied from ml_vs.cpp /
// mpvnative ml_backend.cpp, file-local there), then pmvs::ApplyVfgMethod and pmml::pick. EDITED rows: webgpu:0 vfg540
// ok 0 with a gate-fail error and cheap (top rank and fits: a pick that ignored .ok would take it); webgpu:0 balanced ok 1
// with fitting times (the real run had no PushFlow model). Windows on Arm's --vfg cache goes through the same default-policy
// call (ml_pme_backend.cpp), so the default arm covers it too.
static std::vector<pmml::ProbeResult> cachedResultsCopy(const std::string& file, int w, int h) {
    std::vector<pmml::ProbeResult> r;
    const std::string suffix = " " + std::to_string(w) + "x" + std::to_string(h);
    std::string text;
    if (FILE* f = std::fopen(file.c_str(), "rb")) {
        char buf[4096];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
        std::fclose(f);
    }
    for (size_t p = 0; (p = text.find(suffix + "\"", p)) != std::string::npos; ++p) {
        const size_t q = text.rfind('"', p);
        if (q == std::string::npos) continue;
        if (pmml::cacheLoad(file, text.substr(q + 1, p + suffix.size() - q - 1), &r)) return r;
    }
    return r;
}

LOGIC_MODULE(vfgAutoRealCache) {
    const std::string file = "pmml_unit_vfg_cache.json";
    {
        std::FILE* f = std::fopen(file.c_str(), "wb");
        CHECK(f != nullptr);
        if (!f) return;
        std::fputs(R"J({
  "schema": 1,
  "entries": {
    "NVIDIA GeForce RTX 5090 0000-0000 drv  640x360": {"time": 1796331491, "pmml": "0.1.0", "results": {
      "ort:core:webgpu:0|vfg540|pert": {"candidate": "ort:core:webgpu:0|vfg540|pert", "ok": 0, "error": "correctness gate: flow rms 11.2 px (limit 0.25)", "initMs": 538.297, "packMs": 1, "netMs": 1, "synthMs": 1, "netW": 640, "netH": 360, "describe": "EDITED: gate failed", "gate": 2, "variant": "float-planes"},
      "ort:core:webgpu:2|vfg448|pert": {"candidate": "ort:core:webgpu:2|vfg448|pert", "ok": 1, "error": "", "initMs": 327.545, "packMs": 20.7001, "netMs": 7.1654, "synthMs": 4.0387, "netW": 640, "netH": 360, "describe": "pmml VFG-EMA vfg448 (passed the correctness gate in the probe)", "gate": 2, "variant": "float-planes,pad-channels"},
      "ort:core:webgpu:2|vfg384|pert": {"candidate": "ort:core:webgpu:2|vfg384|pert", "ok": 1, "error": "", "initMs": 375.045, "packMs": 19.1185, "netMs": 8.3322, "synthMs": 3.6545, "netW": 640, "netH": 360, "describe": "pmml VFG-EMA vfg384 (passed the correctness gate in the probe)", "gate": 2, "variant": "float-planes,pad-channels"},
      "ort:core:webgpu:0|balanced|pert": {"candidate": "ort:core:webgpu:0|balanced|pert", "ok": 1, "error": "", "initMs": 119.212, "packMs": 5, "netMs": 6, "synthMs": 2, "netW": 640, "netH": 360, "describe": "EDITED: PushFlow balanced"},
      "ort:core:webgpu:0|fast|pert": {"candidate": "ort:core:webgpu:0|fast|pert", "ok": 0, "error": "no PushFlow model pushflow-fast.onnx", "initMs": 110.314, "packMs": 0, "netMs": 0, "synthMs": 0, "netW": 0, "netH": 0, "describe": ""}
    }}
  }
}
)J", f);
        std::fclose(f);
    }
    const auto all = cachedResultsCopy(file, 640, 360);
    CHECK(all.size() == 5);   // identity: every stored row read back
    CHECK(cachedResultsCopy(file, 1280, 720).empty());
    std::remove(file.c_str());
    const std::string bad = "ort:core:webgpu:0|vfg540|pert";
    const auto isVfg = [](const pmml::ProbeResult& x) { return pmml::isVfgTier(x.candidate.tier); };
    const double fps = 23.976;
    const int k = 2;
    CHECK(pmvs::kVfgEmaAutoEligible);   // Auto-eligible since P725 (gate-passed rows only; backend.h)
    // the pick Auto makes without VFG-EMA (filtered here, independently of ApplyVfgMethod)
    std::vector<pmml::ProbeResult> noVfg;
    for (const auto& x : all) if (!isVfg(x)) noVfg.push_back(x);
    const auto today = pmml::pick(noVfg, fps, k, "");
    CHECK(today.ok && today.candidate.key() == "ort:core:webgpu:0|balanced|pert");
    // policy off (the pre-P725 opt-in), no pin: no vfg* left, the same pick as today
    {
        auto r = all;
        const auto p = pmvs::ApplyVfgMethod(&r, "", false, false, 640, 360, false);
        CHECK(!p.pinned && p.error.empty());
        CHECK(std::none_of(r.begin(), r.end(), isVfg) && r.size() == noVfg.size());
        const auto c = pmml::pick(r, fps, k, "");
        CHECK(c.ok && c.candidate.key() == today.candidate.key());
    }
    // the shipped default (policy on, P725; every route's Auto, Windows on Arm's included): only the gate-passed vfg* join;
    // the pick is pick() over that set, never the failed vfg540
    {
        std::vector<pmml::ProbeResult> want;
        for (const auto& x : all) if (!isVfg(x) || x.ok) want.push_back(x);
        auto r = all;
        const auto p = pmvs::ApplyVfgMethod(&r, "", false, false, 640, 360);
        CHECK(!p.pinned && r.size() == want.size() && r.size() == 4);
        CHECK(std::all_of(r.begin(), r.end(), [&](const pmml::ProbeResult& x) { return !isVfg(x) || x.ok; }));
        CHECK(std::count_if(r.begin(), r.end(), isVfg) == 2);   // the survivor set differs from the policy-off arm's
        const auto c = pmml::pick(r, fps, k, ""), w = pmml::pick(want, fps, k, "");
        CHECK(c.ok && c.candidate.key() == w.candidate.key() && c.candidate.key() != bad);
    }
    // FgMethod = VFG-EMA pin, both policies: only vfg* remain; the pick and the best gate-passed row are ok=1 vfg rows
    for (bool eligible : {false, true}) {
        auto r = all;
        const auto p = pmvs::ApplyVfgMethod(&r, "VFG-EMA", false, false, 640, 360, eligible);
        CHECK(p.pinned && p.error.empty());
        CHECK(!r.empty() && std::all_of(r.begin(), r.end(), isVfg));
        const auto c = pmml::pick(r, fps, k, "");
        CHECK(c.ok && pmml::isVfgTier(c.candidate.tier) && c.candidate.key() != bad);
        const auto* best = pmvs::BestGatePassed(r, [](const pmml::Candidate& x) { return pmml::rankOf(x, ""); }, [](const pmml::ProbeResult& x) { return x.costMs(2); });
        CHECK(best && best->ok && best->candidate.key() != bad);
        // P685: equal rank (the three sizes) -> the cheapest gate-passed row at the pinned multiplier
        CHECK(best && std::none_of(r.begin(), r.end(), [&](const pmml::ProbeResult& x) { return pmvs::VfgGatePassed(x) && pmml::rankOf(x.candidate, "") == pmml::rankOf(best->candidate, "") && x.costMs(2) < best->costMs(2); }));
    }
    // fg_method PushFlow, and the off switch with a VFG word: never vfg*, either policy
    for (const char* m : {"PushFlow", "VFG-EMA"}) {
        auto r = all;
        pmvs::ApplyVfgMethod(&r, m, std::string(m) == "VFG-EMA", false, 640, 360, true);
        CHECK(std::none_of(r.begin(), r.end(), isVfg));
    }
}

LOGIC_MODULE(cpuGraphs) {
    // colour round trip (4:4:4 RGB exact; 4:2:0 luma within a code on a flat-chroma picture)
    const int w = 64, h = 48;
    std::vector<uint16_t> y(w * h), u(w * h / 4, 128), v(w * h / 4, 128);
    for (int i = 0; i < w * h; ++i) y[size_t(i)] = uint16_t(16 + (i * 7) % 219);
    pmml::Frame f;
    f.plane[0] = y.data(); f.plane[1] = u.data(); f.plane[2] = v.data();
    f.stride[0] = w; f.stride[1] = f.stride[2] = w / 2;
    const auto col = pmml::Colour::limited(8);
    std::vector<float> rgb(size_t(3) * w * h);
    pmml::detail::planesToRgb(f, pmml::PlaneFormat::Yuv420, col, w, h, rgb.data());
    std::vector<uint16_t> y2(y.size()), u2(u.size()), v2(v.size());
    pmml::OutFrame o;
    o.plane[0] = y2.data(); o.plane[1] = u2.data(); o.plane[2] = v2.data();
    o.stride[0] = w; o.stride[1] = o.stride[2] = w / 2;
    pmml::detail::rgbToPlanes(rgb.data(), pmml::PlaneFormat::Yuv420, col, w, h, o);
    int worst = 0;
    for (size_t i = 0; i < y.size(); ++i) worst = std::max(worst, std::abs(int(y[i]) - int(y2[i])));
    CHECK(worst <= 1);
    CHECK(u2[5] == 128 && v2[7] == 128);
    // synth with identity grids at the full size, mask 1: frame a comes back exactly; mask 0: frame b
    pmml::NetworkSize n{w, h, w, h};
    std::vector<float> g(size_t(w) * h * 2), m(size_t(w) * h, 1.f), fb(rgb.size(), 0.25f), out(rgb.size());
    for (int yy = 0; yy < h; ++yy)
        for (int xx = 0; xx < w; ++xx) {
            g[(size_t(yy) * w + xx) * 2] = 2.f * xx / (w - 1) - 1.f;
            g[(size_t(yy) * w + xx) * 2 + 1] = 2.f * yy / (h - 1) - 1.f;
        }
    const auto aff = pmml::gridAffine(w, h, n);
    pmml::detail::synthCpu(rgb.data(), fb.data(), w, h, g.data(), g.data(), m.data(), n, aff, 0.5f, 0.5f, out.data(), 2);
    double err = 0;
    for (size_t i = 0; i < out.size(); ++i) err = std::max(err, double(std::fabs(out[i] - rgb[i])));
    CHECK(err < 1e-4);
    std::fill(m.begin(), m.end(), 0.f);
    pmml::detail::synthCpu(rgb.data(), fb.data(), w, h, g.data(), g.data(), m.data(), n, aff, 1.f, 1.f, out.data(), 1);
    CHECK(std::fabs(out[100] - 0.25f) < 1e-5);
    // a grid displaced by +4 px in x scaled by 0.5 reads 2 px to the right
    for (int yy = 0; yy < h; ++yy)
        for (int xx = 0; xx < w; ++xx) g[(size_t(yy) * w + xx) * 2] = 2.f * (xx + 4) / (w - 1) - 1.f;
    std::fill(m.begin(), m.end(), 1.f);
    pmml::detail::synthCpu(rgb.data(), fb.data(), w, h, g.data(), g.data(), m.data(), n, aff, 0.5f, 0.5f, out.data(), 1);
    NEAR(out[size_t(10) * w + 20], rgb[size_t(10) * w + 22], 1e-4);
    // synth_line (anime round 5): identical to synth where there are no lines (smooth gradients, any mask)
    for (int yy = 0; yy < h; ++yy)
        for (int xx = 0; xx < w; ++xx) g[(size_t(yy) * w + xx) * 2] = 2.f * xx / (w - 1) - 1.f;
    const size_t P = size_t(w) * h;
    std::vector<float> ga(rgb.size()), gb(rgb.size()), o1(rgb.size()), o2(rgb.size());
    for (int c = 0; c < 3; ++c)
        for (int yy = 0; yy < h; ++yy)
            for (int xx = 0; xx < w; ++xx) { ga[c * P + size_t(yy) * w + xx] = 0.2f + 0.005f * xx; gb[c * P + size_t(yy) * w + xx] = 0.7f - 0.004f * yy; }
    std::fill(m.begin(), m.end(), 0.5f);
    pmml::detail::synthCpu(ga.data(), gb.data(), w, h, g.data(), g.data(), m.data(), n, aff, 1.f, 1.f, o1.data(), 1);
    pmml::detail::synthCpu(ga.data(), gb.data(), w, h, g.data(), g.data(), m.data(), n, aff, 1.f, 1.f, o2.data(), 1, true);
    double d = 0;
    for (size_t i = 0; i < o1.size(); ++i) d = std::max(d, double(std::fabs(o1[i] - o2[i])));
    CHECK(d < 1e-6);
    // a dark line in a at x = 20 and in b at x = 26 (a doubled line in the blend): with mask 0.6 the plain blend shows
    // two faint lines; synth_line one, nearly a's (smoothstep(0.35, 0.65, 0.6) = 0.94)
    std::fill(ga.begin(), ga.end(), 0.8f); std::fill(gb.begin(), gb.end(), 0.8f);
    for (int c = 0; c < 3; ++c)
        for (int yy = 0; yy < h; ++yy) { ga[c * P + size_t(yy) * w + 20] = 0.1f; gb[c * P + size_t(yy) * w + 26] = 0.1f; }
    std::fill(m.begin(), m.end(), 0.6f);
    pmml::detail::synthCpu(ga.data(), gb.data(), w, h, g.data(), g.data(), m.data(), n, aff, 1.f, 1.f, o1.data(), 1);
    pmml::detail::synthCpu(ga.data(), gb.data(), w, h, g.data(), g.data(), m.data(), n, aff, 1.f, 1.f, o2.data(), 1, true);
    const size_t at20 = size_t(24) * w + 20, at26 = size_t(24) * w + 26;
    CHECK(o1[at20] > 0.3f && o1[at26] > 0.45f);          // plain: 0.38 and 0.52, two faint lines
    CHECK(o2[at20] < 0.16f && o2[at26] > 0.7f);          // line: a's line (0.15), b's nearly gone (0.75)
    CHECK(std::fabs(o2[size_t(24) * w + 40] - 0.8f) < 1e-5);   // flat elsewhere untouched
}

// Anime upscalers (pmml/upscale.h): the model table agrees with scripts/anime-models-pin.json; missing files are named.
// With PMML_TEST_RUNTIME (a runtime folder with ort/core) and PMML_TEST_GRAPHS (make_graphs.py output whose anime-sr
// folder holds the fetched weights) every model also runs on the CPU: output size, and a reference picture (flat
// areas stay flat; a smooth gradient stays within a few codes of the source at the same place), 8- and 10-bit, YUV
// and RGBA8.
LOGIC_MODULE(upscaleTable) {
#ifdef PMML_PIN_FILE
    const std::string pin = pmml::detail::readText(PMML_PIN_FILE);
    CHECK(!pin.empty());
    for (const auto& m : pmml::upscaleModels()) {
        CHECK(pin.find(std::string("\"id\": \"") + m.id + "\"") != std::string::npos);
        CHECK(pin.find(std::string("\"file\": \"") + m.file + "\"") != std::string::npos);
        CHECK(pin.find(std::string("\"graph\": \"") + m.graph + "\"") != std::string::npos);
        CHECK(m.scale == 2 || m.scale == 4);
    }
#endif
    CHECK(pmml::findUpscaleModel("artcnn-c4f32") && pmml::findUpscaleModel("cunny-fast") && pmml::findUpscaleModel("animesr-v2"));
    CHECK(!pmml::findUpscaleModel("apisr"));
    pmml::UpscaleOptions o;
    o.graphsDir = "no-such-folder";
    o.model = "cunny-fast";
    CHECK(pmml::upscaleFilesMissing(o).find("CuNNy-fast-NVL.pickle") != std::string::npos);
    std::string err;
    o.backend.runtime = "ncnn";
    CHECK(!pmml::Upscaler::create(o, &err) && !err.empty());
}

// VFG-EMA (third_party/vfg-ema32): the flow geometry and the weight container parser on malformed input
namespace vfgema_test {
using veyra::pipeline::amd_vfg_detail::FgxTensor;
struct Container {
    std::vector<uint8_t> b;
    void u32(uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i))); }
    void u64(uint64_t v) { for (int i = 0; i < 8; ++i) b.push_back(uint8_t(v >> (8 * i))); }
    explicit Container(uint32_t count, uint32_t version = 1, size_t junk = 40) {
        b.assign(junk, 0x5a);   // the table sits somewhere inside a library
        for (char c : std::string("FGXEMA32")) b.push_back(uint8_t(c));
        u32(version); u32(count);
    }
    // one tensor: 84-byte header (name length, ndim, 8 dims, dtype, byte count), the name, the payload
    void tensor(const std::string& name, std::vector<uint64_t> dims, uint32_t dtype = 2, int64_t nbytes = -1, uint16_t fill = 0x3c00) {
        uint64_t n = 1;
        for (auto d : dims) n *= d;
        const uint64_t bytes = nbytes < 0 ? n * 2 : uint64_t(nbytes);
        u32(uint32_t(name.size())); u32(uint32_t(dims.size()));
        for (size_t i = 0; i < 8; ++i) u64(i < dims.size() ? dims[i] : 0);
        u32(dtype); u64(bytes);
        b.insert(b.end(), name.begin(), name.end());
        for (uint64_t i = 0; i < bytes / 2; ++i) { b.push_back(uint8_t(fill)); b.push_back(uint8_t(fill >> 8)); }
    }
    bool parse(std::unordered_map<std::string, FgxTensor>* w, std::string* e) const {
        return veyra::pipeline::amd_vfg_detail::parseFgxEma32Container(b.data(), b.size(), *w, *e);
    }
};
}   // namespace vfgema_test

LOGIC_MODULE(vfgEma32) {
    using namespace veyra::pipeline::amd_vfg_detail;
    using vfgema_test::Container;
    // geometry: the short side scaled to the target, rounded, padded to 32 and centred
    auto g = computeFgxFlowGeometry(1920, 1080, 540);
    CHECK(g.flowW == 960 && g.flowH == 540 && g.padW == 960 && g.padH == 544 && g.padT == 2 && g.padB == 2 && g.padL == 0 && g.padR == 0);
    g = computeFgxFlowGeometry(3840, 2160, 540);
    CHECK(g.flowW == 960 && g.flowH == 540 && g.padH == 544);
    g = computeFgxFlowGeometry(1920, 1080, 384);
    CHECK(g.flowW == 683 && g.flowH == 384 && g.padW == 704 && g.padH == 384 && g.padL == 10 && g.padR == 11 && g.padT == 0);
    g = computeFgxFlowGeometry(1280, 720, 1080);   // never enlarged
    CHECK(g.flowW == 1280 && g.flowH == 720 && g.padW == 1280 && g.padH == 736 && g.padT == 8 && g.padB == 8);
    g = computeFgxFlowGeometry(16, 16, 540);       // at least 32
    CHECK(g.flowW == 32 && g.flowH == 32 && g.padW == 32);

    std::unordered_map<std::string, FgxTensor> w;
    std::string e;
    // a well-formed table: 200 used tensors; the CUTLASS duplicates and unet.* are skipped
    Container ok(203);
    for (int i = 0; i < 200; ++i) ok.tensor("t" + std::to_string(i), {2, 3});
    ok.tensor("t0.__fgx_packed", {4});
    ok.tensor("unet.x", {1}, 7);   // another dtype: skipped before the dtype check
    ok.tensor("t200", {1, 1, 2, 2}, 2, -1, 0x4000);
    CHECK(ok.parse(&w, &e) && w.size() == 201 && w.count("t0.__fgx_packed") == 0 && w.count("unet.x") == 0);
    CHECK(w.count("t200") && w["t200"].dims == std::vector<int64_t>({1, 1, 2, 2}) && w["t200"].fp16.size() == 4 && w["t200"].fp16[3] == 0x4000);
    // malformed: each must fail with an error and leave no weights
    auto bad = [&](const Container& c, const char* what) {
        w.clear(); e.clear();
        const bool r = c.parse(&w, &e);
        CHECK(!r && w.empty() && !e.empty());
        if (r) std::printf("  vfgEma32: %s parsed\n", what);
    };
    { Container c(0); c.b.erase(c.b.begin() + 40, c.b.begin() + 48); c.b.resize(64, 0); bad(c, "no magic"); }
    { Container c(1, 2); c.tensor("a", {1}); bad(c, "version 2"); }
    { Container c(0); c.b.resize(64, 0); bad(c, "count 0"); }
    { Container c(5000); c.b.resize(64, 0); bad(c, "count 5000"); }
    { Container c(1); c.tensor("a", {2}); c.b.resize(c.b.size() - 50); bad(c, "truncated header"); }
    { Container c(1); c.tensor("a", {2}); c.b.resize(c.b.size() - 2); bad(c, "truncated payload"); }
    { Container c(1); c.tensor("", {1}); bad(c, "empty name"); }
    { Container c(1); c.tensor("a", {1, 1, 1, 1, 1, 1, 1, 1, 1}); bad(c, "9 dims"); }
    { Container c(1); c.tensor("a", {2}, 1); bad(c, "fp32 dtype"); }
    { Container c(1); c.tensor("a", {3}, 2, 5); c.b.push_back(0); bad(c, "odd byte count"); }
    { Container c(1); c.tensor("a", {3}, 2, 4); bad(c, "shape larger than payload"); }
    { Container c(1); c.tensor("a", {0, 2}, 2, 0); bad(c, "zero dim"); }
    { Container c(1); c.tensor("a", {}, 2, 2); bad(c, "no dims"); }
    { Container c(2); c.tensor("a", {1}); c.tensor("a", {1}); bad(c, "duplicate"); }
    { Container c(10); for (int i = 0; i < 10; ++i) c.tensor("t" + std::to_string(i), {1}); bad(c, "incomplete set"); }
    { Container c(1); c.tensor("a", {uint64_t(1) << 62, 4}, 2, 2); bad(c, "dim overflow"); }
    CHECK(!parseFgxEma32Container(nullptr, 0, w, e));
    // the builders fail cleanly on a table without the network's tensors
    w.clear();
    std::vector<uint8_t> bytes;
    e.clear();
    CHECK(!buildFgxEma32BackboneOnnx(w, 544, 960, bytes, e) && e.find("Missing FGXEMA32 tensor") != std::string::npos);
    e.clear();
    CHECK(!buildFgxEma32FlowHeadOnnx(w, 544, 960, bytes, e) && e.find("Missing FGXEMA32 tensor") != std::string::npos);
}

// VFG-EMA golden graphs: the builders must give the same bytes on every compiler and OS. A synthetic table of the real
// layout (tests/unit/vfg_ema32_layout.inc, names + shapes only) runs everywhere; PMML_TEST_VFG_WEIGHTS=<the library>
// checks the real graphs too (the pinned 1.2.0 library's table)
LOGIC_MODULE(vfgEma32Golden) {
    using namespace veyra::pipeline::amd_vfg_detail;
    CHECK(pmml::sha256Hex("", 0) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(pmml::sha256Hex("abc", 3) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    const char* m56 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    CHECK(pmml::sha256Hex(m56, 56) == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    static const std::pair<const char*, std::vector<int64_t>> layout[] = {
#include "vfg_ema32_layout.inc"
    };
    std::unordered_map<std::string, FgxTensor> w;
    uint32_t seed = 1;
    for (const auto& t : layout) {
        FgxTensor& x = w[t.first];
        x.dims = t.second;
        size_t n = 1;
        for (auto d : t.second) n *= size_t(d);
        x.fp16.resize(n);
        for (auto& v : x.fp16) { seed = seed * 1664525u + 1013904223u; v = uint16_t(0x2000u | ((seed >> 16) & 0x0fffu) | ((seed >> 4) & 0x8000u)); }
    }
    struct Golden { uint32_t padW, padH; const char *backbone, *flowhead; };
    auto check = [&](const std::unordered_map<std::string, FgxTensor>& table, const Golden& g, const char* what) {
        std::vector<uint8_t> b;
        std::string e;
        const bool okB = buildFgxEma32BackboneOnnx(table, g.padH, g.padW, b, e);
        const std::string hb = okB ? pmml::sha256Hex(b.data(), b.size()) : e;
        const bool okF = buildFgxEma32FlowHeadOnnx(table, g.padH, g.padW, b, e);
        const std::string hf = okF ? pmml::sha256Hex(b.data(), b.size()) : e;
        CHECK(hb == g.backbone && hf == g.flowhead);
        if (hb != g.backbone || hf != g.flowhead) std::printf("  %s %ux%u: backbone %s flowhead %s\n", what, g.padW, g.padH, hb.c_str(), hf.c_str());
    };
    static const Golden synthetic[] = {
        {960, 544, "9a8784aaf8cc76f981df25b8180df26176fd3b27963f7b14be56fd5e4ea757d7", "35f4f1e054f615f7c85c21dab56128c79741e69260f2c2f35cf7c5d6001f1890"},
        {704, 384, "8301457b75e39b40c25a38c7278c340994a99384785d0640cb2fba00116549ca", "8680ab335e0f7c4b0f70c288eb0d9a6a93f38e36d4777aeb18891194ff02ad6f"},
    };
    for (const auto& g : synthetic) check(w, g, "synthetic");
    // A3: the tanh-formula GELU: no com.microsoft domain or FastGelu anywhere, its own golden
    {
        FgxBuildOptions tanhOpt;
        tanhOpt.tanhGelu = true;
        std::vector<uint8_t> b;
        std::string e;
        CHECK(buildFgxEma32BackboneOnnx(w, 544, 960, tanhOpt, b, e));
        const std::string s(b.begin(), b.end());
        CHECK(s.find("com.microsoft") == std::string::npos && s.find("FastGelu") == std::string::npos && s.find("Tanh") != std::string::npos);
        const std::string h = pmml::sha256Hex(b.data(), b.size());
        CHECK(h == "06d293a76d6e6ebfbc3a5bb4c60c586fd45871c8eca2fee1095a58fd29ca53c5");
        if (h != "06d293a76d6e6ebfbc3a5bb4c60c586fd45871c8eca2fee1095a58fd29ca53c5") std::printf("  synthetic tanh-gelu 960x544 backbone %s\n", h.c_str());
        CHECK(buildFgxGeluProbeOnnx(tanhOpt, 16, b) && std::string(b.begin(), b.end()).find("com.microsoft") == std::string::npos);
        CHECK(buildFgxGeluProbeOnnx(FgxBuildOptions{}, 16, b) && std::string(b.begin(), b.end()).find("com.microsoft") != std::string::npos);
    }
    // A4: the Gather warp: no GridSample in the flow head or the merge graph (MIGraphX has none), GatherElements instead
    {
        FgxBuildOptions g;
        g.gatherWarp = true;
        std::vector<uint8_t> b;
        std::string e;
        CHECK(buildFgxEma32FlowHeadOnnx(w, 384, 704, g, b, e));
        std::string s(b.begin(), b.end());
        CHECK(s.find("GridSample") == std::string::npos && s.find("GatherElements") != std::string::npos);
        CHECK(buildFgxEma32FlowHeadOnnx(w, 384, 704, FgxBuildOptions{}, b, e) && std::string(b.begin(), b.end()).find("GridSample") != std::string::npos);
        // A5: fp32: the same backbone with every FP16 weight as FP32 (about twice the bytes); the default bytes unchanged
        std::vector<uint8_t> b16, b32;
        FgxBuildOptions f32;
        f32.fp32 = true;
        CHECK(buildFgxEma32BackboneOnnx(w, 384, 704, FgxBuildOptions{}, b16, e) && buildFgxEma32BackboneOnnx(w, 384, 704, f32, b32, e));
        CHECK(b32.size() > b16.size() * 18 / 10 && pmml::sha256Hex(b16.data(), b16.size()) == "8301457b75e39b40c25a38c7278c340994a99384785d0640cb2fba00116549ca");
        const auto geo = computeFgxFlowGeometry(1280, 720, 384);
        CHECK(buildFgxMergeOnnx(geo, true, g, b, e));
        s.assign(b.begin(), b.end());
        CHECK(s.find("GridSample") == std::string::npos && s.find("GatherElements") != std::string::npos);
    }
    const char* lib = std::getenv("PMML_TEST_VFG_WEIGHTS");
    if (!lib || !*lib) { std::printf("vfg-ema golden: real weights skipped (PMML_TEST_VFG_WEIGHTS not set)\n"); return; }
    std::string e;
    CHECK(loadFgxEma32Weights(pm::stored::Path(lib), w, e) && w.size() == 226);
    static const Golden real[] = {   // 1080p and 4K at 540 (the same network size), 1080p at 384
        {960, 544, "7a7284f81b4c183ca71853c77b2e120f49ade48fbcb56c23c34f969e8ea227db", "3e463d465df234ea8dded117aee26fa547e304bea401aae2baa8d9401465a7cf"},
        {704, 384, "8221e9483e5f004db60dae2c227861ccd6b72f0fa60d070396f77125c31312d4", "0e703a0c5814af790c2ad3b0c8ed3a8a7a18d821c91188438ab69b16b77eb052"},
    };
    for (const auto& g : real) check(w, g, "real");
}

LOGIC_MODULE(upscaleRun) {
    const char* rt = std::getenv("PMML_TEST_RUNTIME");
    const char* graphs = std::getenv("PMML_TEST_GRAPHS");
    if (!rt || !graphs || !*rt || !*graphs) { std::printf("upscale run: skipped (PMML_TEST_RUNTIME / PMML_TEST_GRAPHS not set)\n"); return; }
    const int w = 64, h = 48;
    // PMML_TEST_BACKEND (e.g. ort:core:trt-rtx:0, ort:directml:dml:0): a GPU EP for every case (one ORT flavor a process);
    // pushcore's RGBA8 route must then land every node of its three graphs on that EP (a CPU EP node stalled DVD sizes
    // for 20 s a frame under TensorRT-RTX)
    const char* gpu = std::getenv("PMML_TEST_BACKEND");
    pmml::Backend backend;
    const bool onGpu = gpu && *gpu;
    const bool parsed = !onGpu || pmml::Backend::parse(gpu, &backend);
    CHECK_MSG(parsed, "PMML_TEST_BACKEND %s", gpu);
    if (!parsed) return;
    // PMML_TEST_SKIP_MISSING=1: a model whose weights were not fetched is skipped (CI fetches the GitHub-hosted ones only)
    const char* skipMissing = std::getenv("PMML_TEST_SKIP_MISSING");
    for (const auto& m : pmml::upscaleModels()) {
        if (skipMissing && std::string(skipMissing) == "1") {
            pmml::UpscaleOptions q;
            q.graphsDir = graphs; q.model = m.id;
            if (pmml::upscaleFilesMissing(q).find(m.file) != std::string::npos) { std::printf("upscale %s: skipped (weights not fetched)\n", m.id); continue; }
        }
        for (int bits : {8, 10}) {
            pmml::UpscaleOptions o;
            o.runtimeDir = rt; o.graphsDir = graphs; o.model = m.id; o.width = w; o.height = h;
            if (onGpu) o.backend = backend;
            o.colour = pmml::Colour::limited(bits);
            std::string err;
            auto up = pmml::Upscaler::create(o, &err);
            CHECK_MSG(up, "upscale %s %d-bit: %s", m.id, bits, err.c_str());
            if (!up) continue;
            CHECK(up->outWidth() == w * m.scale && up->outHeight() == h * m.scale);
            if (onGpu) CHECK(up->describe().find("SLOW:") == std::string::npos);   // Kodi's own engine / VapourSynth route
            // left half flat grey, right half a smooth horizontal ramp; chroma neutral
            const int sh = bits - 8;
            std::vector<uint16_t> y(size_t(w) * h), u(size_t(w / 2) * (h / 2), uint16_t(128 << sh)), v(u);
            for (int yy = 0; yy < h; ++yy)
                for (int xx = 0; xx < w; ++xx) y[size_t(yy) * w + xx] = uint16_t((xx < w / 2 ? 120 : 60 + 3 * (xx - w / 2)) << sh);
            const int ow = up->outWidth(), oh = up->outHeight();
            std::vector<uint16_t> oy(size_t(ow) * oh), ou(size_t(ow / 2) * (oh / 2)), ov(ou);
            pmml::Frame in; in.plane[0] = y.data(); in.plane[1] = u.data(); in.plane[2] = v.data(); in.stride[0] = w; in.stride[1] = in.stride[2] = w / 2;
            pmml::OutFrame out; out.plane[0] = oy.data(); out.plane[1] = ou.data(); out.plane[2] = ov.data(); out.stride[0] = ow; out.stride[1] = out.stride[2] = ow / 2;
            bool ok = true;
            for (int rep = 0; rep < (std::string(m.kind) == "animesr" ? 3 : 1) && ok; ++rep) ok = up->run(in, out, &err);   // recurrent: settles
            CHECK_MSG(ok, "upscale run %s: %s", m.id, err.c_str());
            if (!ok) continue;
            double flat = 0, ramp = 0;
            const int s = m.scale;
            for (int yy = 4 * s; yy < oh - 4 * s; ++yy)
                for (int xx = 4 * s; xx < ow - 4 * s; ++xx) {
                    const double got = oy[size_t(yy) * ow + xx] / double(1 << sh);
                    const int sx = xx / s;
                    if (sx < w / 2 - 4) flat = std::max(flat, std::fabs(got - 120));
                    else if (sx > w / 2 + 4) ramp = std::max(ramp, std::fabs(got - (60 + 3 * ((xx + 0.5) / s - 0.5 - w / 2))));
                }
            double chroma = 0;
            for (size_t i = 0; i < ou.size(); ++i) chroma = std::max(chroma, std::fabs(ou[i] / double(1 << sh) - 128));
            std::printf("upscale %-16s %2d-bit %dx%d -> %dx%d: flat max %.2f, ramp max %.2f, chroma max %.2f codes (8-bit scale)\n", m.id, bits, w, h, ow, oh, flat, ramp, chroma);
            // AnimeSR v2 is a restoration GAN: it redraws a little even on flat colour (measured 3.5-4 codes, CPU EP)
            const double tol = std::string(m.kind) == "animesr" ? 6.0 : 3.0;
            CHECK(flat <= tol);
            CHECK(ramp <= 8.0);
            CHECK(chroma <= tol);
        }
        // RGBA8 to a caller's size (pushcore's route)
        pmml::UpscaleOptions o;
        o.runtimeDir = rt; o.graphsDir = graphs; o.model = m.id; o.io = pmml::UpscaleIo::Rgba8; o.width = w; o.height = h; o.outWidth = 150; o.outHeight = 100;
        o.inPitchPx = 72; o.outPitchPx = 160;   // D3D12-style padded rows (the zero-copy layout): cropped in, padded out
        if (onGpu) o.backend = backend;
        std::string err;
        auto up = pmml::Upscaler::create(o, &err);
        CHECK_MSG(up, "upscale rgba8 %s: %s", m.id, err.c_str());
        if (!up) continue;
        if (onGpu) {
            std::printf("upscale %-16s rgba8 on %s: %s\n", m.id, gpu, up->describe().c_str());
            CHECK(up->describe().find("SLOW:") == std::string::npos);
        }
        CHECK(up->outWidth() == 150 && up->outHeight() == 100);
        std::vector<uint8_t> src(size_t(72) * 4 * h), dst(size_t(160) * 4 * 100, 7);
        for (size_t i = 0; i < src.size(); i += 4) { src[i] = 200; src[i + 1] = 100; src[i + 2] = 50; src[i + 3] = 255; }
        for (int yy = 0; yy < h; ++yy) for (int xx = w; xx < 72; ++xx) src[size_t(yy) * 288 + xx * 4] = 0;   // the pad columns must not leak in
        CHECK(up->runRgba(src.data(), 72 * 4, dst.data(), 160 * 4, &err));
        double e = 0;
        for (int yy = 10; yy < 90; ++yy)
            for (int xx = 10; xx < 140; ++xx)
                for (int c = 0; c < 3; ++c) e = std::max(e, std::fabs(double(dst[size_t(yy) * 640 + xx * 4 + c]) - double(src[size_t(c)])));
        std::printf("upscale %-16s rgba8 %dx%d -> 150x100: flat colour max %.0f\n", m.id, w, h, e);
        CHECK(e <= (std::string(m.kind) == "animesr" ? 6 : 3));
        CHECK(dst[size_t(50) * 640 + 150 * 4] == 0);   // the graph pads the rows to the pitch
    }
}

// the plugin EP device filter: the documented name, the registration name, neither (the TensorRT-RTX regression)
LOGIC_MODULE(epNames) {
    using pmml::detail::epDeviceMatches;
    CHECK(epDeviceMatches("NvTensorRTRTXExecutionProvider", "NvTensorRTRTXExecutionProvider", "trt-rtx"));
    CHECK(epDeviceMatches("trt-rtx", "NvTensorRTRTXExecutionProvider", "trt-rtx"));   // ORT 1.30 + EP 0.5.0 / 0.5.1
    CHECK(!epDeviceMatches("CPUExecutionProvider", "NvTensorRTRTXExecutionProvider", "trt-rtx"));
    CHECK(!epDeviceMatches("qnn", "NvTensorRTRTXExecutionProvider", "trt-rtx"));
    CHECK(!epDeviceMatches("trt-rtx", "NvTensorRTRTXExecutionProvider", ""));
    CHECK(!epDeviceMatches(nullptr, "NvTensorRTRTXExecutionProvider", "trt-rtx") && !epDeviceMatches("", "", ""));
}

// the Rgba8 binding's size: whole rows, the last one too (F-T2c: 720x480 under TensorRT-RTX)
LOGIC_MODULE(rgbaBytes) {
    // a D3D12 copyable footprint of 720x480 RGBA8: pitch 3072 bytes (768 px), total = 479 whole rows + one row of the width
    const size_t footprintTotal = size_t(3072) * 479 + 720 * 4;
    CHECK(pmml::rgbaTensorBytes(768, 480) == size_t(768) * 480 * 4);
    CHECK(pmml::rgbaTensorBytes(768, 480) > footprintTotal);           // the footprint's total alone is too small
    CHECK(pmml::rgbaTensorBytes(1920, 1080) == size_t(7680) * 1080);   // pitch = width: the two agree (why 1080p worked)
}

// P717: the gate's flow split (bias in full-res px at the probe's scale, noise in network px) on synthetic flow pairs
LOGIC_MODULE(vfgGateSplit) {
    const int ch = 8, plane = 64;
    std::vector<float> ref(size_t(ch) * plane);
    for (size_t i = 0; i < ref.size(); ++i) ref[i] = 0.5f * float(i % 13) - 3.f;
    auto with = [&](double biasX, double alt) {   // x channels + biasX; every pixel +-alt (mean 0 per axis)
        std::vector<float> f = ref;
        for (int c = 0; c < ch; ++c)
            for (int i = 0; i < plane; ++i) f[size_t(c) * plane + i] += float((c % 2 == 0 ? biasX : 0.0) + (i % 2 ? alt : -alt));
        return f;
    };
    double b = 0, n = 0;
    const double s1080 = pmml::vfgEmaFullResPerNetPx(1920, 1080, "vfg384"), s2160 = pmml::vfgEmaFullResPerNetPx(3840, 2160, "vfg384");
    const double s448 = pmml::vfgEmaFullResPerNetPx(1920, 1080, "vfg448");
    NEAR(s1080, 1080.0 / 384, 0.01);
    NEAR(s2160, 2160.0 / 384, 0.01);
    NEAR(s448, 1080.0 / 448, 0.01);
    CHECK(pmml::vfgEmaFullResPerNetPx(640, 360, "vfg448") == 1.0);   // never enlarged
    CHECK(pmml::vfgEmaFullResPerNetPx(1920, 1080, "quality") == 0);
    // pure bias 0.02 network px: passes at 1080p (vfg448 0.048, vfg384 0.056 full-res px), fails at 2160p (0.1125)
    pmml::vfgEmaFlowSplit(with(0.02, 0), ref, ch, &b, &n);
    NEAR(b, 0.02, 1e-6);
    NEAR(n, 0, 1e-5);
    CHECK(pmml::vfgEmaGateFlowOk(b, n, s448) && pmml::vfgEmaGateFlowOk(b, n, s1080) && !pmml::vfgEmaGateFlowOk(b, n, s2160));
    pmml::vfgEmaFlowSplit(with(0.07, 0), ref, ch, &b, &n);   // over the limit even at 1 full-res px per network px (the gate's own check)
    CHECK(!pmml::vfgEmaGateFlowOk(b, n, 1.0));
    // pure noise 0.06 network px: fails the noise term, passes the bias term
    pmml::vfgEmaFlowSplit(with(0, 0.06), ref, ch, &b, &n);
    NEAR(b, 0, 1e-6);
    NEAR(n, 0.06, 1e-5);
    CHECK(!pmml::vfgEmaGateFlowOk(b, n, 1.0));
    // the WebGPU-padded-like case: 0.018 rms, mean 0 -> passes at every scale
    pmml::vfgEmaFlowSplit(with(0, 0.018), ref, ch, &b, &n);
    NEAR(n, 0.018, 1e-5);
    CHECK(pmml::vfgEmaGateFlowOk(b, n, s2160));
    // P722 identity: ref against itself -> exactly 0 / 0
    pmml::vfgEmaFlowSplit(ref, ref, ch, &b, &n);
    CHECK(b == 0 && n == 0);
    // P722 opposite shifts per warp: warp 0 x +0.07, warp 1 x -0.07 -> bias 0.07 (the axis mean alone would be 0),
    // noise 0.035 (under 0.05): fails at scale 1 on the bias term alone
    {
        auto f = ref;
        for (int i = 0; i < plane; ++i) { f[size_t(0) * plane + i] += 0.07f; f[size_t(2) * plane + i] -= 0.07f; }
        pmml::vfgEmaFlowSplit(f, ref, ch, &b, &n);
        NEAR(b, 0.07, 1e-6);
        NEAR(n, 0.035, 1e-5);
        CHECK(!pmml::vfgEmaGateFlowOk(b, n, 1.0) && pmml::vfgEmaGateFlowOk(0.0, n, 1.0));
    }
    // NaN (in a y channel) and a size mismatch fail
    auto bad = ref;
    bad[size_t(3) * plane + 5] = std::numeric_limits<float>::quiet_NaN();
    pmml::vfgEmaFlowSplit(bad, ref, ch, &b, &n);
    CHECK(!pmml::vfgEmaGateFlowOk(b, n, 1.0));
    bad.pop_back();
    pmml::vfgEmaFlowSplit(bad, ref, ch, &b, &n);
    CHECK(!pmml::vfgEmaGateFlowOk(b, n, 1.0));
}

// P1 (DML-1b): the ML runtime pick (installed folders x flavor -> pair) and the per-flavor process latch (fake loader)
LOGIC_MODULE(mlRuntime) {
    namespace fs = std::filesystem;
    const fs::path base = fs::temp_directory_path() / "pmml-rt", app = base / "app", pm = base / "pmml", ov = base / "ov";
    const fs::path rt = app / "runtime", comp = app / "runtime_local" / "components";
    pmml::RuntimeRoots roots{{ov, "relative"}, pm, app};
    const std::vector<fs::path> dirs{ov, pm / "ort" / "directml", rt / "amd-vfg", rt / "vfg-dml", rt / "nvidia-vfg", comp / "amd-vfg",
                                     comp / "rife", rt / "rife", rt / "experimental" / "pushflow", pm / "ort" / "core"};
    struct Row { const char* flavor; std::vector<int> installed; int dmlDir, ortDir; const char* intent; };   // -1 = none; indexes into dirs
    const Row rows[] = {
        {"directml", {}, -1, -1, "nothing installed: no runtime"},
        {"directml", {9}, -1, -1, "a core runtime never serves directml"},
        {"core", {1, 3, 8}, -1, -1, "core: never a DirectML folder"},
        {"core", {1, 9}, -1, 9, "core: pmml ort/core"},
        // the whole directml order, one rank per row: with dirs[k..8] installed, dirs[k] wins (override, pmml ort/directml,
        // runtime/{amd-vfg,vfg-dml,nvidia-vfg}, components/amd-vfg, components/rife, runtime/rife, PushFlow last)
        {"directml", {0, 1, 2, 3, 4, 5, 6, 7, 8}, 0, 0, "rank 0: the override (a relative one is ignored)"},
        {"directml", {1, 2, 3, 4, 5, 6, 7, 8}, 1, 1, "rank 1: pmml ort/directml"},
        {"directml", {2, 3, 4, 5, 6, 7, 8}, 2, 2, "rank 2: runtime/amd-vfg"},
        {"directml", {3, 4, 5, 6, 7, 8}, 3, 3, "rank 3: runtime/vfg-dml"},
        {"directml", {4, 5, 6, 7, 8}, 4, 4, "rank 4: runtime/nvidia-vfg"},
        {"directml", {5, 6, 7, 8}, 5, 5, "rank 5: components/amd-vfg"},
        {"directml", {6, 7, 8}, 6, 6, "rank 6: components/rife"},
        {"directml", {7, 8}, 7, 7, "rank 7: runtime/rife"},
        {"directml", {8}, 8, 8, "rank 8: PushFlow's folder last"},
    };
    for (const Row& r : rows) {
        std::vector<fs::path> files;
        for (int i : r.installed) files.push_back(dirs[size_t(i)] / "DirectML.dll"), files.push_back(dirs[size_t(i)] / pmml::ortFileName());
        const auto exists = [&](const fs::path& f) { return std::find(files.begin(), files.end(), f) != files.end(); };
        const pmml::RuntimePair p = pmml::pickMlRuntime(r.flavor, roots, exists);
        const bool ok = p.ort == (r.ortDir < 0 ? fs::path() : dirs[size_t(r.ortDir)] / pmml::ortFileName()) &&
                        p.dml == (r.dmlDir < 0 ? fs::path() : dirs[size_t(r.dmlDir)] / "DirectML.dll");
        CHECK_MSG(ok, "ml runtime row: %s (got %s)", r.intent, p.origin.c_str());
    }
    // half a pair is skipped as a whole (never mixed); the versioned RIFE pair is one candidate
    const auto only = [](std::vector<fs::path> f) { return [f](const fs::path& x) { return std::find(f.begin(), f.end(), x) != f.end(); }; };
    CHECK(pmml::pickMlRuntime("directml", roots, only({rt / "vfg-dml" / "DirectML.dll", dirs[8] / "DirectML.dll", dirs[8] / pmml::ortFileName()})).ort.parent_path() == dirs[8]);
    CHECK(pmml::pickMlRuntime("directml", roots, only({comp / "rife" / "dml-1.15.4" / "DirectML.dll", comp / "rife" / "ort-1.24.4" / pmml::ortFileName()})).ort.parent_path() == comp / "rife" / "ort-1.24.4");
    // the latch (fake process): the second acquire of a flavor, with another folder installed first, returns the first handle and
    // loads nothing; a loaded DirectML.dll is reused; core next to directml is its own load (per-flavor rule)
    std::vector<std::pair<fs::path, void*>> proc;
    int loads = 0;
    const auto all = only({dirs[3] / "DirectML.dll", dirs[3] / pmml::ortFileName(), dirs[1] / "DirectML.dll", dirs[1] / pmml::ortFileName(), dirs[9] / pmml::ortFileName()});
    const pmml::MlLoader fake{
        [&](const std::wstring& n) { std::vector<std::pair<fs::path, void*>> v; for (auto& x : proc) if (x.first.filename() == n) v.push_back(x); return v; },
        [&](const fs::path& f) { ++loads; proc.push_back({f, reinterpret_cast<void*>(proc.size() + 1)}); return proc.back().second; },
        [&](void* h, bool dml) { for (auto& x : proc) if (x.second == h) return (x.first.parent_path().filename() != "core") == dml; return false; },
        all};
    std::string err;
    pmml::RuntimeRoots vfgFirst{{}, {}, app};
    const pmml::MlRuntime a = pmml::acquireMlRuntime("directml", vfgFirst, &err, fake);
    const pmml::MlRuntime b = pmml::acquireMlRuntime("directml", roots, &err, fake);   // pmml ort\directml would now be picked
    CHECK(a.ort && a.ort == b.ort && a.dml && a.dml == b.dml && loads == 2 && a.pair.dml == dirs[3] / "DirectML.dll" && b.pair.dml == a.pair.dml);
    const pmml::MlRuntime c = pmml::acquireMlRuntime("core", roots, &err, fake);
    CHECK(c.ort && c.ort != a.ort && loads == 3 && c.pair.ort == dirs[9] / pmml::ortFileName());
    // a DirectML ONNX Runtime another module loaded without its DirectML.dll: the one beside it is loaded (never an empty pair.dml)
    proc = {{dirs[1] / pmml::ortFileName(), reinterpret_cast<void*>(99)}}, loads = 0;
    const pmml::MlRuntime d = pmml::acquireMlRuntime("directml", roots, &err, fake);
    CHECK(d.ort == reinterpret_cast<void*>(99) && d.dml && loads == 1 && d.pair.dml == dirs[1] / "DirectML.dll");
    // pm::MlRuntimeFolder's order (pure overload on temp folders: a set env authoritative, stored value, <dir>\pmml walking up, data roots;
    // usable = holds one of the host's marks)
    std::error_code ec;
    const fs::path f = base / "folder", env = f / "env", bare = f / "bare", walk = f / "w" / "pmml", data = f / "data", from = f / "w" / "a" / "core" / "m.dll";
    for (const fs::path& d : {env, walk, data}) fs::create_directories(d / "ort" / "core", ec), std::fclose(std::fopen((d / "ort" / "core" / pmml::ortFileName()).string().c_str(), "wb"));
    fs::create_directories(bare / "ort", ec), fs::create_directories(f / "w" / "a" / "pmml" / "ort" / "directml", ec);
    const fs::path graphs = f / "g";   // an ncnn / webgpu runtime: pmml's graphs, no ONNX Runtime
    fs::create_directories(graphs / "graphs", ec), std::fclose(std::fopen((graphs / "graphs" / "synth-yuv.onnx").string().c_str(), "wb"));
    const pm::MlMarks ort = pm::OrtMarks(), g = pm::GraphMarks();   // the default check; the ncnn / webgpu hosts' check
    struct FolderRow { fs::path env, reg, from, want; const pm::MlMarks& marks; const char* intent; };
    for (const FolderRow& r : {FolderRow{env, {}, from, env, ort, "PMML_RUNTIME wins over the walk"},
                               FolderRow{bare, env, from, {}, ort, "a set PMML_RUNTIME without a runtime means none (no fall-through)"},
                               FolderRow{{}, bare, from, walk, ort, "a stored folder without ort/core|directml is skipped; <dir>/pmml found walking up"},
                               FolderRow{{}, {}, f / "x.dll", data, ort, "the data root last"},
                               FolderRow{{}, graphs, from, graphs, g, "a folder without ONNX Runtime is usable for a host whose check is its graphs"},
                               FolderRow{{}, graphs, f / "x.dll", data, ort, "... and skipped by the ONNX Runtime check"},
                               FolderRow{env, graphs, from, {}, g, "a set PMML_RUNTIME failing the host's check means none"}}) {
        const fs::path got = pm::MlRuntimeFolder(r.env, r.reg, r.from, {data}, r.marks);
        CHECK_MSG(got == r.want, "ml runtime folder row: %s (got %s)", r.intent, got.string().c_str());
    }
    CHECK_MSG(pm::InstalledFolder("ort", f / "w" / "pmml" / "mpv-native" / "m.dll", {data}, {fs::path("core") / pmml::ortFileName()}) == walk / "ort", "any part of an install in a folder of its own is found from a module beside it");
    fs::remove_all(f, ec);
}
