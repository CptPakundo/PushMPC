// A second module of a program with pmml in it, as the core has two (pushcore.dll, core-pushflow.dll): its film begins and ends beside the first one's (pmml_unit.cpp, cardRest)
#include "ort_ep.h"
#include <vector>

extern "C" __declspec(dllexport) int pmml_copy_film(const char* runtime, const char* cache)
{
    constexpr int kW = 64, kH = 48, kBy = 4; std::string err;
    pmml::UpscaleOptions o; o.runtimeDir = runtime; o.graphsDir = o.runtimeDir + "/graphs"; o.cacheDir = cache; pmml::Backend::parse("ort:core:trt-rtx:0", &o.backend); o.model = "animesr-v2"; o.io = pmml::UpscaleIo::Rgba8;
    o.width = kW; o.height = kH; o.outWidth = kW * kBy; o.outHeight = kH * kBy;
    const auto u = pmml::Upscaler::create(o, &err); std::vector<uint8_t> in(size_t(kW) * kH * 4, 90), out(in.size() * kBy * kBy);
    return u && u->runRgba(in.data(), kW * 4, out.data(), kW * kBy * 4, &err);
}
// an opening of this module on NVIDIA's provider that fails in the end; meanwhile: what happens before that. true: it could begin
extern "C" __declspec(dllexport) int pmml_copy_fails(const char* runtime, void (*meanwhile)(void*), void* of)
{
    using pmml::detail::CardRest; pmml::Backend on; std::string err; pmml::Backend::parse("ort:core:trt-rtx:0", &on); pmml::detail::Ort* const ort = pmml::detail::loadOrt(runtime, on.flavor, &err); if (!ort) return 0;
    CardRest::Opens(); meanwhile(of); CardRest::Opened(ort, on, false); CardRest::Closes(ort, on); return 1;
}
