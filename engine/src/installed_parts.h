// installed_parts.h: the core's look at the install record (logic/components/installed.h): may this part, or this file of it, be used here.
// The record is the one of the install this core runs in: <install>\runtime is PushFPS's application root (RuntimePaths.h). The players' notes
// (below the data root) are folded in here, in memory: a method, or a part, whose last two starts a player did not come back from is
// refused with this core, driver and card. Who knows the card names it; without one the answer is for the PC: yes when one of its cards may. Built into pm_methods, so the parts' host (pushmpc/method_host.h) and the core ask the same one.
#pragma once
#include "../../logic/components/installed.h"
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace pushmpc::installed {
using On = pm::components::On;
const std::vector<On>& Cards();   // this PC's cards, each with its driver, Windows' software adapter only where there is no other; never empty
On OnOf(uint64_t luid);           // the card behind an adapter, any of them
// what the record says of a part. files: FilesId of it, core: the core's version there ("" = no record); refused: what it bars, of the methods too (pm::components::Barred);
// passed: the methods that ran here (names of the catalogue), with their core and driver
struct Answer { pm::components::Verdict verdict; std::string files, core; std::vector<pm::components::Refusal> refused; pm::components::Passed passed; };
enum class Look { Sizes, Bytes };   // Sizes: a report (cheap); Bytes: the whole file, before it is loaded
// file empty = every file the record names; on null = no card named; root empty = this core's install
Answer Ask(const char* part, const std::filesystem::path& file, Look look, const On* on = nullptr, const std::filesystem::path& root = {});
pm::components::Verdict Whole(const char* part, Look look, const On* on = nullptr);             // every file the part's record names
pm::components::Verdict One(const char* part, const std::filesystem::path& file, Look look);     // the file at the path that is about to be loaded
struct SelfTest { SelfTest(); ~SelfTest(); };   // while one lives this process is the self-test: its own earlier word does not keep it from asking again, a player's does
std::filesystem::path FileOf(const char* part, std::string_view name);                           // where the part's file of this name lies; empty = none
std::string Version(const char* part);                                                           // as the record says it; "" = not recorded
std::string Hash(const std::filesystem::path& file);                                             // SHA-256, kept while the file's size and write time stay
}  // namespace pushmpc::installed
