// pm::cost_file, what this PC measured on the disk: <data root>\costs\measured.json, the one place for every player, engine and system
// (logic/measure/cost_store.h has the form and the rules). Beside it the user's own figures, costs\user.json (logic/auto/first_costs.h; read with the
// presets: policy_files.h Bind). A save takes what another player wrote meanwhile into account and never leaves half a file
#pragma once
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include "../../base/patient.h"
#include "../../engine/include/pushmpc/pm_data_root.h"   // DataPath
#include "../../engine/include/pushmpc/pm_names.h"
#include "../../logic/measure/cost_store.h"
#include "../../logic/measure/trial.h"
#include "../os/own_folder.h"
#include "../os/writer_lock.h"

namespace pm::cost_file {

inline const char *const kMeasured = "measured.json", *const kUser = "user.json", *const kTrials = "trials.json";   // trials: what the trials have done (trial.h TrialState)
inline std::wstring Folder() { return DataPath(L"costs"); }

// What a film's end stores: the player has stopped and a person waits for it, so another writer is waited for no longer than nobody notices. A figure lost there is measured by the next film
inline constexpr uint32_t kFilmEndMs = 100;
// a file's text, empty where there is none. One that another program holds for a moment is asked for again; read: false = it is there and could not be read, so nobody may take it for empty
inline std::string Bytes(const std::filesystem::path& file, bool* read = nullptr, uint32_t waitMs = kFilmEndMs)
{
    std::stringstream b;
    const bool known = Patiently([&] { if (std::ifstream in(file, std::ios::binary); in) { b << in.rdbuf(); return true; } std::error_code ec; return !std::filesystem::exists(file, ec) && !ec; }, std::chrono::milliseconds(waitMs));
    if (read) *read = known;
    return b.str();
}
// a file that is not there or broken: an empty store
inline measure::StoredCosts Load(const std::wstring& folder = Folder()) { return folder.empty() ? measure::StoredCosts{} : measure::StoredCosts::read(Bytes(std::filesystem::path(folder) / kMeasured)); }

#ifndef _WIN32
inline std::string LockFile(const std::filesystem::path& dir) { return dir.string() + ".lock"; }   // a writer's, beside the folder
#endif

// change(the file's text as it is on the disk now) = the new one, written whole, one writer at a time, waited for waitMs at most
template <class Change> StoreSave Rewrite(const char* file, Change&& change, const std::wstring& folder, uint32_t waitMs = WriterLock::kWaitMs)
{
    namespace fs = std::filesystem;
    if (folder.empty()) return StoreSave::Failed;
    std::error_code ec;
    const fs::path dir(folder), to = dir / file, part = dir / (std::string(file) + ".tmp");
    fs::create_directories(dir, ec);
#ifdef _WIN32
    const WriterLock lock(names::kCostWriteMutexWin, waitMs);
#else
    const WriterLock lock(LockFile(dir).c_str(), waitMs);
#endif
    if (!lock.held()) return StoreSave::Busy;
    bool read = false; const std::string was = Bytes(to, &read, waitMs); if (!read) return StoreSave::Failed;   // what stands there stays
    const std::string now = change(was);
    if (now == was) return StoreSave::Unchanged;
    if (!(std::ofstream(part, std::ios::binary) << now << std::flush)) return StoreSave::Failed;
    if (Patiently([&] { fs::rename(part, to, ec); return !ec; }, std::chrono::milliseconds(waitMs))) return StoreSave::Ok;
    fs::remove(part, ec);
    return StoreSave::Failed;
}
// change(the store)
template <class Change> StoreSave Update(Change&& change, const std::wstring& folder = Folder(), uint32_t waitMs = WriterLock::kWaitMs)
{
    return Rewrite(kMeasured, [&](const std::string& was) { measure::StoredCosts s = measure::StoredCosts::read(was); change(s); return s.text(); }, folder, waitMs);
}
inline StoreSave Add(const measure::StoredCosts& mine, const std::wstring& folder = Folder(), uint32_t waitMs = WriterLock::kWaitMs) { return Update([&](measure::StoredCosts& s) { s.merge(mine); }, folder, waitMs); }

inline int64_t NowMs() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }   // since 1970
// one run that measures at a time on this PC; held: it is this one
struct OneRun : WriterLock {
#ifdef _WIN32
    explicit OneRun(uint32_t waitMs = 0) : WriterLock(names::kTrialsMutexWin, waitMs) {}
#else
    explicit OneRun(uint32_t waitMs = 0) : WriterLock((Folder8() + "/" + kFile).c_str(), waitMs) {}
    static constexpr const char* kFile = "trials.lock";
    static std::string Folder8() { const std::filesystem::path d(Folder()); std::error_code e; std::filesystem::create_directories(d, e); return d.string(); }
#endif
};
// held by who wants that run over, before it waits for anything the run holds: the run looks for it as often as for a video (measure.h StopOf). A lock, so nothing is left of one that broke off
struct EndRun : WriterLock {
#ifdef _WIN32
    explicit EndRun(uint32_t waitMs = kWaitMs) : WriterLock((std::wstring(names::kTrialsMutexWin) + L".End").c_str(), waitMs) {}
#else
    explicit EndRun(uint32_t waitMs = kWaitMs) : WriterLock((OneRun::Folder8() + "/" + kFile).c_str(), waitMs) {}
    static constexpr const char* kFile = "trials.end";
#endif
};
inline bool ToEnd()   // asked by the run
{
#ifndef _WIN32
    std::error_code ec; if (!std::filesystem::exists(std::filesystem::path(Folder()) / EndRun::kFile, ec)) return false;   // nobody asked yet, and a look makes no file
#endif
    return !EndRun(0).held();
}
// what the trials have done on this PC (pc: its card, driver and parts); change(it)
inline const char* const kPlayerTrials = "trials-kodi.json";   // the state of a runner inside a player (between_films.cpp): it knows the PC by the engine's version alone, so in one file each would begin the other's search anew
inline const char* const kTrialFiles[] = { kTrials, kPlayerTrials };   // every runner's: "Measure again" empties them, an uninstall takes them along
inline measure::TrialState Trials(const std::string& pc, const char* file = kTrials) { const std::wstring at = Folder(); return measure::TrialState::For(at.empty() ? "" : Bytes(std::filesystem::path(at) / file), pc, NowMs()); }
template <class Change> StoreSave ChangeTrials(const std::string& pc, Change&& change, const char* file = kTrials, uint32_t waitMs = WriterLock::kWaitMs)
{
    return Rewrite(file, [&](const std::string& was) { measure::TrialState s = measure::TrialState::For(was, pc, NowMs()); change(s); return s.Text(); }, Folder(), waitMs);
}
// "Measure again": every engine's figures and refusals go, and what the trials have done
inline void Again()
{
    Update([](measure::StoredCosts& s) { s.forget(""); });
    for (const char* file : kTrialFiles) Rewrite(file, [](const std::string&) { return std::string("{}\n"); }, Folder());
}

// An uninstall: all that was measured here goes; the user's own figures stay, and the folder with them. A run that still measures was asked to end (EndRun) and is waited for.
// false: it did not, and everything stays
inline constexpr uint32_t kRunEndMs = 5000;
inline bool Forget(uint32_t waitMs = kRunEndMs)
{
    namespace fs = std::filesystem;
    const fs::path dir(Folder());
    std::error_code ec;
    if (dir.empty()) return true;
    if (fs::exists(dir, ec)) {
        const OneRun last(waitMs);
        if (!last.held()) return false;
        const auto away = [&](const char* file) { for (const char* end : { "", ".tmp" }) fs::remove(dir / (std::string(file) + end), ec); };
        away(kMeasured); for (const char* file : kTrialFiles) away(file);
#ifndef _WIN32
        for (const char* file : { OneRun::kFile, EndRun::kFile }) fs::remove(dir / file, ec);
#endif
    }
    RemoveEmpty(dir);
#ifndef _WIN32
    fs::remove(LockFile(dir), ec);
#endif
    return true;
}

}  // namespace pm::cost_file
