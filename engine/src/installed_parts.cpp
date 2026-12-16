// installed_parts.cpp: see installed_parts.h.
#include "engine/src/installed_parts.h"
#include "logic/settings/adapter_arg.h"
#include "platform/gpu/adapter.h"
#include "platform/os/file_hash.h"
#include "platform/os/process.h"
#include "pushmpc/pm_data_root.h"
#include "veyra/RuntimePaths.h"
#include <map>
#include <mutex>
#include <vector>

namespace pushmpc::installed {
namespace {
namespace pc = pm::components;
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
    return in;
}
const std::vector<std::string>& drivers()   // of this PC's adapters; never empty
{
    static const std::vector<std::string> v = [] { std::vector<std::string> l; for (const pm::GpuAdapter& a : pm::GpuAdapters()) l.push_back(pm::DriverText(a.driver)); if (l.empty()) l.emplace_back(); return l; }();
    return v;
}
}  // namespace

std::string Hash(const std::filesystem::path& file)
{
    static std::mutex mx; static std::map<std::filesystem::path, std::pair<Stamp, std::string>> known;
    const Stamp now = stampOf(file);
    { std::lock_guard l(mx); if (const auto k = known.find(file); k != known.end() && k->second.first == now) return k->second.second; }
    const std::string h = pm::FileHash(file);
    if (std::lock_guard l(mx); !h.empty()) known[file] = { now, h };   // one that cannot be read now is asked for again
    return h;
}
Answer Ask(const char* part, const std::filesystem::path& file, Look look, const std::filesystem::path& root)
{
    const pc::Installed in = record(root); const pc::Record *core = pc::Find(in.records, "core"), *r = pc::Find(in.records, part);
    Answer a{ {}, r && !r->files.empty() ? pc::FilesId(*r) : "", core ? core->version : "", drivers().front(), {} };
    pc::On on{ a.core, "" };
    for (const std::string& d : drivers()) {
        on.driver = d;
        if (a.verdict = pc::Judge(r, on); !a.verdict) return a;
        for (const pc::Refusal& x : r->refused) if (const pc::Verdict v = pc::Judge(r, on, x.method); !v) a.refused[x.method] = v.why;
    }
    a.verdict = pc::Judge(in, part, file, look == Look::Bytes ? pc::HashOf(Hash) : pc::HashOf(), on);
    return a;
}
pc::Verdict One(const char* part, const std::filesystem::path& file, Look look) { return Ask(part, file, look).verdict; }
pc::Verdict Whole(const char* part, Look look) { return One(part, {}, look); }
std::filesystem::path FileOf(const char* part, std::string_view name) { return pc::FileOf(record(), part, name); }
std::string Version(const char* part) { const auto in = record(); const pc::Record* r = pc::Find(in.records, part); return r ? r->version : ""; }
}  // namespace pushmpc::installed
