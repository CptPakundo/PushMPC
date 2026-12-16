#include "base/env.h"
#include "veyra/pipeline/VfgBackend.h"

#include <filesystem>

namespace fs = std::filesystem;

namespace veyra::pipeline {
// Where the files of NVIDIA Video Effects lie: one text for the base (the NGX cores ask it) and for every part that needs the rule without
// VfgBackend.cpp. It follows Veyra v2.2.5 src/pipeline/VfgBackend.cpp runtimeDirectory
// (a copies row in patches/engine/sources.json says when that changes).
std::wstring VfgBackend::runtimeDirectory(const std::wstring& root) {
    if (const fs::path set = pm_env_wstr(L"VEYRA_VFG_RUNTIME"); !set.empty()) return set.is_absolute() ? set.lexically_normal().wstring() : std::wstring();
    const fs::path r = root;
    if (!r.is_absolute()) return {};
    for (const fs::path& directory : {r / L"vfg", r.parent_path() / L"nvidia-vfg", r})
        if (std::error_code e; fs::is_regular_file(directory / L"NVVideoEffects.dll", e)) return directory.lexically_normal().wstring();
    return (r / L"vfg").lexically_normal().wstring();
}
}  // namespace veyra::pipeline
