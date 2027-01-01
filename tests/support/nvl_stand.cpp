// nvl_stand.cpp: mpv's two hosts of NVIDIA's engine, the product's own (nvl_backend.cpp, Linux; nvl_pme_backend.cpp, Windows on Arm), in one side engine for engine_test, on hosts_stand.cpp's
// engine that needs no card: here it enlarges too. The option stand=arm opens the second one
#define OpenSidecar OpenNvlLinux
#include "../../routes/mpv/engine/nvl_backend.cpp"
#undef OpenSidecar
#define ProbeGpu(device, runtime) BareCard(device, runtime)
#include "hosts_stand.cpp"
#undef ProbeGpu
namespace pmvs::nvl {
GpuInfo ProbeGpu(int device, const std::string& runtime) { GpuInfo g = BareCard(device, runtime); g.caps.vsr = true; return g; }
// the decoder's pictures on the card: there is none here
bool Engine::ContextOnDevice(CUcontext, int, std::string& why) { why = "a stand-in"; return false; }
bool Engine::UploadDevice(const DevFrame&, int, std::string& err) { err = "a stand-in"; return false; }
bool Engine::CopyOut(int, const DevFrame&, std::string& err) { err = "a stand-in"; return false; }
}
namespace pme {
#ifdef _WIN32   // there no side engine is built but this one: pmeng_module.cpp asks for the decoder's own pictures too
Backend* OpenD3D11(const pmeng_device&, const pmeng_stream&, const Options&, pmeng_output&, std::string& why) { why = "a stand-in"; return nullptr; }
#endif
Backend* OpenNvl(const pmeng_stream& st, const Options& o, pmeng_output& out, bool explicitChoice, std::string& why);
Backend* OpenSidecar(const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why) { return Opt(o, "stand") == "arm" ? OpenNvl(st, o, out, true, why) : OpenNvlLinux(st, o, out, why); }
}
