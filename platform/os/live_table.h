// Where the records of what plays (logic/status/live.h) are kept: one small file per playing video in <data root>/<kLiveFolder>, held open
// by its player from the first record to the video's end. A record lives as long as its player holds the file: Windows takes the file away
// with the last handle, so also when the player is killed; elsewhere the player's flock ends with it. A file nobody holds (a power cut, a kill
// off Windows) is dead, and whoever looks takes it away. No heartbeat and no timer. The app's signal is platform/os/live_watch.h.
#pragma once
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>
#include "../../engine/include/pushmpc/pm_data_root.h"
#include "app_start.h"
#ifdef _WIN32
#include "win.h"
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace pm { namespace live {

inline std::filesystem::path Folder()
{
#ifdef _WIN32
    return std::filesystem::path(DataPath(names::kLiveFolder));
#else
    const std::vector<std::string> r = DataRoots(stored::Bytes(names::kLiveFolder));
    return r.empty() ? std::filesystem::path() : std::filesystem::path(r[0]);
#endif
}
inline constexpr size_t kMost = 16384;   // a longer file is no record

#ifdef _WIN32
using File = HANDLE;
inline const File kNoFile = INVALID_HANDLE_VALUE;
inline uint32_t Self() { return GetCurrentProcessId(); }
// a new file, held by this process alone as its writer
inline File Hold(const std::filesystem::path& p)
{
    return CreateFileW(p.c_str(), GENERIC_WRITE | DELETE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
}
inline void Write(File f, const std::string& t)   // in one call; the time, set by hand, tells a watcher at once (a cached write alone does not)
{
    OVERLAPPED at{}; DWORD n = 0; FILETIME now;
    WriteFile(f, t.data(), DWORD(t.size()), &n, &at);
    GetSystemTimeAsFileTime(&now); SetFileTime(f, nullptr, nullptr, &now);
}
inline void LetGo(File f, const std::filesystem::path&) { CloseHandle(f); }
// the text; dead = nobody holds it
inline std::string Look(const std::filesystem::path& p, bool& dead)
{
    const auto open = [&](DWORD share) { return CreateFileW(p.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING, 0, nullptr); };
    if (const File alone = open(FILE_SHARE_READ | FILE_SHARE_DELETE); alone != kNoFile) { CloseHandle(alone); dead = true; return {}; }   // a writer refuses that
    std::string t; DWORD n = 0;
    if (const File f = open(FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE); f != kNoFile) {
        t.resize(kMost);
        if (!ReadFile(f, t.data(), DWORD(t.size()), &n, nullptr)) n = 0;
        CloseHandle(f);
    }
    t.resize(n);
    return t;
}
#else
using File = int;
inline constexpr File kNoFile = -1;
inline uint32_t Self() { return uint32_t(::getpid()); }
inline File Hold(const std::filesystem::path& p)   // locked under another name first: a look never finds it unheld
{
    std::filesystem::path made = p; made += ".new";
    const File f = ::open(made.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, S_IRUSR | S_IWUSR);
    if (f < 0) return kNoFile;
    if (::flock(f, LOCK_EX | LOCK_NB) == 0 && ::link(made.c_str(), p.c_str()) == 0) { ::unlink(made.c_str()); return f; }
    ::unlink(made.c_str()); ::close(f);
    return kNoFile;
}
inline void Write(File f, const std::string& t) { if (::pwrite(f, t.data(), t.size(), 0) < 0) return; }
inline void LetGo(File f, const std::filesystem::path& p) { ::unlink(p.c_str()); ::close(f); }
inline std::string Look(const std::filesystem::path& p, bool& dead)
{
    const File f = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
    if (f < 0) return {};
    std::string t(kMost, '\0');
    dead = ::flock(f, LOCK_SH | LOCK_NB) == 0;   // given back with the close
    const auto n = ::pread(f, t.data(), t.size(), 0);
    ::close(f);
    t.resize(n > 0 && !dead ? size_t(n) : 0);
    return t;
}
#endif

// One playing video's file. Nothing is made before the first record; a folder that cannot be written costs the record, never the video.
class Slot {
public:
    Slot() = default;
    Slot(const Slot&) = delete; Slot& operator=(const Slot&) = delete;
    ~Slot() { if (m_file != kNoFile) LetGo(m_file, m_path); }
    void Put(std::string text)
    {
        constexpr int kTries = 64;   // videos of one process at once, over all its modules
        if (m_file == kNoFile) {
            const std::filesystem::path d = Folder(); std::error_code e;
            if (d.empty()) return;
            std::filesystem::create_directories(d, e);
            for (int i = 0; i < kTries && m_file == kNoFile; ++i) m_file = Hold(m_path = d / (std::to_string(Self()) + "-" + std::to_string(i)));
            if (m_file == kNoFile) return;
            StartTray();   // the app's icon comes with the first record and goes with the last player
        }
        m_most = (std::max)(m_most, text.size());   // a shorter record over a longer one: blanks to its end
        text.resize(m_most, ' ');
        Write(m_file, text);
    }

private:
    std::filesystem::path m_path;
    File m_file = kNoFile;
    size_t m_most = 0;
};

// the records of every video that plays now; a dead one's file goes. file: "<the player's process>-<its video>"
struct Seen { std::string file, text; };
inline std::vector<Seen> List()
{
    std::vector<Seen> v; std::error_code e;
    for (std::filesystem::directory_iterator i(Folder(), e), end; !e && i != end; i.increment(e)) {
        bool dead = false; std::string t = Look(i->path(), dead);
        std::error_code gone;
        if (dead) std::filesystem::remove(i->path(), gone);
        else if (!t.empty()) v.push_back({ i->path().filename().string(), std::move(t) });
    }
    std::sort(v.begin(), v.end(), [](const Seen& a, const Seen& b) { return a.file < b.file; });
    return v;
}

} }  // namespace pm::live
