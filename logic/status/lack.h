// What the user switched on and does not run in this film, and why, as data: the words are the app's (app/ui/live.js). It goes from who decides it to the record of what plays (live.h), also
// through an engine module's interface (pmeng.h), as one line of text. Pure. Contract: tests/contract/live.cpp
#pragma once
#include <algorithm>
#include <string>
#include <utility>
#include <vector>
#include "../number.h"   // Printed, ReadNumber: a dot, whatever language the player has set

namespace pm { namespace live {

// row: the setting's name in the store. why: "" it runs; slow: a picture would take `takes` ms and the film leaves `left`; noCard, noLibrary: the same on the processor, and no graphics card can
// do it: none that is there, or there is no Vulkan (on a Mac: MoltenVK); size: a picture of takes x left cannot be measured; onCard: the pictures stay on the graphics card, where nobody
// can do it here; fewPictures: the player has none for one that waits; screen: the player says that the screen shows no HDR; macScreen: a Mac says it of the one the film is on, and the film stays as it is; failed: it could not go on in the film; method: the frame generation method that runs has no such step; refused: the driver did not switch it on for the film's screen; dolby: the film's colours are Dolby Vision's own, which only the player makes colours of; oldCore: the installed core is older than the player's part and does not have it; output: only PushMPC's own video output for that player draws it, and the film is shown by another one; noCuda: the graphics driver is there without its CUDA library (platform/gpu/nvidia/cuda_there.h); other: the log says it.
// An app that is older than its player meets a word it does not know: it says that the setting does not run, and no more
struct Lack { std::string row, why; double takes = 0, left = 0; bool operator==(const Lack&) const = default; };
// stays: it runs all the same. The user switched it on by hand, which no plan of ours takes back (Colour vision assist), and not even the film's own pictures keep up with it: the app says so, and that it can be switched off
inline constexpr const char* kStays = "stays";
inline bool Runs(const Lack& l) { return l.why.empty() || l.why == kStays; }
inline std::string StaysWords(const std::string& why) { return "stays as you switched it on, expect dropped frames: " + why; }   // for a log
// the engine that a film was meant for was not opened, since a call of an earlier film stands in it (EnginesAway): it lacks beside whatever runs in its place, in the one record of the film
inline Lack EngineAway() { return { "Engine", "away" }; }

inline std::string LackText(const Lack& l) { return l.row + (l.why.empty() ? "" : " " + l.why + Printed(" %.1f %.1f", l.takes, l.left)); }   // the name alone: it runs
inline Lack ReadLack(const std::string& text)
{
    std::string word[4]; size_t at = 0; for (std::string& w : word) { const size_t end = text.find(' ', at); w = text.substr(at, end - at); at = end == text.npos ? text.size() : end + 1; }
    return { word[0], word[1], ReadNumber(std::string_view(word[2])), ReadNumber(std::string_view(word[3])) };
}

// ... and several of one engine in that one line, a row each (an engine module whose grain removal and whose Colour vision assist are not its engine's)
inline std::vector<Lack> ReadLacks(const std::string& text)
{
    std::vector<Lack> all; for (size_t at = 0; at < text.size();) { const size_t end = std::min(text.find(';', at), text.size()); if (end > at) all.push_back(ReadLack(text.substr(at, end - at))); at = end + 1; }
    return all;
}
inline std::string WithLack(const std::string& text, const Lack& l)
{
    std::string t; for (const Lack& x : ReadLacks(text)) if (x.row != l.row) t += LackText(x) + ";";
    return t + LackText(l);
}

// ... and in a record: each row has one place, which it keeps. true: that is news
inline bool Takes(std::vector<Lack>& all, const Lack& l)
{
    const auto was = std::find_if(all.begin(), all.end(), [&](const Lack& x) { return x.row == l.row; });
    if (was == all.end()) { if (!l.why.empty()) all.push_back(l); return !l.why.empty(); }
    if (*was == l) return false;
    if (l.why.empty()) all.erase(was); else *was = l;
    return true;
}

} }  // namespace pm::live
