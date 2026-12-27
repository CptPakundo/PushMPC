// Does a player run with PushMPC's files now, on every system: who plays a video, by its own record (live_table.h), and who runs from one of the folders players load programs from
// (logic/components/operations.h PlayersFolders; holders.h). A player with a record may have read a part's files and closed them, or have PushMPC from somewhere else (Homebrew's copy in IINA).
// The record costs next to nothing and is an answer by itself; every running program is looked at only without one
#pragma once
#include "../../logic/json.h"
#include "holders.h"
#include "live_table.h"
#include <optional>

namespace pm {
class Players {   // for one run: the folders are walked once
    std::vector<std::filesystem::path> folders; std::optional<Stands> files;
public:
    Players(const std::filesystem::path& root, const std::vector<std::string>& below) { for (const std::string& f : below) folders.push_back(root / stored::Path(f)); }
    static update::Users Films()
    {
        update::Users who;
        for (const live::Seen& s : live::List()) {   // "<the player's process>-<its video>"
            const std::string by = " (pid " + s.file.substr(0, s.file.find('-')) + ")"; if (who.who.find(by) != who.who.npos) continue;
            JValue v; std::string err, name; if (JsonParse(s.text, v, err)) name = v.str("player");
            who.who += (who.who.empty() ? "" : ", ") + (name.empty() ? std::string("a player") : name) + by;
        }
        return who;
    }
    update::Users Playing(const std::function<void()>& slow = {})
    {
        if (const update::Users film = Films()) return film;
        if (!files || files->said != Answers::All) files = FilesAt(folders); else files->took = {};
        const update::Users who = UsersOf(*files, slow);
        return who ? who : Films();   // one that began while the programs were looked at
    }
};
}  // namespace pm
