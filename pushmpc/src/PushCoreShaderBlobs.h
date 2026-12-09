#pragma once
// The core's D3D11 shader bytecode, compiled once per process (SWAP-A0): D3DCompile at O3 took seconds per graph open under
// load (ST-HANG: "hold compose on" -> source repair 2.26 s / 6.93 s), and a seamless swap opens its graph while another plays.
// Keyed by everything that decides the bytecode (source, entry, target, flags, defines). No disk cache: each process compiles once.
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace pushmpc::shaders {

// One store per process, never destroyed (the background thread below may still use it while the process ends). A failure is kept
// with the compiler's message (the same text fails again), so nobody compiles it a second time.
struct Blob { std::vector<uint8_t> code; std::string err; };
struct Batch { std::atomic<int> left{0}; std::atomic<double> compileMs{0}; std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now(); };
// one shader a pass wants: literals only (src, entry, defines live as long as the module); out may be null in a list that is only asked for
struct Want { const char* src; const char* entry; D3D_SHADER_MACRO defines[3]; Microsoft::WRL::ComPtr<ID3D11ComputeShader>* out; };
struct Store {
    std::mutex m;
    std::map<std::string, Blob> blobs;
    struct Job { Want w; const char* name; std::weak_ptr<Batch> batch; };
    std::deque<Job> queue; bool running = false;
    static Store& Get() { static Store* const s = new Store; return *s; }
};

inline std::string Key(const char* src, const D3D_SHADER_MACRO* defines, const char* entry, const char* target, UINT flags)
{
    std::string key = std::string(src) + '\0' + entry + '\0' + target + '\0' + std::to_string(flags);
    for (const D3D_SHADER_MACRO* d = defines; d && d->Name; ++d) key += std::string("\0", 1) + d->Name + '=' + (d->Definition ? d->Definition : "");
    return key;
}

// the bytecode of one entry point (stable for the process), or nullptr with the compiler's message in *err
inline const std::vector<uint8_t>* Compile(const char* src, const char* name, const D3D_SHADER_MACRO* defines, const char* entry,
                                           const char* target, UINT flags, std::string* err = nullptr)
{
    Store& st = Store::Get();
    std::string key = Key(src, defines, entry, target, flags);
    auto answer = [&](const Blob& b) -> const std::vector<uint8_t>* { if (!b.code.empty()) return &b.code; if (err) *err = b.err; return nullptr; };
    {
        std::lock_guard<std::mutex> lk(st.m);
        if (auto it = st.blobs.find(key); it != st.blobs.end()) return answer(it->second);
    }
    Microsoft::WRL::ComPtr<ID3DBlob> b, e; Blob r;
    if (SUCCEEDED(D3DCompile(src, std::strlen(src), name, defines, nullptr, entry, target, flags, 0, &b, &e))) {
        const auto* p = static_cast<const uint8_t*>(b->GetBufferPointer());
        r.code.assign(p, p + b->GetBufferSize());
    } else r.err = e ? static_cast<const char*>(e->GetBufferPointer()) : "?";
    std::lock_guard<std::mutex> lk(st.m);
    return answer(st.blobs.emplace(std::move(key), std::move(r)).first->second);
}

// the bytecode of a core compute pass (cs_5_0 at O3, the one profile every core pass uses)
inline const std::vector<uint8_t>* Cs(const char* src, const char* name, const char* entry, std::string* err = nullptr, const D3D_SHADER_MACRO* defines = nullptr)
{
    return Compile(src, name, defines, entry, "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, err);
}

// every core pass's compute shader from the store; E_FAIL (compiler message in *err) or CreateComputeShader's result
inline HRESULT ComputeShader(ID3D11Device* dev, const char* src, const char* name, const char* entry, Microsoft::WRL::ComPtr<ID3D11ComputeShader>& out,
                             std::string* err = nullptr, const D3D_SHADER_MACRO* defines = nullptr)
{
    const auto* b = Cs(src, name, entry, err, defines);
    if (!b) return E_FAIL;
    const HRESULT hr = dev->CreateComputeShader(b->data(), b->size(), nullptr, &out);
    if (FAILED(hr) && err) *err = "CreateComputeShader";
    return hr;
}

// a core pass's fixed shaders, declared once in the pass's header: its init creates them in this order and the prewarm
// (pushcore_prewarm) compiles the same list, so no entry name is written twice
template <size_t N> struct Pass { const char* src; const char* name; const char* entries[N]; };

// the pass's shaders into out... in entries order; false = *err names the entry and the reason
template <size_t N, class... C> bool ComputeShaders(ID3D11Device* dev, const Pass<N>& p, std::string* err, C&... out)
{
    static_assert(sizeof...(C) == N, "one shader per entry");
    size_t i = 0;
    auto one = [&](Microsoft::WRL::ComPtr<ID3D11ComputeShader>& o) {
        const char* e = p.entries[i++];
        if (SUCCEEDED(ComputeShader(dev, p.src, p.name, e, o, err))) return true;
        if (err) *err = std::string(e) + ": " + *err;
        return false;
    };
    return (... && one(out));
}

// the passes' bytecode into the store (no device needed); a failure is left for the pass's init to report
template <size_t... N> void Warm(const Pass<N>&... p) { (..., [&] { for (const char* e : p.entries) Cs(p.src, p.name, e); }()); }

// every shader of the list from the store into its out; nullptr, or the entry that failed (hr says why)
inline const char* Create(ID3D11Device* dev, const char* name, const std::vector<Want>& list, HRESULT& hr)
{
    for (const Want& w : list) if (FAILED(hr = ComputeShader(dev, w.src, name, w.entry, *w.out, nullptr, w.defines))) return w.entry;
    return nullptr;
}

// Compilation off the calling thread, for a pass that starts on the thread that delivers pictures: the missing bytecode of the list is compiled
// by ONE background thread per process (below normal priority, in list order, behind earlier lists), which ends when nothing is left. left == 0 =
// Create() compiles nothing. Dropping the batch cancels what has not started; the thread holds a reference on this module, so the host may unload it.
inline std::shared_ptr<Batch> Soon(const char* name, const std::vector<Want>& list)
{
    Store& st = Store::Get();
    auto batch = std::make_shared<Batch>();
    std::vector<std::string> keys;
    for (const Want& w : list) keys.push_back(Key(w.src, w.defines, w.entry, "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3));
    std::lock_guard<std::mutex> lk(st.m);
    for (size_t i = 0; i < list.size(); ++i) if (!st.blobs.contains(keys[i])) { ++batch->left; st.queue.push_back({list[i], name, batch}); }
    if (st.queue.empty() || st.running) return batch;
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&Store::Get), &self)) return batch;
    const HANDLE th = CreateThread(nullptr, 0, [](void* mod) -> DWORD {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        Store& s = Store::Get();
        for (;;) {
            Store::Job j;
            {
                std::lock_guard<std::mutex> l(s.m);
                if (s.queue.empty()) { s.running = false; break; }
                j = std::move(s.queue.front()); s.queue.pop_front();
            }
            if (j.batch.expired()) continue;
            const auto t = std::chrono::steady_clock::now();
            Cs(j.w.src, j.name, j.w.entry, nullptr, j.w.defines);
            if (const auto b = j.batch.lock()) { b->compileMs = b->compileMs + std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(); --b->left; }
        }
        FreeLibraryAndExitThread(static_cast<HMODULE>(mod), 0);
    }, self, 0, nullptr);
    if (th) { st.running = true; CloseHandle(th); } else FreeLibrary(self);
    return batch;
}

}  // namespace pushmpc::shaders
