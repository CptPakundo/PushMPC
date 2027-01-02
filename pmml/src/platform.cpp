// SPDX-License-Identifier: GPL-3.0-or-later
#include "internal.h"
#include "../../platform/os/stay_loaded.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include <cstdlib>

namespace pmml {
namespace detail {

Library::~Library() {
    // Never unloaded: ONNX Runtime and its EPs keep threads and static state alive until the process ends.
}

bool Library::open(const std::string& path, std::string* err) {
#ifdef _WIN32
    HMODULE h = LoadLibraryExW(pm::stored::Path(path).make_preferred().c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!h) { if (err) *err = "cannot load " + path + " (error " + std::to_string(GetLastError()) + ")"; return false; }
    handle_ = h;
#else
    void* h = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!h) { if (err) { const char* e = dlerror(); *err = "cannot load " + path + ": " + (e ? e : "?"); } return false; }
    handle_ = h;
#endif
    return true;
}

void* Library::symbol(const char* name) const {
    if (!handle_) return nullptr;
#ifdef _WIN32
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(handle_), name));
#else
    return dlsym(handle_, name);
#endif
}

const char* ortLibraryName() {
#if defined(_WIN32)
    return "onnxruntime.dll";
#elif defined(__APPLE__)
    return "libonnxruntime.dylib";
#else
    return "libonnxruntime.so";
#endif
}

FlowGraphs flowGraphs(const std::string& graphsDir, const std::string& format, bool line) {
    const auto named = [&](const std::string& codes) {
        const auto file = [&](const char* graph) { return joinPath(graphsDir, graph + format + (codes.empty() ? "" : "-" + codes) + ".onnx"); };
        FlowGraphs g{file("pack-"), joinPath(graphsDir, "addt.onnx"), file("synth-"), codes};
        if (line && fileExists(file("synth_line-"))) g.synth = file("synth_line-");
        return g;
    };
    const FlowGraphs floats = named("f32"), whole = named("");
    const auto there = [](const FlowGraphs& g) { return fileExists(g.pack) && fileExists(g.synth); };
    return !there(floats) && there(whole) ? whole : floats;
}

bool findModel(const Options& o, ModelFiles* m, std::string* err) {
    const std::string role = modelRole(o.tier);
    std::string file = joinPath(o.modelsDir, "pushflow-" + role + (o.fp16 ? "-fp16" : "") + ".onnx");
    if (o.fp16 && !fileExists(file)) file = joinPath(o.modelsDir, "pushflow-" + role + ".onnx");
    if (o.backend.ep == "qnn-split") {
        // O4: the int8 (QDQ) network quantize_qnn.py made for the Hexagon NPU. Only one whose accuracy check passed
        // (pushflow-<role>-qdq.json "pass": true: PSNR loss against the fp16 network on held-out public frames within the
        // gate) is used; anything else leaves Auto on the fp16 candidates.
        const std::string qdq = joinPath(joinPath(o.runtimeDir, "qdq"), "pushflow-" + role + "-qdq");
        const std::string report = readText(qdq + ".json");
        if (!fileExists(qdq + ".onnx")) { if (err) *err = "no int8 PushFlow network " + qdq + ".onnx"; return false; }
        if (report.empty() || jsonString(report, "pass") != "true") { if (err) *err = "the int8 PushFlow network did not pass its accuracy check (" + qdq + ".json)"; return false; }
        file = qdq + ".onnx";
    }
    if (!fileExists(file)) { if (err) *err = "no PushFlow model " + file; return false; }
    m->path = file;
    const auto facts = readFacts(joinPath(o.modelsDir, "pushflow-" + role + ".onnx.txt"));
    if (facts.count("pad")) m->pad = std::atoi(facts.at("pad").c_str());
    if (facts.count("mask_for_first")) m->maskForFirst = facts.at("mask_for_first") == "1";
    // models.json sits next to models/ in PushFPS's layout and inside it in ours
    std::string json = readText(joinPath(o.modelsDir, "models.json"));
    if (json.empty()) json = readText(joinPath(o.modelsDir, "../models.json"));
    m->dims = jsonStrings(json, "models." + role + ".input_dims");
    m->channels = int(jsonNumber(json, "models." + role + ".channels", 7));
    if (m->channels != 7) { if (err) *err = "PushFlow model with " + std::to_string(m->channels) + " input channels (pmml packs 7)"; return false; }
    return true;
}

}  // namespace detail

std::string flowGraphKind(const std::string& graphsDir) { return detail::flowGraphs(graphsDir, "yuv", false).codes; }

std::unique_ptr<Interpolator> Interpolator::create(const Options& o, std::string* err) {
    if (o.width <= 0 || o.height <= 0 || (o.format == PlaneFormat::Yuv420 && ((o.width | o.height) & 1))) {
        if (err) *err = "frame size must be positive (and even for 4:2:0)";
        return nullptr;
    }
    if (o.backend.runtime == "ort" && o.tier.rfind("vfg", 0) == 0) return detail::createVfgEma(o, err);
    if (o.backend.runtime == "ort") return detail::createOrt(o, err);
#if PMML_WITH_NCNN
    if (o.backend.runtime == "ncnn") return detail::createNcnn(o, err);
#endif
    if (err) *err = "runtime '" + o.backend.runtime + "' is not built into this pmml";
    return nullptr;
}

std::unique_ptr<RawSession> RawSession::create(const std::string& runtimeDir, const Backend& backend, const std::string& modelPath,
                                               const std::vector<std::pair<std::string, int64_t>>& dims, const std::string& cacheDir, std::string* err, bool beside) {
    if (backend.runtime != "ort") { if (err) *err = "RawSession runs ONNX Runtime backends only"; return nullptr; }
    return detail::createOrtRaw(runtimeDir, backend, modelPath, dims, cacheDir, err, beside);
}

std::unique_ptr<GraphSession> GraphSession::create(const std::string& runtimeDir, const Backend& backend, const std::vector<uint8_t>& model, const std::string& cacheDir, std::string* err, bool beside) {
    return detail::createOrtGraph(runtimeDir, backend, model, cacheDir, err, false, false, beside);
}

std::vector<DeviceInfo> listDevices(const std::string& runtimeDir, std::string* log) {
    auto v = detail::listOrt(runtimeDir, log);
#if PMML_WITH_NCNN
    auto n = detail::listNcnn(runtimeDir, log);
    v.insert(v.end(), n.begin(), n.end());
#endif
    return v;
}

void pinHostModule() { pm::StayLoaded(reinterpret_cast<const void*>(&pinHostModule)); }

}  // namespace pmml
