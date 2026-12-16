// The part of the host Linux and macOS share (platform_posix.h).
#include <cstring>
#include <filesystem>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include "../../platform/store/system_store.h"
#include "platform.h"
#include "platform_posix.h"

namespace pm { namespace app { namespace os {
namespace {
int g_lock = -1, g_socket = -1;

// the names table's path: a folder of this user that goes with the session, else (no such folder) the app's own data folder
std::filesystem::path SocketPath()
{
#ifdef __APPLE__
    std::error_code e;
    return std::filesystem::temp_directory_path(e) / names::kAppSocketMacA;   // a Mac's temp folder is the user's own
#else
    constexpr std::string_view name = names::kAppSocketLinuxA, data = names::kAppDataLinuxA;
    if (const std::string run = pm_env_str("XDG_RUNTIME_DIR"); !run.empty()) return run + std::string(name.substr(name.find('/')));
    return std::filesystem::path(pm_env_str("HOME") + std::string(data.substr(1))) / std::filesystem::path(name).filename();
#endif
}
int Connect(const std::filesystem::path& p, bool listening)
{
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (p.native().size() >= sizeof a.sun_path) return -1;
    std::memcpy(a.sun_path, p.c_str(), p.native().size());
    const int s = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (s < 0) return -1;
    ::fcntl(s, F_SETFD, FD_CLOEXEC);
    const sockaddr* at = reinterpret_cast<const sockaddr*>(&a);
    const bool ok = listening ? ::bind(s, at, sizeof a) == 0 && ::listen(s, SOMAXCONN) == 0 && ::fcntl(s, F_SETFL, O_NONBLOCK) == 0 : ::connect(s, at, sizeof a) == 0;
    if (!ok) ::close(s);
    return ok ? s : -1;
}
}  // namespace

bool Claim(bool ask)
{
    const std::filesystem::path at = SocketPath(), lock = at.string() + ".lock";
    std::error_code e;
    if (std::filesystem::create_directories(at.parent_path(), e)) std::filesystem::permissions(at.parent_path(), std::filesystem::perms::owner_all, e);
    g_lock = ::open(lock.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, S_IRUSR | S_IWUSR);
    if (g_lock >= 0 && ::flock(g_lock, LOCK_EX | LOCK_NB) != 0) {
        if (const int s = ask ? Connect(at, false) : -1; s >= 0) ::close(s);   // the call itself says it; nobody listens yet = its window is just opening
        return false;
    }
    ::unlink(at.c_str());   // left by a run that was ended: the lock says nobody has it
    g_socket = Connect(at, true);
    return true;
}
bool Release()   // the loop that waits on the socket has ended
{
    if (g_socket >= 0 && Told()) return true;
    if (g_socket >= 0) { ::unlink(SocketPath().c_str()); ::close(g_socket); }
    if (g_lock >= 0) ::close(g_lock);
    g_socket = g_lock = -1;
    return false;
}
int Listener() { return g_socket; }
bool Told()
{
    bool any = false;
    for (int s; (s = ::accept(g_socket, nullptr, nullptr)) >= 0; any = true) ::close(s);
    return any;
}

std::string SettingsFolder()
{
    const std::filesystem::path at = std::filesystem::path(store::SettingsIni()).parent_path();
    std::error_code e;
    std::filesystem::create_directories(at, e);
    return at.string();
}
bool SettingsChanged()   // the text decides: a save comes as several notices, and players keep other files beside it
{
    static std::string was;
    std::string now = ini::Text(store::SettingsIni());
    std::swap(was, now);
    return was != now;
}

} } }  // namespace pm::app::os
