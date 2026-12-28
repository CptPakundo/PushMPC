// pm::cost_file, what this PC measured on the disk: <data root>\costs\measured.json, the one place for every player, engine and system
// (logic/measure/cost_store.h has the form and the rules). Beside it the user's own figures, costs\user.json (logic/auto/first_costs.h; read with the
// presets: policy_files.h Bind). A save takes what another player wrote meanwhile into account and never leaves half a file
#pragma once
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include "../../engine/include/pushmpc/pm_data_root.h"   // DataPath
#include "../../engine/include/pushmpc/pm_names.h"
#include "../../logic/measure/cost_store.h"
#include "../../logic/measure/trial.h"
#include "../os/writer_lock.h"

namespace pm::cost_file {

inline const char *const kMeasured = "measured.json", *const kUser = "user.json", *const kTrials = "trials.json";   // trials: what the trials have done (trial.h TrialState)
inline std::wstring Folder() { return DataPath(L"costs"); }

inline std::string Bytes(const std::filesystem::path& file) { std::ifstream in(file, std::ios::binary); std::stringstream b; b << in.rdbuf(); return b.str(); }
// a file that is not there or broken: an empty store
inline measure::StoredCosts Load(const std::wstring& folder = Folder()) { return folder.empty() ? measure::StoredCosts{} : measure::StoredCosts::read(Bytes(std::filesystem::path(folder) / kMeasured)); }

// What a film's end stores: the player has stopped and a person waits for it, so another writer is waited for no longer than nobody notices. A figure lost there is measured by the next film
inline constexpr uint32_t kFilmEndMs = 100;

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
    const WriterLock lock((dir.string() + ".lock").c_str(), waitMs);
#endif
    if (!lock.held()) return StoreSave::Busy;
    const std::string was = Bytes(to), now = change(was);
    if (now == was) return StoreSave::Unchanged;
    if (!(std::ofstream(part, std::ios::binary) << now)) return StoreSave::Failed;
    fs::rename(part, to, ec);
    if (!ec) return StoreSave::Ok;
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
    OneRun() : WriterLock(names::kTrialsMutexWin, 0) {}
#else
    OneRun() : WriterLock((Folder8() + "/trials.lock").c_str(), 0) {}
private:
    static std::string Folder8() { const std::filesystem::path d(Folder()); std::error_code e; std::filesystem::create_directories(d, e); return d.string(); }
#endif
};
// what the trials have done on this PC (pc: its card, driver and parts); change(it)
inline measure::TrialState Trials(const std::string& pc) { const std::wstring at = Folder(); return measure::TrialState::For(at.empty() ? "" : Bytes(std::filesystem::path(at) / kTrials), pc, NowMs()); }
template <class Change> StoreSave ChangeTrials(const std::string& pc, Change&& change)
{
    return Rewrite(kTrials, [&](const std::string& was) { measure::TrialState s = measure::TrialState::For(was, pc, NowMs()); change(s); return s.Text(); }, Folder());
}
// "Measure again": every engine's figures and refusals go, and what the trials have done
inline void Again()
{
    Update([](measure::StoredCosts& s) { s.forget(""); });
    Rewrite(kTrials, [](const std::string&) { return std::string("{}\n"); }, Folder());
}

}  // namespace pm::cost_file
