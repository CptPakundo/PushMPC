// This PC as the players' rules ask it (logic/players/players.h Pc), Windows: player_files.h behind that interface, for the companion app and
// the updater.
#pragma once
#ifdef _WIN32
#include "../../logic/players/players.h"
#include "player_files.h"

namespace pm { namespace players {

struct WinPc : Pc {
    std::vector<fs::path> Files(const Row& r) const override { const auto f = FindPlayerFiles(r); return { f.begin(), f.end() }; }
    std::string Version(const fs::path& p) const override { return stored::Bytes(FileVersionOf(p.wstring())); }
    std::vector<std::string> Running() const override { return RunningPrograms(); }
    bool Entry(const std::string& key, const std::string& value, int on) const override { return FilterEntryOn(stored::Wide(key), stored::Wide(value), DWORD(on)); }
};

} }  // namespace pm::players
#endif
