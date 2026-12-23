// Who has a part's files loaded now (Linux, macOS): the programs that map a file below the folder, or a library of the same file name somewhere
// else: a part's script copies it to where a player looks for it (VLC's plugins, a Flatpak's data), and the names are PushMPC's own.
// Windows: the updater's FindHolders (the Restart Manager). Only this user's programs can be seen; "" = nobody. EachProgram = the one walk over them.
#pragma once
#ifndef _WIN32
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <unistd.h>
#ifdef __APPLE__
#include <libproc.h>
#include <vector>
#endif

namespace pm {
// f(process id, name) for every program but this one, until f says true; name: the system's short one (Linux: at most 15 characters)
template <class F> void EachProgram(F&& f) {
#ifdef __APPLE__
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
inline std::string Holders(const std::filesystem::path& folder) {
    namespace fs = std::filesystem; std::error_code e; std::set<std::string> names;
    const std::string below = fs::weakly_canonical(folder, e).string() + "/";
    for (fs::recursive_directory_iterator i(folder, e), none; !e && i != none; i.increment(e)) if (i->path().extension() == ".so" || i->path().extension() == ".dylib") names.insert(i->path().filename().string());
    const auto ours = [&](const std::string& path) { return path.rfind(below, 0) == 0 || names.count(path.substr(path.find_last_of('/') + 1)) > 0; };
    std::string who; const auto add = [&](const std::string& name, long pid) { who += (who.empty() ? "" : ", ") + name + " (pid " + std::to_string(pid) + ")"; };
    EachProgram([&](long pid, const std::string& name) {
#ifdef __APPLE__
        proc_regionwithpathinfo r{};
        for (uint64_t at = 0; proc_pidinfo(pid_t(pid), PROC_PIDREGIONPATHINFO, at, &r, sizeof r) == int(sizeof r); at = r.prp_prinfo.pri_address + r.prp_prinfo.pri_size)
            if (*r.prp_vip.vip_path && ours(r.prp_vip.vip_path)) { add(name, pid); break; }
#else
        std::ifstream maps("/proc/" + std::to_string(pid) + "/maps");
        for (std::string l; std::getline(maps, l);) if (const size_t at = l.find('/'); at != l.npos && ours(l.substr(at))) { add(name, pid); break; }
#endif
        return false;
    });
    return who;
}
}  // namespace pm
#endif
