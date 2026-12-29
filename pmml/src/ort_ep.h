// SPDX-License-Identifier: GPL-3.0-or-later
// pmml's ONNX Runtime layer under the sessions (ort.cpp): the process's runtime per flavor, the plugin EPs, the shared
// DirectML device and one EP on a session options object. Bodies in ort_ep.cpp.
#pragma once
#include "../../base/env.h"   // the one environment reader
#include "internal.h"
#include "pmml/runtime.h"

#include <onnxruntime_c_api.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// DirectML is in every Windows build of pmml: a header that is missing stops the build, never the feature
#define PMML_HAVE_DML 1
#include <d3d12.h>
#include <dxgi1_6.h>
#include <DirectML.h>                // the Windows SDK's
#include <dml_provider_factory.h>    // third_party/onnxruntime
#else
#define PMML_HAVE_DML 0
#endif

namespace pmml::detail {

inline std::basic_string<ORTCHAR_T> ortPath(const std::string& s) { return pm::stored::Path(s).make_preferred().native(); }

// --- the process's ONNX Runtime (runtime.h owns which one: one per flavor per process) -----------------------------------
struct Ort {
    Library lib;
    const OrtApi* api = nullptr;
    uint32_t version = 0;         // the API version obtained (the runtime's own, up to the header's)
    OrtEnv* env = nullptr;
    std::string flavor, runtimeDir, dmlPath;   // runtimeDir: the pmml folder the plugin EPs come from; dmlPath: the pair's DirectML.dll
    std::set<std::string> registered;   // plugin EP libraries registered with env
    std::string versionString;    // ONNX Runtime's own version ("1.30.0"): part of the EP context cache key
};

constexpr uint32_t kOrtApiOldest = 14;   // the oldest ONNX Runtime API table pmml's calls need
constexpr size_t kTryExprChars = 60;     // PMML_TRY: how much of the failed call's text leads its error
#define PMML_TRY(expr)                                                         \
    do {                                                                       \
        if (OrtStatus* status_ = (expr)) {                                     \
            if (err) *err = std::string(#expr).substr(0, kTryExprChars) + ": " + ort->api->GetErrorMessage(status_); \
            ort->api->ReleaseStatus(status_);                                  \
            return false;                                                      \
        }                                                                      \
    } while (0)

Ort* loadOrt(const std::string& runtimeDir, const std::string& flavor, std::string* err);

struct PluginEp { std::string id, epName, library, version; };
std::vector<PluginEp> pluginEps(const std::string& runtimeDir);
bool registerPlugins(Ort* ort, std::string* log);
std::vector<const OrtEpDevice*> epDevices(Ort* ort, const std::string& epName, const std::string& type, const std::string& regName = {});
std::string metadata(Ort* ort, const OrtKeyValuePairs* kv, const char* key);

// --- DirectML: one D3D12 device + queue + DML device per process, shared by every session ----------------------------
#if PMML_HAVE_DML
struct DmlShared {
    ID3D12Device* device = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    IDMLDevice* dml = nullptr;
    int adapter = -1;
    std::string name;
    uint32_t vendorId = 0, deviceId = 0;
    std::string driver;
};
extern DmlShared g_dml;
std::vector<IDXGIAdapter1*> dxgiAdapters(bool warp);
void describeAdapter(IDXGIAdapter1* a, std::string* name, uint32_t* ven, uint32_t* dev, std::string* driver);
bool dmlShared(Ort* ort, int adapter, std::string* err);
#endif

// --- one EP on a session options object -------------------------------------------------------------------------------
struct EpChoice {
    std::string describe;
    const OrtMemoryInfo* deviceMemory = nullptr;   // where intermediates live (nullptr = host)
    OrtMemoryInfo* ownedMemory = nullptr;
    bool gpu = false;
    Backend on; bool counts = true;   // whose session it is, and whether CardRest counts it: all but its own
    // EP context cache (QNN: the compiled NPU / GPU graph kept on disk): what the compiled graph depends on besides the
    // model (EP name + version, the device and its driver, the EP options); empty = no cache for this EP
    std::string cacheIdentity;
    // trt-rtx only (OrtRawSession): the effective nv_runtime_cache_path (the EP writes its runtime cache there only when the
    // session is released) and the EP context identity of the raw session (kept apart from cacheIdentity, so the
    // interpolator's sessions are unchanged)
    std::string runtimeCache;
    std::string rawContextIdentity;
};

bool appendEp(Ort* ort, OrtSessionOptions* so, const Options& o, EpChoice* choice, std::string* err);

// The card's memory after the last session of NVIDIA's provider. The provider keeps two pools for as long as the process lives, whatever is released,
// each at its largest size: one of its own, for TensorRT-RTX's work, and the allocator ONNX Runtime's environment has for the card. After AnimeSR at 1280x720 that is 4.5 GB (measured, provider
// 0.5.1). Nobody outside reaches the first one: it is emptied at the end of a run that asks for it (memory.enable_memory_arena_shrinkage), the second one when it is asked itself
// (OrtAllocator::Shrink). So once no session of the process has been open for kQuietMs a graph of one node does such a run, with nothing else on the card. Not at once: a seek, another setting or the
// next film of a list opens the same again and wants the room. On a thread of its own: nobody waits for it. It looks again before each of its steps, and a session that has opened since ends it;
// one that opens during a step goes on beside that step. One that does not come back is the only one: none is begun after it. The program's end waits for one that is at work and begins none (base/program_end.h).
// Its graph is made while a film opens, never on that thread: a program that ended while one was being made there stood. A module without one gives back only what ONNX Runtime's environment keeps.
// (The provider's allocator without a pool gives all back too, and makes a picture three to five times as slow.)
class CardRest {
public:
    static constexpr int kQuietMs = 20000;   // an opening took up to 16 s (gates.h), so a film that opens the next one is not taken for quiet
    static bool Counts(const Backend& b);    // is it a session of that provider?
    static void Opens();                     // before a session is made
    static void Opened(Ort* ort, const Backend& b, bool did);   // ... behind it, whether it did or not: from the first one that did there is something to give back, and this module has to be able to
    static void Closes(Ort* ort, const Backend& b);   // ... and behind its release, or behind one that did not open
    static int Runs();                       // how often it was done in this process
    static bool Owes();                      // is there something to give back that no run has begun to?
    static GraphSession* Least(Ort* ort, const Backend& b, bool make = true);   // the graph; null: it could not be made, which the next opening tries again
private:
    static void Rest(Ort* ort, Backend on);
};

// The one place that makes a session and releases it, whatever it is for: so each is counted (CardRest). c: from appendEp, which has filled so
class EpSession {
public:
    EpSession() = default;
    EpSession(const EpSession&) = delete;
    EpSession& operator=(const EpSession&) = delete;
    ~EpSession() { Close(); }
    OrtStatus* Open(Ort* ort, const EpChoice& c, const OrtSessionOptions* so, const std::basic_string<ORTCHAR_T>& file) { return Made(ort, c, [&](OrtSession** s) { return ort->api->CreateSession(ort->env, file.c_str(), so, s); }); }
    OrtStatus* Open(Ort* ort, const EpChoice& c, const OrtSessionOptions* so, const void* model, size_t bytes) { return Made(ort, c, [&](OrtSession** s) { return ort->api->CreateSessionFromArray(ort->env, model, bytes, so, s); }); }
    void Close();
    OrtSession* Get() const { return session_; }
    operator OrtSession*() const { return session_; }
private:
    template <class Make> OrtStatus* Made(Ort* ort, const EpChoice& c, Make make)
    {
        Close(); ort_ = ort; on_ = c.on; counts_ = c.counts && CardRest::Counts(c.on); if (counts_) CardRest::Opens();
        OrtStatus* const failed = make(&session_); if (counts_) CardRest::Opened(ort, on_, !failed);
        if (failed) { session_ = nullptr; Close(); }
        return failed;
    }
    Ort* ort_ = nullptr; OrtSession* session_ = nullptr; Backend on_; bool counts_ = false;
};

}  // namespace pmml::detail
