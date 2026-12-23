// installed_parts.cpp: see installed_parts.h.
#include "engine/src/installed_parts.h"
#include "logic/settings/adapter_arg.h"
#include "platform/gpu/adapter.h"
#include "platform/os/file_hash.h"
#include "platform/os/process.h"
#include "pushmpc/pm_data_root.h"
#include "veyra/RuntimePaths.h"
#include <atomic>
#include <map>
#include <mutex>
#include <vector>

namespace pushmpc::installed {
namespace {
namespace pc = pm::components;
std::atomic<int> asking{ 0 };   // SelfTest
using Stamp = std::pair<uintmax_t, std::filesystem::file_time_type>;
Stamp stampOf(const std::filesystem::path& p) { std::error_code e, e2; const auto n = std::filesystem::file_size(p, e); const auto t = std::filesystem::last_write_time(p, e2); return e || e2 ? Stamp{} : Stamp{ n, t }; }
bool runs(const std::string& process)   // "<pid>-<start time>"
{
    const std::wstring w(process.begin(), process.end()); const size_t dash = w.find(L'-');
    return dash != w.npos && pm::hdr::ProcessAlive(uint32_t(pm::NumberArg(w.substr(0, dash))), pm::NumberArg(w.substr(dash + 1)));
}
pc::Installed record(const std::filesystem::path& root = {})
{
    std::filesystem::path run = veyra::runtime::applicationRoot();
    if (!run.has_filename()) run = run.parent_path();   // the host wrote "...\\runtime\\"
    pc::Installed in = pc::ReadInstalled(root.empty() ? run.parent_path() : root);
    pc::Fold(in.records, pc::ReadNotes(pm::DataRoot()), runs);
    if (asking) for (auto& [id, r] : in.records) std::erase_if(r.refused, [](const pc::Refusal& x) { return x.judged(); });
    return in;
}
const std::vector<pm::GpuAdapter>& adapters() { static const std::vector<pm::GpuAdapter> v = pm::GpuAdapters(); return v; }
On onOf(const pm::GpuAdapter& a) { return { "", pm::DriverText(a.driver), pm::CardText(a) }; }
}  // namespace

SelfTest::SelfTest() { ++asking; }
SelfTest::~SelfTest() { --asking; }
const std::vector<On>& Cards()
{
    static const std::vector<On> v = [] { std::vector<On> l; for (const bool software : { false, true }) if (l.empty()) for (const pm::GpuAdapter& a : adapters()) if (a.software == software) l.push_back(onOf(a)); if (l.empty()) l.emplace_back(); return l; }();
    return v;
}
On OnOf(uint64_t luid) { for (const pm::GpuAdapter& a : adapters()) if (a.luid == luid) return onOf(a); return {}; }
std::string Hash(const std::filesystem::path& file)
{
    static std::mutex mx; static std::map<std::filesystem::path, std::pair<Stamp, std::string>> known;
    const Stamp now = stampOf(file);
    { std::lock_guard l(mx); if (const auto k = known.find(file); k != known.end() && k->second.first == now) return k->second.second; }
    const std::string h = pm::FileHash(file);
    if (std::lock_guard l(mx); !h.empty()) known[file] = { now, h };   // one that cannot be read now is asked for again
    return h;
}
Answer Ask(const char* part, const std::filesystem::path& file, Look look, const On* on, const std::filesystem::path& root)
{
    const pc::Installed in = record(root); const pc::Record *core = pc::Find(in.records, "core"), *r = pc::Find(in.records, part); const pc::HashOf hash = look == Look::Bytes ? pc::HashOf(Hash) : pc::HashOf();
    Answer a{ {}, r && !r->files.empty() ? pc::FilesId(*r) : "", core ? core->version : "", r ? r->refused : std::vector<pc::Refusal>{}, r ? r->passed : pc::Passed{} };
    std::erase_if(a.refused, [&](const pc::Refusal& x) { return !pc::Covers(x, a.files, { a.core, "", "" }); });   // said of other files, or of another core
    std::vector<On> cards = on ? std::vector<On>{ *on } : Cards(); for (On& c : cards) c.core = a.core;
    a.verdict = on ? pc::Judge(in, part, file, hash, cards.front()) : pc::Judge(in, part, file, hash, cards);
    return a;
}
pc::Verdict One(const char* part, const std::filesystem::path& file, Look look) { return Ask(part, file, look).verdict; }
pc::Verdict Whole(const char* part, Look look, const On* on) { return Ask(part, {}, look, on).verdict; }
std::filesystem::path FileOf(const char* part, std::string_view name) { return pc::FileOf(record(), part, name); }
std::string Version(const char* part) { const auto in = record(); const pc::Record* r = pc::Find(in.records, part); return r ? r->version : ""; }
}  // namespace pushmpc::installed
