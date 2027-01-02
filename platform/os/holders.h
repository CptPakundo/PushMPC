// Who uses a part's files now, on every system: one question for all places it is about (logic/update/mover.h Holders), and the walk over the running programs, for their names.
//   Windows   the files are asked: the system names the programs that have a file open, mapped or loaded, whoever runs them. No other program is opened or read, so none can keep the answer
//             waiting, and none feels it: the file is opened for its attributes only, all of it shared. (The Restart Manager opens files for itself while it looks: a player that starts then can be
//             refused its module, 75 of 116,000 openings on 12-26; and it does not see a file that is mapped alone.) An answer costs processor time, about 0.1 ms for each running program, so the files are
//             asked side by side
//   Linux, macOS   the programs that map a file at or below one of the places, or a copy of one of its files somewhere else (Copies): a part's script lays it where a player looks for it (VLC's
//             plugins, a Flatpak's data). Only this user's programs can be seen
// On every system it ends within kBounds, whatever it meets
#pragma once
#include "../../engine/include/pushmpc/pm_names.h"
#include "../../logic/update/mover.h"
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <vector>
#ifdef _WIN32
#include "win.h"
#include <tlhelp32.h>
#elif defined(__APPLE__)
#include <libproc.h>
#include <unistd.h>
#else
#include <unistd.h>
#endif

namespace pm {
// ask(item) for each of them, as many side by side as this PC has processors. Some = ask itself said of one that it has no answer; Late = none came back for `silent`, or not all within `most`. What
// never comes back is left alone with what it holds, so ask keeps what it writes to alive itself. slow: called once when it is not done after `word`
using Ms = std::chrono::milliseconds;
struct Bounds { Ms word, silent, most; };
inline constexpr int kSlowMs = 2000, kSilentMs = 10000, kMostMs = 60000;   // one answer took 0.25 s at most among 600 programs, with the PC full; the largest part (647 files) some 45 s of processor time, so 12 s on four processors, by reckoning (12-26)
inline constexpr Bounds kBounds{ Ms(kSlowMs), Ms(kSilentMs), Ms(kMostMs) };
enum class Answers { All, Some, Late };
template <class T> Answers AskEach(std::vector<T> items, std::function<bool(const T&)> ask, const std::function<void()>& slow = {}, const Bounds& b = kBounds)
{
    using Clock = std::chrono::steady_clock;
    struct Work { std::mutex m; std::condition_variable one; std::vector<T> items; std::function<bool(const T&)> ask; size_t next = 0, done = 0; bool dumb = false; };
    const auto w = std::make_shared<Work>(); w->items = std::move(items); w->ask = std::move(ask);
    const size_t all = w->items.size(), many = (std::min)(all, size_t((std::max)(1u, std::thread::hardware_concurrency())));
    const auto work = [w] {
        for (;;) {
            size_t at; { std::lock_guard l(w->m); if (w->next == w->items.size()) return; at = w->next++; }
            const bool said = w->ask(w->items[at]);
            { std::lock_guard l(w->m); w->done++; w->dumb = w->dumb || !said; }
            w->one.notify_one();
        }
    };
    for (size_t k = 0; k < many; k++) try { std::thread(work).detach(); } catch (const std::system_error&) { if (!k) return Answers::Some; break; }   // the system gives no more threads
    std::unique_lock l(w->m); auto last = Clock::now(); const auto late = last + b.word, end = last + b.most; bool told = !slow;
    for (size_t had = 0; w->done < all;) {
        const auto quiet = (std::min)(last + b.silent, end), until = told ? quiet : (std::min)(quiet, late);
        if (w->one.wait_until(l, until, [&] { return w->done > had; })) { had = w->done; last = Clock::now(); }
        if (w->done < all && Clock::now() >= (std::min)(last + b.silent, end)) { w->next = all; return Answers::Late; }
        if (!told && Clock::now() >= late) { told = true; l.unlock(); slow(); l.lock(); }
    }
    return w->dumb ? Answers::Some : Answers::All;
}
// f(process id, name) for every program but this one, until f says true; name: the system's short one (Linux: at most 15 characters; Windows: the program file)
template <class F> void EachProgram(F&& f) {
#ifdef _WIN32
    const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0); if (all == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W p{ sizeof p };
    for (BOOL ok = Process32FirstW(all, &p); ok; ok = Process32NextW(all, &p)) if (p.th32ProcessID != GetCurrentProcessId() && f(long(p.th32ProcessID), stored::Bytes(p.szExeFile))) break;
    CloseHandle(all);
#elif defined(__APPLE__)
    std::vector<pid_t> pids(size_t((std::max)(proc_listallpids(nullptr, 0), 0)) * 2);
    const int n = proc_listallpids(pids.data(), int(pids.size() * sizeof(pid_t)));
    for (int k = 0; k < n; k++) {
        char name[PROC_PIDPATHINFO_MAXSIZE] = "";
        if (pids[k] != getpid() && proc_name(pids[k], name, sizeof name) > 0 && f(long(pids[k]), std::string(name))) return;
    }
#else
    std::error_code e;
    for (std::filesystem::directory_iterator p("/proc", e), none; !e && p != none; p.increment(e)) {
        const std::string pid = p->path().filename().string(); std::string name;
        if (pid.find_first_not_of("0123456789") != pid.npos || pid == std::to_string(getpid())) continue;
        std::ifstream comm(p->path() / "comm"); std::getline(comm, name);
        if (f(std::stol(pid), name)) return;
    }
#endif
}
// what the places stand for: a folder for the program files below it, a file for itself. Walked side by side under the same bound; one who asks again keeps it
struct Stands { std::vector<std::filesystem::path> at, files; Answers said = Answers::All; std::chrono::steady_clock::duration took{}; };
inline Stands FilesAt(const std::vector<std::filesystem::path>& at)
{
    namespace fs = std::filesystem; struct Found { std::mutex m; std::set<fs::path> files; }; const auto found = std::make_shared<Found>(); const auto from = std::chrono::steady_clock::now();
    Stands r; r.at = at; r.said = AskEach<fs::path>(at, [found](const fs::path& p) {
        std::error_code e; std::vector<fs::path> r;
        if (!fs::is_directory(p, e)) { std::lock_guard l(found->m); found->files.insert(p.lexically_normal()); return true; }
        for (fs::recursive_directory_iterator i(p, e), none; !e && i != none; i.increment(e)) if (update::Program(i->path())) r.push_back(i->path().lexically_normal());
        std::lock_guard l(found->m); found->files.insert(r.begin(), r.end()); return !e; });
    std::lock_guard l(found->m); r.files.assign(found->files.begin(), found->files.end()); r.took = std::chrono::steady_clock::now() - from; return r;
}
// Is a program file that lies somewhere else a copy of one of these: it has the name of one, and that name is the product's own, or it has the bytes too (a libMoltenVK.dylib is everybody's). For many threads
class Copies {
    std::map<std::string, std::vector<std::filesystem::path>> by; std::mutex m; std::map<std::string, bool> known;
    static std::string Low(std::string t) { for (char& c : t) if (c >= 'A' && c <= 'Z') c = char(c + ('a' - 'A')); return t; }   // on every system: the product's name, not a path
    static bool Same(const std::filesystem::path& a, const std::filesystem::path& b)
    {
        std::error_code e, x; if (std::filesystem::file_size(a, e) != std::filesystem::file_size(b, x) || e || x) return false;
        std::ifstream f(a, std::ios::binary), g(b, std::ios::binary); constexpr size_t kPart = 65536; std::vector<char> p(kPart), q(kPart);
        for (;;) { f.read(p.data(), kPart); g.read(q.data(), kPart); if (f.gcount() != g.gcount() || !std::equal(p.begin(), p.begin() + f.gcount(), q.begin())) return false; if (!f.gcount()) return true; }
    }
public:
    explicit Copies(const std::vector<std::filesystem::path>& files) { for (const auto& f : files) if (update::Program(f)) by[stored::Text(f.filename())].push_back(f); }
    bool Is(const std::string& path)   // "/"-separated
    {
        const std::string name = path.substr(path.find_last_of('/') + 1); const auto ours = by.find(name); if (ours == by.end()) return false;
        if (Low(name).find(Low(names::kProductNameA)) != name.npos) return true;
        std::lock_guard l(m); const auto [k, first] = known.try_emplace(path, false);
        if (first) k->second = std::any_of(ours->second.begin(), ours->second.end(), [&](const auto& o) { return Same(o, stored::Path(path)); });
        return k->second;
    }
};
#ifdef _WIN32
// the programs that use this file; false = the system does not say. A file that is not there is used by nobody
inline bool UsersOf(const std::filesystem::path& file, std::vector<ULONG_PTR>& pids)
{
    using Query = LONG(NTAPI*)(HANDLE, void*, void*, ULONG, int);   // NtQueryInformationFile; ntifs.h's class and answer, which the SDK does not name
    static const Query query = reinterpret_cast<Query>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationFile")));
    constexpr int kFileProcessIdsUsingFile = 47; constexpr LONG kLonger = LONG(0xC0000004); constexpr size_t kMost = size_t(1) << 20;   // kLonger: STATUS_INFO_LENGTH_MISMATCH
    struct Ids { ULONG count; ULONG_PTR id[1]; };
    const HANDLE h = CreateFileW(file.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND;
    LONG said = kLonger; struct { ULONG_PTR status, size; } state;
    for (std::vector<ULONG_PTR> room(512); query && said == kLonger && room.size() <= kMost; room.resize(room.size() + room.size()))
        if (said = query(h, &state, room.data(), ULONG(room.size() * sizeof room[0]), kFileProcessIdsUsingFile); said >= 0) { const Ids* ids = reinterpret_cast<const Ids*>(room.data()); pids.assign(ids->id, ids->id + ids->count); }
    CloseHandle(h);
    return said >= 0;
}
inline update::Users UsersOf(const Stands& of, const std::function<void()>& slow)
{
    namespace fs = std::filesystem;
    struct Said { std::mutex m; std::set<long> by; }; const auto said = std::make_shared<Said>(); update::Users who; const Answers places = of.said;
    if (places == Answers::Late) { who.unsaid = update::kNotInTime; return who; }
    Bounds left = kBounds; left.most -= std::chrono::duration_cast<Ms>(of.took);
    const Answers all = AskEach<fs::path>(of.files, [said](const fs::path& f) {
        std::vector<ULONG_PTR> pids; if (!UsersOf(f, pids)) return false;
        std::lock_guard l(said->m); for (const ULONG_PTR p : pids) if (p != GetCurrentProcessId()) said->by.insert(long(p));
        return true; }, slow, left);
    std::lock_guard l(said->m); bool walked = said->by.empty();
    if (!walked) EachProgram([&](long pid, const std::string& name) { walked = true; if (said->by.count(pid)) who.who += (who.who.empty() ? "" : ", ") + name + " (pid " + std::to_string(pid) + ")"; return false; });   // one that is not among them has ended meanwhile
    who.unsaid = all == Answers::Late ? update::kNotInTime : all == Answers::Some || places == Answers::Some || !walked ? update::kNotAsked : nullptr;
    return who;
}
#else
inline update::Users UsersOf(const Stands& of, const std::function<void()>& slow)
{
    namespace fs = std::filesystem; using Program = std::pair<long, std::string>;
    struct Look {   // read by every thread, and kept alive by those that never come back
        Copies copies; std::set<std::string> places; std::mutex m; std::map<long, std::string> by;
        explicit Look(const std::vector<fs::path>& files) : copies(files) {}
        bool Ours(const std::string& path) { return std::any_of(places.begin(), places.end(), [&](const std::string& p) { return path.starts_with(p) && (path.size() == p.size() || path[p.size()] == '/'); }) || copies.Is(path); }
    };
    const auto look = std::make_shared<Look>(of.files); update::Users who; std::error_code e; const Answers places = of.said;
    if (places == Answers::Late) { who.unsaid = update::kNotInTime; return who; }
    for (const fs::path& p : of.at) look->places.insert(fs::weakly_canonical(p, e).string());
    std::vector<Program> all; EachProgram([&](long pid, const std::string& name) { all.push_back({ pid, name }); return false; });
    Bounds left = kBounds; left.most -= std::chrono::duration_cast<Ms>(of.took);
    const Answers said = AskEach<Program>(all, [look](const Program& p) {
        const auto maps = [&] {
#ifdef __APPLE__
            proc_regionwithpathinfo r{};
            for (uint64_t at = 0; proc_pidinfo(pid_t(p.first), PROC_PIDREGIONPATHINFO, at, &r, sizeof r) == int(sizeof r); at = r.prp_prinfo.pri_address + r.prp_prinfo.pri_size)
                if (*r.prp_vip.vip_path && look->Ours(r.prp_vip.vip_path)) return true;
#else
            std::ifstream f("/proc/" + std::to_string(p.first) + "/maps");
            for (std::string l; std::getline(f, l);) if (const size_t at = l.find('/'); at != l.npos && look->Ours(l.substr(at))) return true;
#endif
            return false; };
        if (maps()) { std::lock_guard l(look->m); look->by.insert(p); }
        return true; }, slow, left);
    std::lock_guard l(look->m); for (const auto& [pid, name] : look->by) who.who += (who.who.empty() ? "" : ", ") + name + " (pid " + std::to_string(pid) + ")";
    who.unsaid = said == Answers::Late ? update::kNotInTime : said == Answers::Some || places == Answers::Some ? update::kNotAsked : nullptr;
    return who;
}
#endif
inline update::Users Holders(const std::vector<std::filesystem::path>& at, const std::function<void()>& slow = {}) { return UsersOf(FilesAt(at), slow); }
}  // namespace pm
