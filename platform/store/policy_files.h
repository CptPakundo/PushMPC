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
#include "../../engine/include/pushmpc/pm_data_root.h"   // DataPath
#include "../os/writer_lock.h"

namespace pm::policy_files {

// the store's writer lock (writer_lock.h, as the settings and the HDR pins have theirs), held by Save and Remove from the scan to
// the last removal: names::kPolicyWriteMutexWin on Windows; elsewhere "<root>.lock" beside the folder (never in user\, which Scan reads)
inline WriterLock StoreLock(const std::wstring& root)
{
#ifdef _WIN32
    return WriterLock(names::kPolicyWriteMutexWin);
#else
    std::error_code ec; std::filesystem::create_directories(root, ec);   // the lock file's folder
    return WriterLock((std::filesystem::path(root).string() + ".lock").c_str());
#endif
}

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
// S32 (DR-PAGE-1), the ONE writer: Save puts a user preset in place of `was` ("" = a new one) and of its own id. The loader judges it:
// policy::Build over the folder as Scan would read it after the write; err = the candidate entry's own sentence; saved = !busy && err "". Nothing
// installs here. The validated bytes go to <id>.json.tmp, renamed over <id>.json; then the replaced files go (a rename's old name)
struct Saved { std::string id, err; bool busy = false; };   // busy = the lock not had within its wait (another writer): nothing changed
inline const char* const kNoRoot = "there is no data folder for presets";   // S33: no data root (DataPath empty), as Scan reads nothing
inline Saved Save(const std::wstring& root, const std::string& bytes, const std::string& was = "")
{
    namespace fs = std::filesystem;
    policy::Policy head; std::string why;
    policy::parsePolicyRaw(bytes, {}, head, why);   // the id only: the loader reads it before anything types.json decides
    if (root.empty()) return { head.id, kNoRoot };
    const WriterLock lock = StoreLock(root);   // one writer at a time: Scan -> Build -> write -> removals
    if (!lock.held()) return { head.id, {}, true };
    const std::string name = policy::detail::IdFile(head.id);
    std::vector<policy::File> files, gone;
    for (policy::File& f : Scan(root)) ((policy::SameId(f.name, name) || (!was.empty() && policy::SameId(f.name, was))) ? gone : files).push_back(std::move(f));
    files.push_back({ name, bytes });
    std::sort(files.begin(), files.end(), [](const policy::File& a, const policy::File& b) { return a.name < b.name; });
    const policy::Set s = policy::Build(files);
    const auto e = std::find_if(s.entries.begin(), s.entries.end(), [&](const policy::Entry& x) { return x.user && x.id == name; });
    if (!e->err.empty()) return { head.id, e->err };
    const fs::path dir = fs::path(root) / "user", to = dir / (name + ".json"), tmp = dir / (name + ".json.tmp");
    std::error_code ec; fs::create_directories(dir, ec);
    if (!(std::ofstream(tmp, std::ios::binary) << bytes)) return { head.id, "the preset could not be written" };
    fs::rename(tmp, to, ec);
    if (ec) { fs::remove(tmp, ec); return { head.id, "the preset could not be written" }; }
    for (const policy::File& f : gone) if (!policy::SameId(f.name, name)) fs::remove(dir / (f.name + ".json"), ec);
    return { head.id, {} };
}
// removes the user preset `id` (only a file Scan names); removed = !busy && err "", else busy or err says why not
inline Saved Remove(const std::wstring& root, const std::string& id)
{
    namespace fs = std::filesystem;
    if (root.empty()) return { id, kNoRoot };
    const WriterLock lock = StoreLock(root);
    if (!lock.held()) return { id, {}, true };
    std::error_code ec; int n = 0;
    for (const policy::File& f : Scan(root)) if (policy::SameId(f.name, id)) n += fs::remove(fs::path(root) / "user" / (f.name + ".json"), ec);
    return { id, n ? "" : "there is no user preset \"" + id + "\"" };
}
// S33: the user folder's signature: each file's name, size and write time, sorted (a listing, no file is read). The write time's
// count goes through long long: libc++'s file clock counts in __int128, which std::to_string has no overload for (same digits elsewhere)
inline std::string Signature(const std::wstring& root)
{
    namespace fs = std::filesystem;
    std::vector<std::string> v; std::error_code ec;
    if (!root.empty()) for (const fs::directory_entry& f : fs::directory_iterator(fs::path(root) / "user", ec))
        v.push_back(f.path().filename().string() + "|" + std::to_string(f.file_size(ec)) + "|" + std::to_string(static_cast<long long>(f.last_write_time(ec).time_since_epoch().count())));
    std::sort(v.begin(), v.end()); std::string s; for (const std::string& x : v) s += x + ";";
    return s;
}
// the settings loader's step: the files are read again only when the data root or the user folder's signature moved (S33: a saved
// preset reaches the next settings load, no restart). The signature is taken before the load, so a write racing it is read next
// time. The stored id is kept as stored (a save of another row never rewrites it); readers resolve it in the installed set (an
// unknown or broken id -> its basedOn or Prefer visuals)
inline void Bind()
{
    const std::wstring root = DataPath(L"policy");
    static std::mutex m;
    static std::optional<std::pair<std::wstring, std::string>> bound;
    const std::lock_guard<std::mutex> l(m);
    const std::pair<std::wstring, std::string> now{ root, Signature(root) };
    if (bound != now) { Load(root); bound = now; }
}

} // namespace pm::policy_files
