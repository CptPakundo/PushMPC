// pm::policy_files, the ONE reader of the user's Auto policy files: <root>\user\<id>.json, root = pm::DataPath(L"policy")
// (pm_data_root.h: the same root on every OS and for every player). It hands the files to the policy set (logic/auto/policy_set.h),
// which validates and installs them; the stored-settings readers (registry.h LoadSettings, the hosts' settings.ini loader) call Bind
// on every load, so every reader of that load sees one set.
#pragma once
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <vector>
#include "../../logic/auto/policy_set.h"
#include "../../pushmpc/include/pushmpc/pm_data_root.h"   // DataPath

namespace pm::policy_files {

// every *.json in <root>\user, by name (stem), sorted so a set is the same on every scan of the same folder (the menus' order is the
// files' own "menuOrder", policy_set.h Listed)
inline std::vector<policy::File> Scan(const std::wstring& root)
{
    namespace fs = std::filesystem;
    std::vector<policy::File> out;
    std::error_code ec;
    if (root.empty() || !fs::is_directory(fs::path(root) / "user", ec)) return out;
    for (const fs::directory_entry& f : fs::directory_iterator(fs::path(root) / "user", ec)) {
        if (!f.is_regular_file(ec) || f.path().extension() != ".json") continue;
        std::ifstream in(f.path(), std::ios::binary);
        std::stringstream b; b << in.rdbuf();
        out.push_back({ f.path().stem().string(), b.str() });
    }
    std::sort(out.begin(), out.end(), [](const policy::File& a, const policy::File& b) { return a.name < b.name; });
    return out;
}
// scan and install a new set (a reload); returns its report
inline std::string Load(const std::wstring& root) { return policy::Install(policy::Build(Scan(root))).report; }
// the settings loader's step: the files are read once per data root (a player's root never changes: once per process; P4 adds the
// reload). The stored id is kept as stored (a save of another row never rewrites it); readers resolve it in the installed set (an
// unknown or broken id -> its basedOn or Prefer visuals)
inline void Bind()
{
    const std::wstring root = DataPath(L"policy");
    static std::mutex m;
    static std::optional<std::wstring> bound;
    const std::lock_guard<std::mutex> l(m);
    if (bound != root) { Load(root); bound = root; }
}

} // namespace pm::policy_files
