// assumed_gpu.h: what mpv's engine assumes of its adapter when pushcore_capabilities cannot answer (d3d11_backend.cpp):
// the GPU family by the adapter's vendor and name, and what that class runs with the files Setup installs. Pure, so
// engine_test checks it without an adapter of that make.
#pragma once
#include <cstdint>
#include <cwctype>
#include <string>
#include "../../logic/auto/caps.h"

namespace pme {

struct AssumedGpu { uint32_t family; uint32_t caps; };

// pushcore's family rule (PushCoreGpu.cpp familyOf), for when pushcore_capabilities cannot answer
inline uint32_t FamilyOfAdapter(uint32_t vendor, const std::wstring& name)
{
    std::wstring a = name; for (auto& c : a) c = wchar_t(towupper(c));
    auto has = [&](const wchar_t* s) { return a.find(s) != std::wstring::npos; };
    if (vendor == 0x10DE) {
        if (has(L"RTX 50") || has(L"BLACKWELL") || has(L"RTX PRO")) return pm::kRtx50;
        if (has(L"RTX 40") || has(L"ADA")) return pm::kRtx40;
        if (has(L"RTX 30") || has(L"RTX A")) return pm::kRtx30;
        if (has(L"RTX 20") || has(L"TITAN RTX") || has(L"QUADRO RTX")) return pm::kRtx20;
        return has(L"RTX") ? pm::kRtx40 : pm::kGtx;
    }
    if (vendor == 0x1002) {
        for (size_t i = 0; i + 3 < a.size(); ++i) {
            if (a[i] != L'R' || a[i + 1] != L'X') continue;
            size_t n = i + 2;
            while (n < a.size() && a[n] == L' ') ++n;
            if (n >= a.size() || !iswdigit(a[n])) continue;
            switch (a[n]) { case L'9': return pm::kRdna4; case L'7': return pm::kRdna3; case L'6': return pm::kRdna2; case L'5': return pm::kRdna1; default: break; }
        }
        return pm::kAmdOther;
    }
    if (vendor == 0x8086) return pm::kIntel;
    return pm::kOtherGpu;
}

// frame generation stays on (an open that then fails is retried once without frame generation, see d3d11_backend's Init);
// no adapter at all: other GPU
inline AssumedGpu AssumeGpu(bool haveAdapter, uint32_t vendor, const std::wstring& name)
{
    const uint32_t fam = haveAdapter ? FamilyOfAdapter(vendor, name) : uint32_t(pm::kOtherGpu);
    uint32_t c = (1u << pm::kCapPushFlow) | (1u << pm::kCapFsrFg) | (1u << pm::kCapFsrSr) | (1u << pm::kCapNis);
    if (fam == pm::kRtx50 || fam == pm::kRtx40 || fam == pm::kRtx30) c |= (1u << pm::kCapVfg) | (1u << pm::kCapDlssg);
    if (fam >= pm::kRtx50 && fam <= pm::kRtx20) c |= (1u << pm::kCapRtxVsr) | (1u << pm::kCapVsrFamilies) | (1u << pm::kCapRtxHdr);
    return {fam, c};
}

} // namespace pme
