// This PC as the players' rules ask it (logic/players/players.h Pc), for the companion app and the program that changes a connection:
// Windows: player_files.h behind that interface; Linux and macOS: the table's paths, the running programs (holders.h) and the bundle's version.
#pragma once
#include "../../base/env.h"
#include "../../logic/players/players.h"
#ifdef _WIN32
#include "player_files.h"
#else
#include "holders.h"
#endif

namespace pm { namespace players {

#ifdef _WIN32
struct WinPc : Pc {
    std::vector<fs::path> Files(const Row& r) const override { const auto f = FindPlayerFiles(r); return { f.begin(), f.end() }; }
    std::string Version(const fs::path& p) const override { return stored::Bytes(FileVersionOf(p.wstring())); }
    std::vector<std::string> Running() const override { return RunningPrograms(); }
    bool Entry(const std::string& key, const std::string& value, int on) const override { return FilterEntryOn(stored::Wide(key), stored::Wide(value), DWORD(on)); }
};
#endif
// Linux and macOS; Windows builds it too, for the contract checks and the scripts' tests (no program runs there)
struct PosixPc : Pc {
    fs::path Place(std::string_view name) const override
    {
        const bool config = name == "CONFIG"; const fs::path home = stored::Path(pm_env_str("HOME"));
        if (name == "HOME") return home;
        if (!config && name != "DATA") return {};
        const std::string said = pm_env_str(config ? "XDG_CONFIG_HOME" : "XDG_DATA_HOME");
        return said.starts_with('/') ? stored::Path(said) : home.empty() ? home : home / (config ? ".config" : ".local/share");
    }
    // as on Windows (player_files.h): %PATH% = each of its folders; a folder counts when it holds a file of the row, in the files' order; a row
    // without one takes any path that is there. Then where a source of the row lies while it is installed (Flathub, snap)
    std::vector<fs::path> Files(const Row& r) const override
    {
        constexpr char kBetween = fs::path::preferred_separator == '/' ? ':' : ';';
        std::vector<fs::path> in, hits; std::error_code e;
        for (auto p = r.path; p && *p; ++p) {
            if (std::string_view(*p) != "%PATH%") { in.push_back(At(*this, "", *p)); continue; }
            const std::string path = pm_env_str("PATH");
            for (const std::string_view dir : ListArg(path, kBetween)) if (!dir.empty()) in.push_back(stored::Path(dir));
        }
        for (auto f = r.file; f && *f; ++f) for (const fs::path& d : in) if (!d.empty() && fs::is_regular_file(d / *f, e)) hits.push_back(d / *f);
        if (!r.file) std::copy_if(in.begin(), in.end(), std::back_inserter(hits), [&](const fs::path& p) { return !p.empty() && fs::exists(p, e); });
        for (int i = 0; i < r.sourceCount; i++) for (auto p = r.sources[i].at; p && *p; ++p) if (const fs::path at = At(*this, "", *p); !at.empty() && fs::exists(at, e)) hits.push_back(at);
        return hits;
    }
    std::string Version(const fs::path& p) const override   // a Mac bundle's, where its description is text; a Linux program says its version only when it runs
    {
        bool there = false; const std::string t = components::ReadText(p / "Contents" / "Info.plist", there);
        constexpr std::string_view kKey = "<key>CFBundleShortVersionString</key>", kOpen = "<string>";
        const size_t at = t.find(kKey), a = at == t.npos ? at : t.find(kOpen, at), b = a == t.npos ? a : t.find('<', a + kOpen.size());
        return b == t.npos ? "" : t.substr(a + kOpen.size(), b - a - kOpen.size());
    }
    std::vector<std::string> Running() const override
    {
        std::vector<std::string> all;
#ifndef _WIN32
        EachProgram([&](long pid, const std::string& name) {
#ifndef __APPLE__   // the program's file beside the short name; it can be read for this user's own programs only, and only those count
            std::error_code e; const fs::path file = fs::read_symlink("/proc/" + std::to_string(pid) + "/exe", e);
            if (e) return false;
            all.push_back(Lower(file.filename().string()));
#else
            (void)pid;
#endif
            all.push_back(Lower(name));
            return false;
        });
#endif
        return all;
    }
};
#ifdef _WIN32
using ThisPc = WinPc;
#else
using ThisPc = PosixPc;
#endif

} }  // namespace pm::players
