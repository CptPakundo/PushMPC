// What a player last said of its screen (logic/display/film_screen.h), kept for its next start: <data root>\screens\<player>.txt
#pragma once
#include "../../logic/display/film_screen.h"
#include "../store/cost_file.h"   // Rewrite: one writer at a time, never half a file

namespace pm::display {

inline std::wstring SaidFolder() { return DataPath(L"screens"); }
inline std::string SaidName(const std::string& player) { return player + ".txt"; }
inline ScreenSaid LoadSaid(const std::string& player) { const std::wstring at = SaidFolder(); return at.empty() ? ScreenSaid{} : ReadSaid(cost_file::Bytes(std::filesystem::path(at) / SaidName(player))); }
inline void SaveSaid(const std::string& player, const ScreenSaid& s) { cost_file::Rewrite(SaidName(player).c_str(), [&](const std::string&) { return SaidText(s); }, SaidFolder(), cost_file::kFilmEndMs); }

}  // namespace pm::display
