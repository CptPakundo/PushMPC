// pm::policy_files, the ONE reader of Auto's policy files: the user's own, <root>\user\<id>.json, root = pm::DataPath(L"policy")
// (pm_data_root.h: the same root on every OS and for every player), and the shipped ones, Auto's data part auto-data in the install's
// folder: types.json and policy\<id>.json. It hands the files to the policy set (logic/auto/policy_set.h), which validates and installs them; the stored-settings readers (registry.h LoadSettings, the hosts' settings.ini loader) call Bind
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
#include "../../engine/include/pushmpc/pm_components.h"
#include "../../engine/include/pushmpc/pm_data_root.h"   // DataPath
#include "../os/writer_lock.h"
#include "cost_file.h"
#include "../../logic/auto/quality.h"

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

inline std::string Bytes(const std::filesystem::path& file) { std::ifstream in(file, std::ios::binary); std::stringstream b; b << in.rdbuf(); return b.str(); }
// every *.json in <root>\<sub>, by name (stem), sorted so a set is the same on every scan of the same folder (the menus' order is the
// files' own "menuOrder", policy_set.h Listed)
inline std::vector<policy::File> Scan(const std::wstring& root, const char* sub = "user")
{
    namespace fs = std::filesystem;
    std::vector<policy::File> out;
    std::error_code ec;
    if (root.empty() || !fs::is_directory(fs::path(root) / sub, ec)) return out;
    for (const fs::directory_entry& f : fs::directory_iterator(fs::path(root) / sub, ec))
        if (f.is_regular_file(ec) && f.path().extension() == ".json") out.push_back({ f.path().stem().string(), Bytes(f.path()) });
    std::sort(out.begin(), out.end(), [](const policy::File& a, const policy::File& b) { return a.name < b.name; });
    return out;
}
// Auto's data part: its folder (its row in schema/components.json), and its files as policy::Build takes them; no folder: none; a
// types.json that is not there comes empty, which Build calls missing
inline std::wstring PartFolder() { for (const components::Row& r : components::kRows) if (r.id == std::string_view("auto-data")) return InstalledPart(std::filesystem::path(r.folder).wstring()); return {}; }
inline std::vector<policy::File> Part(const std::wstring& part)
{
    std::error_code ec; const std::filesystem::path types = std::filesystem::path(part) / "types.json";
    if (part.empty() || !std::filesystem::is_directory(part, ec)) return {};
    std::vector<policy::File> out = Scan(part, "policy");
    out.push_back({ "types", Bytes(types) });
    return out;
}
// scan and install a new set (a reload); returns its report
inline std::string Load(const std::wstring& root, const std::wstring& part = PartFolder()) { return policy::Install(policy::Build(Scan(root), Part(part))).report; }
// S32 (DR-PAGE-1), the ONE writer: Save puts a user preset in place of `was` ("" = a new one) and of its own id. The loader judges it:
// policy::Build over the folder as Scan would read it after the write; err = the candidate entry's own sentence; saved = !busy && err "". Nothing
// installs here. The validated bytes go to <id>.json.tmp, renamed over <id>.json; then the replaced files go (a rename's old name)
struct Saved { std::string id, err; bool busy = false; };   // busy = the lock not had within its wait (another writer): nothing changed
inline const char* const kNoRoot = "there is no data folder for presets";   // S33: no data root (DataPath empty), as Scan reads nothing
inline Saved Save(const std::wstring& root, const std::string& bytes, const std::string& was = "", const std::wstring& part = PartFolder())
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
    const policy::Set s = policy::Build(files, Part(part));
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
// S33: the signature of the user's folder and of the part's two: each file's name, size and write time, sorted (a listing, no file is read). The write time's
// count goes through long long: libc++'s file clock counts in __int128, which std::to_string has no overload for (same digits elsewhere)
inline std::string Signature(const std::wstring& root, const std::wstring& part)
{
    namespace fs = std::filesystem;
    std::vector<std::string> v; std::error_code ec;
    for (const auto& [at, sub] : { std::pair{ &root, "user" }, { &part, "" }, { &part, "policy" } }) if (!at->empty()) for (const fs::directory_entry& f : fs::directory_iterator(fs::path(*at) / sub, ec))
        v.push_back(std::string(sub) + "/" + f.path().filename().string() + "|" + std::to_string(f.file_size(ec)) + "|" + std::to_string(static_cast<long long>(f.last_write_time(ec).time_since_epoch().count())));
    std::sort(v.begin(), v.end()); std::string s; for (const std::string& x : v) s += x + ";";
    return s;
}
// the quality scores Auto reads: the copy built in, over it the one of the install's data part (an updated part needs no new program), over that the user's own
// file, <data root>\quality\user.json, way by way
inline std::filesystem::path OwnQuality(const std::wstring& folder = DataPath(L"quality")) { return folder.empty() ? std::filesystem::path() : std::filesystem::path(folder) / "user.json"; }
inline quality::File Quality(const std::filesystem::path& own = OwnQuality(), const std::wstring& part = PartFolder())
{
    quality::File f = quality::Read();
    for (const std::filesystem::path& at : { part.empty() ? std::filesystem::path() : std::filesystem::path(part) / "quality.json", own }) if (!at.empty())
        if (const std::string text = Bytes(at); !text.empty()) f = quality::Over(std::move(f), quality::Read(text));
    return f;
}
// the settings loader's step: the files are read again only when the data root, the install's folder or the signature moved (S33: a saved
// preset or an updated part reaches the next settings load, no restart). The signature is taken before the load, so a write racing it is read next
// time. The stored id is kept as stored (a save of another row never rewrites it); readers resolve it in the installed set (an
// unknown or broken id -> its basedOn or Prefer visuals)
inline void Bind()
{
    const std::wstring root = DataPath(L"policy"), part = PartFolder();
    static std::mutex m;
    static std::optional<std::pair<std::wstring, std::string>> bound;
    const std::lock_guard<std::mutex> l(m);
    const std::filesystem::path costs = std::filesystem::path(cost_file::Folder()) / cost_file::kUser, quality = OwnQuality();   // the user's own files: the first costs, the scores
    const auto state = [](const std::filesystem::path& p) { std::error_code ec; return std::filesystem::is_regular_file(p, ec) ? std::to_string(std::filesystem::file_size(p, ec)) + "|" + std::to_string(static_cast<long long>(std::filesystem::last_write_time(p, ec).time_since_epoch().count())) : std::string(); };
    const std::string ownCosts = state(costs);
    const std::pair<std::wstring, std::string> now{ root + L"|" + part, Signature(root, part) + ownCosts + ";" + state(quality) };
    if (bound == now) return;
    Load(root, part);
    first::Install(first::Read(part.empty() ? std::string() : Bytes(std::filesystem::path(part) / "first_costs.json"), ownCosts.empty() ? std::string() : Bytes(costs)));
    quality::Install(Quality(quality, part));
    bound = now;
}

} // namespace pm::policy_files
