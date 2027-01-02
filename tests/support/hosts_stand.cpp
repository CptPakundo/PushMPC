// hosts_stand.cpp: NVIDIA's engine of Linux and Apple's (nvl_engine.h, apple_engine.h) as stand-ins that need neither card nor Mac, for the test's copy of the VapourSynth plug-in (stands_switch.cpp): the
// hosts nvidia_linux_vs.cpp and apple_vs.cpp are the product's own. The outputs are the source pictures, the made ones too, in NVIDIA's bits; with Colour vision assist asked of NVIDIA's their light is a code higher. PUSHMPC_TEST_NVL_DRAIN=fails: NVIDIA's cannot be drained, as after
// a failure in a film: whoever opens it next must get a new one (the log says "engine open")
#include "../../base/env.h"
#include "../../engines/apple/apple_engine.h"
#include "../../engines/nvidia-linux/nvl_host.h"
#include <cstring>
#include <memory>

namespace {
std::string Word(const char* name)
{
#ifdef _WIN32
    char b[64] = {}; pm_env_a(name, b, sizeof(b)); return b;
#else
    return pm_env_str(name);
#endif
}
}

namespace pmvs::nvl {
// ---- what the engine's members ask for
bool AmpereCompat::Restore() { return true; }
void OpticalFlow::Close() {}
void GpuGuard::Close() {}
uint64_t GpuGuard::Cuts() const { return 0; }
void HudGpu::Free() {}
bool HudGpu::Update(CUdeviceptr, size_t, CUdeviceptr, size_t, bool, std::string&, bool) { return true; }
std::string SelfTestKey(const GpuInfo&) { return "a stand-in"; }
int ReadSelfTest(const std::string&) { return 1; }
std::string SelfTestExe() { return {}; }
int RunSelfTest(const std::string&, const std::string&, int, int, std::string&) { return 1; }
GpuInfo ProbeGpu(int, const std::string&)
{
    GpuInfo g; g.driver = g.runtime = true; g.name = "a stand-in"; g.major = 9; g.arch = ArchOf(9, 0, "a stand-in"); g.caps.vfg = true; return g;
}
// ---- the engine: the last two pictures, handed out through its slots
Engine::~Engine() { for (Slot& s : m_slots) delete[] static_cast<uint8_t*>(s.host); for (Up& u : m_up) delete[] static_cast<uint8_t*>(u.host); }
bool Engine::Open(const GpuInfo& g, const EngineConfig& c, std::string&)
{
    m_gpu = g; m_cfg = c; m_desc = "a stand-in for NVIDIA's"; m_outBits = 8; m_outHdr = c.srcHdr; m_slots.resize(size_t(2 * std::max(1, c.plan.k) + 2));
    const size_t bytes = size_t(c.srcW) * size_t(c.srcH) * 3 / 2; for (Up& u : m_up) u.host = new uint8_t[bytes]();
    for (Slot& s : m_slots) { s.host = new uint8_t[bytes](); s.planes[0] = static_cast<uint8_t*>(s.host); s.planes[1] = s.planes[0] + size_t(c.srcW) * size_t(c.srcH); s.planes[2] = s.planes[1] + size_t(c.srcW / 2) * size_t(c.srcH / 2); s.pitch[0] = size_t(c.srcW); s.pitch[1] = s.pitch[2] = size_t(c.srcW / 2); }
    return true;
}
int Engine::FreeSlots() const { int n = 0; for (const Slot& s : m_slots) n += !s.busy; return n; }
bool Engine::Upload(const SrcView& v, int parity, std::string&)
{
    uint8_t* to = static_cast<uint8_t*>(m_up[parity].host);
    for (int p = 0; p < 3; ++p) for (int y = 0; y < (p ? v.height / 2 : v.height); ++y, to += p ? v.width / 2 : v.width) std::memcpy(to, v.data[p] + y * v.stride[p], size_t(p ? v.width / 2 : v.width));
    return true;
}
void Engine::See(const pm::vision::Wish& wish, pm::Light film) { m_cfg.plan.seen = wish; m_cfg.light = film; }
bool Engine::HudPair(bool, std::string&) { return true; }
bool Engine::Flow(int, std::string&) { return true; }
bool Engine::Guard(int, bool, std::string&) { return true; }
int Engine::Emit(int parity, std::string& err)
{
    for (size_t i = 0; i < m_slots.size(); ++i) if (!m_slots[i].busy) { m_slots[i].busy = true; std::memcpy(m_slots[i].host, m_up[parity].host, size_t(m_cfg.srcW) * size_t(m_cfg.srcH) * 3 / 2); if (Sees()) for (size_t k = 0; k < size_t(m_cfg.srcW) * size_t(m_cfg.srcH); ++k) ++m_slots[i].planes[0][k]; return int(i); }
    err = "no free slot"; return -1;
}
int Engine::Generate(int parity, int, int, bool, std::string& err) { return Emit(1 - parity, err); }
int Engine::Query(int) { return 1; }
bool Engine::Wait(int, uint32_t) { return true; }
OutView Engine::View(int slot) const { OutView o; const Slot& s = m_slots[size_t(slot)]; o.width = m_cfg.srcW; o.height = m_cfg.srcH; for (int p = 0; p < 3; ++p) o.data[p] = s.planes[p], o.pitch[p] = s.pitch[p]; return o; }
void Engine::Release(int slot) { m_slots[size_t(slot)].busy = false; }
bool Engine::Drain(std::string& err) { for (Slot& s : m_slots) s.busy = false; if (Word("PUSHMPC_TEST_NVL_DRAIN") != "fails") return true; err = "planted: it cannot be drained"; return false; }
void Engine::EndFilm() {}
}

namespace pmvs::apple {
struct Engine::Impl { Config c; Stats st; std::vector<uint8_t> was[3]; };
Engine::Engine() : m(std::make_unique<Impl>()) {}
Engine::~Engine() = default;
const Caps& Probe() { static const Caps c = [] { Caps x; x.built = x.frameProcessor = x.lowLatencyFI = true; x.detail = "a stand-in"; return x; }(); return c; }
bool Engine::Configure(const Config& c, std::string&, std::string& info) { m->c = c; info = "a stand-in for Apple's"; return true; }
int Engine::OutWidth() const { return m->c.width; }
int Engine::OutHeight() const { return m->c.height; }
int Engine::K() const { return m->c.k; }
bool Engine::Process(const PlanarView& v, const Colour&, int64_t, bool contiguous, const std::vector<PlanarOut>& gen, const PlanarOut& cur, bool& havePair, std::string&)
{
    havePair = contiguous && !m->was[0].empty() && !gen.empty();
    for (int p = 0; p < 3; ++p) {
        const int w = p ? v.width / 2 : v.width, h = p ? v.height / 2 : v.height; std::vector<uint8_t> now(size_t(w) * size_t(h));
        for (int y = 0; y < h; ++y) { std::memcpy(&now[size_t(y) * size_t(w)], v.data[p] + y * v.stride[p], size_t(w)); std::memcpy(cur.data[p] + y * cur.stride[p], v.data[p] + y * v.stride[p], size_t(w));
            if (havePair) for (const PlanarOut& o : gen) std::memcpy(o.data[p] + y * o.stride[p], &m->was[p][size_t(y) * size_t(w)], size_t(w)); }
        m->was[p] = std::move(now);
    }
    ++m->st.pairs; return true;
}
void Engine::Forget() { for (auto& p : m->was) p.clear(); }
void Engine::Limit(int) {}
const Stats& Engine::Stat() const { return m->st; }
std::string Engine::Describe() const { return "a stand-in"; }
}
