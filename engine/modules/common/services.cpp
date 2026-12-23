// services.cpp: the engine's log and path functions inside a part, each one call to the host (part.h). Built into every part.
#include "engine/modules/common/part.h"
#include "base/utf8.h"
#include "veyra/Log.h"
#include "veyra/RuntimePaths.h"
#include "veyra/gfx/GpuSchedulingPriority.h"

namespace pushmpc::part {
namespace { PmHost kept{}; }
const PmHost& host() { return kept; }
void keepHost(const PmHost* h) { if (!kept.size) kept = taken(h); }
void complain(const char* what) { if (kept.log) kept.log(kept.user, PM_LOG_ERROR, "parts", what); }

std::filesystem::path path(uint32_t which) {
    if (!kept.path) return {};
    std::wstring s(size_t(kept.path(kept.user, which, nullptr, 0)) + 1, L'\0');
    const uint32_t n = kept.path(kept.user, which, s.data(), uint32_t(s.size()));
    s.resize(n < s.size() ? n : 0);
    return s;
}
static void line(uint32_t level, const char* component, const std::string& m) { if (kept.log) kept.log(kept.user, level, component, m.c_str()); }
}  // namespace pushmpc::part

using namespace pushmpc::part;
namespace veyra::log {
void trace(const char* c, const std::string& m) { line(PM_LOG_TRACE, c, m); }
void info(const char* c, const std::string& m) { line(PM_LOG_INFO, c, m); }
void warn(const char* c, const std::string& m) { line(PM_LOG_WARN, c, m); }
void error(const char* c, const std::string& m) { line(PM_LOG_ERROR, c, m); }
bool verboseFrameLogs() { return kept.fact && kept.fact(kept.user, PM_FACT_VERBOSE_FRAMES) != 0; }
}  // namespace veyra::log
namespace veyra::gfx {   // the GPU scheduling class belongs to the process: the base reads it and holds the cap
GpuPriorityStatus gpuPriorityStatus() { GpuPriorityStatus s; if (kept.fact) s.actual = int(kept.fact(kept.user, PM_FACT_GPU_PRIORITY)); return s; }
void setGpuPriorityComputeCap(GpuPriority cap) { if (kept.tell) kept.tell(kept.user, PM_TELL_GPU_PRIORITY_CAP, int64_t(cap)); }
bool win10Fsr4UnlockOptIn() { return kept.fact && kept.fact(kept.user, PM_FACT_FSR4_ON_WINDOWS_10) != 0; }
}  // namespace veyra::gfx
namespace veyra::runtime {
std::filesystem::path applicationRoot() { return path(PM_PATH_APP_ROOT); }
std::filesystem::path shaderDirectory() { return path(PM_PATH_SHADERS); }
std::filesystem::path localRuntimeDirectory() { return path(PM_PATH_RUNTIME); }
std::filesystem::path localDataDirectory() { return path(PM_PATH_LOCAL_DATA); }
std::filesystem::path userDataDirectory() { return path(PM_PATH_USER_DATA); }
std::filesystem::path logsDirectory() { return path(PM_PATH_LOGS); }
std::string pathUtf8(const std::filesystem::path& p) { return pm::stored::Text(p); }
}  // namespace veyra::runtime
