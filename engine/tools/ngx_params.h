// The NGX parameter map of our own (NVSDK_NGX_Parameter, nvsdk_ngx_params.h, is abstract; NGX's core normally hands one out): every Set is
// kept by its name, Get answers what was set and Fail otherwise. For the tools that call the RTX Video DLL without the core.
#pragma once
#include <map>
#include <string>
#include "nvsdk_ngx.h"
#include "nvsdk_ngx_defs.h"
#include "nvsdk_ngx_params.h"

class ParamMap final : public NVSDK_NGX_Parameter {
public:
    void Set(const char* n, unsigned long long v) override { m[n] = { 1, v }; }
    void Set(const char* n, float v) override { m[n] = { 2, 0, v }; }
    void Set(const char* n, double v) override { m[n] = { 2, 0, v }; }
    void Set(const char* n, unsigned int v) override { m[n] = { 1, v }; }
    void Set(const char* n, int v) override { m[n] = { 1, (unsigned long long)(long long)v }; }
    void Set(const char* n, ID3D11Resource* v) override { m[n] = { 3, 0, 0, v }; }
    void Set(const char* n, ID3D12Resource* v) override { m[n] = { 3, 0, 0, v }; }
    void Set(const char* n, void* v) override { m[n] = { 3, 0, 0, v }; }
    NVSDK_NGX_Result Get(const char* n, unsigned long long* o) const override { return num(n, o); }
    NVSDK_NGX_Result Get(const char* n, float* o) const override { return num(n, o); }
    NVSDK_NGX_Result Get(const char* n, double* o) const override { return num(n, o); }
    NVSDK_NGX_Result Get(const char* n, unsigned int* o) const override { return num(n, o); }
    NVSDK_NGX_Result Get(const char* n, int* o) const override { return num(n, o); }
    NVSDK_NGX_Result Get(const char* n, ID3D11Resource** o) const override { return ptr(n, o); }
    NVSDK_NGX_Result Get(const char* n, ID3D12Resource** o) const override { return ptr(n, o); }
    NVSDK_NGX_Result Get(const char* n, void** o) const override { return ptr(n, o); }
    void Reset() override { m.clear(); }
    size_t size() const { return m.size(); }
private:
    struct V { int type = 0; unsigned long long u = 0; double d = 0; void* p = nullptr; };   // type: 1 whole number, 2 fraction, 3 pointer
    template <class T, class F> NVSDK_NGX_Result get(const char* n, T* o, F&& of) const
    {
        const auto it = m.find(n); if (it == m.end() || !o) return NVSDK_NGX_Result_Fail;
        *o = of(it->second); return NVSDK_NGX_Result_Success;
    }
    template <class T> NVSDK_NGX_Result num(const char* n, T* o) const { return get(n, o, [](const V& v) { return v.type == 2 ? T(v.d) : T(v.u); }); }
    template <class T> NVSDK_NGX_Result ptr(const char* n, T** o) const { return get(n, o, [](const V& v) { return static_cast<T*>(v.p); }); }
    std::map<std::string, V> m;
};
