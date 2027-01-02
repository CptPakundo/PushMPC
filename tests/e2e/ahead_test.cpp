// ahead_test: the program that reads a film ahead (engines/ahead) and a player's side of it (platform/ahead/client.h), together. No window, no player.
//   ahead_test [--program <PushMpcAhead.exe>]                          what it says of a film it cannot read, and how it ends
//   ahead_test --module play --film <file> --answers <file.csv> [...]     a player that is a clock: the answers for the whole film (the program's --out) say what its guard would have measured.
//       --seeks <s,s,...> --hold <s of the clock between them> --at <s> --spare <ms> --shift <s: the player's clock against the file's> --paused 1
#include "logic_test.h"
#include <cmath>
#include <fstream>
#include "../../base/env.h"
#include "../../platform/ahead/seat.h"
#include "../../platform/ahead/kept.h"
#include "../../platform/gpu/adapter.h"

namespace {
using namespace pm::ahead;
using logic_test::Option;
std::wstring Beside(const wchar_t* name) { wchar_t self[MAX_PATH * 4]; GetModuleFileNameW(nullptr, self, DWORD(std::size(self))); return std::filesystem::path(self).replace_filename(name).wstring(); }
std::wstring Program() { const std::string p = Option("program"); return p.empty() ? Beside((std::wstring(L"bin\\") + pm::names::kAheadExe).c_str()) : pm::stored::Wide(p); }
template <class Is> bool Within(double s, Is&& is) { for (const double end = pm::MonoS() + s; pm::MonoS() < end; Sleep(5)) if (is()) return true; return is(); }
}  // namespace

LOGIC_MODULE(ahead_ends) {
    const std::filesystem::path dir = pm::DataPath(L"ahead-test"); std::filesystem::create_directories(dir);
    { std::ofstream(dir / "text.mkv") << "no film at all\n"; std::ofstream(dir / "list.m3u8") << "#EXTM3U\n#EXTINF:5,\nhttp://127.0.0.1:1/a.ts\n"; }
    const auto said = [&](const std::filesystem::path& film, State want, const char* why, const std::wstring& program = Program(), uint64_t card = 1) {   // 1: a card that no PC has
        Client c; c.Open({ film.wstring(), true }, card, program); c.Plays(0, 1, true);
        const bool is = Within(60, [&] { const auto s = c.Now(); return s.state == want && s.text.find(why) != std::string::npos; });
        CHECK_MSG(is, "%s: state %d, \"%s\", started %d times", film.filename().string().c_str(), int(c.Now().state), c.Now().text.c_str(), c.Now().starts);
        CHECK(c.WordOf(0, 417'083) == Word::Unknown);
        const double from = pm::MonoMs(); c.Close(); CHECK_MSG(pm::MonoMs() - from < 2000, "its end took %.0f ms", pm::MonoMs() - from);
        return c.Now().starts;
    };
    CHECK_EQ(said(dir / "text.mkv", State::Refused, "not a film"), 1);
    { Client c; c.Open({ (dir / "text.mkv").wstring() }, 0, Program()); c.Plays(0, 1, true); Sleep(300); const auto s = c.Now(); CHECK_MSG(s.state == State::Refused && !s.starts, "without the route's word: state %d, started %d times", int(s.state), s.starts); }
    CHECK_EQ(said(dir / "list.m3u8", State::Refused, ""), 1);
    CHECK_EQ(said(std::filesystem::path(Beside(L"data")) / "kodi_drain_h264.mkv", State::Refused, "graphics card"), 1);
    CHECK_EQ(said(dir / "nothing.mkv", State::Refused, "not a file"), 1);
    CHECK_EQ(said(dir / "text.mkv", State::Failed, "did not start", (dir / "no.exe").wstring()), 1);
    CHECK_EQ(said(dir / "text.mkv", State::Failed, "stopped", L"C:\\Windows\\System32\\whoami.exe"), 2);   // ends without a word: once more, and no third time
    CHECK_EQ(said(dir / "text.mkv", State::Opening, "not a word", L"C:\\Windows\\System32\\sort.exe"), 1);   // one that gets no turn says nothing
    if (const auto model = pm::MlRuntimeFolder() / "cut-model" / "transnetv2.onnx"; pm::FirstGpu().luid && !std::filesystem::exists(model)) CHECK_EQ(said(std::filesystem::path(Beside(L"data")) / "kodi_drain_h264.mkv", State::Failed, "network", Program(), 0), 1);
}

LOGIC_MODULE(ahead_seat) {   // one program for a process: the newest route has it, the same film goes on as it is, and nothing runs for a route that needs none
    const std::filesystem::path dir = pm::DataPath(L"ahead-test"); std::filesystem::create_directories(dir);
    for (const char* name : { "one.mkv", "two.mkv" }) std::ofstream(dir / name) << "no film at all\n";
    const auto wish = [&](const char* name, const std::wstring& program) { Seat::Wish w; w.source = Seat::SourceOf((dir / name).wstring()); w.card = 1; w.program = program; return w; };
    const auto starts = [](const Seat& s) { const auto now = s.Now(); return now ? now->starts : -1; };
    const auto refused = [](const Seat& s) { const auto now = s.Now(); return now && now->state == State::Refused; };
    for (const wchar_t* no : { L"http://127.0.0.1/a.mkv", L"\\\\.\\pipe\\a", L"a.mkv", L"" }) CHECK_MSG(!Seat::SourceOf(no).twice, "%ls", no);
    CHECK(Seat::SourceOf(L"C:\\a.mkv").twice && Seat::SourceOf(L"\\\\pc\\films\\a.mkv").twice);
    Seat a, b;
    CHECK(!a.Asks() && a.Shows(0, 1, true, false, 0) == Word::Unknown && starts(a) == -1);
    a.Keep(wish("one.mkv", (dir / "none.exe").wstring())); CHECK_EQ(starts(a), 0); CHECK(!a.Asks());   // the part is not installed: nothing is started
    a.Keep({}); a.Keep(wish("one.mkv", Program())); CHECK(Within(60, [&] { return refused(a); })); CHECK_EQ(starts(a), 1);
    a.Keep(wish("one.mkv", Program())); b.Keep(wish("one.mkv", Program())); Sleep(200); CHECK_EQ(starts(a), -1); CHECK(refused(b) && starts(b) == 1);
    b.Keep(wish("two.mkv", Program())); CHECK(!refused(b) && Within(60, [&] { return refused(b); }));
    a.Keep({}); CHECK(refused(b));   // one that has not the seat leaves nothing
    b.Keep({}); CHECK(starts(a) == -1 && starts(b) == -1);
    HANDLE writes = CreateFileW((dir / "one.mkv").c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    a.Keep(wish("one.mkv", Program())); CHECK(Within(60, [&] { return refused(a); }) && a.Now()->text.find("still writes") != std::string::npos);
    CloseHandle(writes);
}

LOGIC_MODULE(ahead_kept) {
    const std::filesystem::path dir = pm::DataPath(L"ahead-test\\kept"), film = dir / "film"; std::filesystem::remove_all(dir); std::filesystem::create_directories(dir);
    const auto write = [](const std::filesystem::path& p, const std::string& s) { std::ofstream(p, std::ios::binary) << s; };
    write(film, std::string(200'000, 'f'));
    const Block a{ true, { { 1, 2, 3, 4 }, { 11, 5, 6, 7 } } }, b{ false, { { 21, 8, 9, 10 } } };
    { Kept k; CHECK(k.Open(dir / "cuts", film, "n").empty()); k.Add(a); k.Add(b); }
    const auto files = [&] { std::vector<std::filesystem::path> v; for (const auto& f : std::filesystem::directory_iterator(dir / "cuts")) if (f.path().extension() == Kept::kEnd) v.push_back(f.path()); return v; };
    { Kept k; CHECK((k.Open(dir / "cuts", film, "n") == std::vector{ a, b })); }
    CHECK_EQ(files().size(), size_t(1));
    std::filesystem::rename(film, dir / "another name");
    { Kept k; CHECK_EQ(k.Open(dir / "cuts", dir / "another name", "n").size(), size_t(2)); CHECK(k.Open(dir / "cuts", dir / "another name", "another network").empty()); }
    const auto one = files().front(); std::filesystem::resize_file(one, std::filesystem::file_size(one) - 1);   // ended while it was written
    { Kept k; CHECK((k.Open(dir / "cuts", dir / "another name", "n") == std::vector{ a })); k.Add(a); }
    { Kept k; CHECK((k.Open(dir / "cuts", dir / "another name", "n") == std::vector{ a, a })); }
    write(dir / "cuts" / "old.cuts", "x"); write(dir / "cuts" / "big.cuts", std::string(3000, 'x'));
    std::filesystem::last_write_time(dir / "cuts" / "old.cuts", std::filesystem::file_time_type::clock::now() - Kept::kOld - std::chrono::hours(1));
    Kept::CleanUp(dir / "cuts", one); CHECK_EQ(files().size(), size_t(2)); Kept::CleanUp(dir / "cuts", one, 2000); CHECK((files() == std::vector{ one }));
    std::filesystem::remove_all(dir);
}

LOGIC_MODULE(play) {
    const std::string film = Option("film"), list = Option("answers");
    if (film.empty() || list.empty()) { Skip(lt_counts_, "a film and its list are named by hand (--film, --answers)"); return; }
    const auto number = [](const char* key, double other) { const std::string s = Option(key); return s.empty() ? other : std::atof(s.c_str()); };
    struct Row { int64_t at; float score, light, change; };
    std::vector<Row> rows; { std::ifstream in(list); std::string l; std::getline(in, l); while (std::getline(in, l)) { long long t = 0; Row r{}; if (sscanf_s(l.c_str(), "%lld,%f,%f,%f", &t, &r.score, &r.light, &r.change) == 4) { r.at = t; rows.push_back(r); } } }
    CHECK(rows.size() > 2);
    const int64_t shift = int64_t(number("shift", 0) * kSecond); const double hold = number("hold", 15); const bool playing = number("paused", 0) == 0;
    std::vector<double> places{ number("at", 0) }; for (std::string s = Option("seeks"); !s.empty(); s = s.find(',') == s.npos ? "" : s.substr(s.find(',') + 1)) places.push_back(std::atof(s.c_str()));
    Client c; const double start = pm::MonoS(); c.Open({ pm::stored::Wide(film), true }, 0, Program());
    for (size_t k = 0; k < places.size(); ++k) {
        const double from = k ? pm::MonoS() : start; const int64_t at = rows.front().at + int64_t(places[k] * kSecond);
        size_t i = size_t(std::lower_bound(rows.begin(), rows.end(), at, [](const Row& r, int64_t t) { return r.at < t; }) - rows.begin()); const size_t first = i;
        double answered = -1, matched = -1, least = 1e9; int cuts = 0, told = 0, wrong = 0, early = 0; double lastMissed = -1; std::string state;
        c.Plays(at - shift, 1, playing);   // the seek itself
        while (pm::MonoS() - from < hold && i < rows.size()) {
            const double now = pm::MonoS() - from; const int64_t place = playing ? at + int64_t(now * kSecond) : at;
            const auto s = c.Now();
            if (const std::string line = pm::Fmt("%d %s", int(s.state), s.text.c_str()); line != state) { std::printf("    %6.2f s: state %s\n", now, line.c_str()); state = line; }
            if (answered < 0 && s.leadS > 0) answered = now;
            if (matched < 0 && s.matched) matched = now;
            if (answered >= 0) least = std::min(least, s.leadS);
            for (; i < rows.size() && rows[i].at <= place; ++i) {   // this picture is shown now: first the question of its pair, then what the guard measured of it
                if (i > first && i + 1 < rows.size()) {
                    constexpr float kDoubt = 0.1f;   // a score moves so much with where a window begins: 0.51, 0.57 and 0.61 for one and the same place
                    const float score = rows[i - 1].score; const bool is = score >= kSure + kDoubt && i > 1 && score > rows[i - 2].score && score >= rows[i].score, says = c.WordOf(rows[i - 1].at - shift, rows[i].at - shift) == Word::SureCut;
                    if (is) { ++cuts; told += says; if (answered < 0 || matched < 0) ++early; else if (!says) lastMissed = now; }
                    if (says && !is) std::printf("    a word at %.2f s, where the list says %.3f\n", double(rows[i - 1].at) / double(kSecond), score);
                    wrong += says && score < kSure - kDoubt;
                    c.Saw({ rows[i].at - shift, rows[i].change, rows[i].light });
                }
                c.Plays(rows[i].at - shift, 1, playing);
            }
            if (!playing) c.Plays(at - shift, 1, false);
            Sleep(4);
        }
        const auto s = c.Now();
        std::printf("  %s %.0f s: answers from %.1f s on, matched after %.1f s (shift %.3f s), least lead since %.1f s, lead at the end %.0f s; %d cuts played, %d told in time, %d before there was an answer, %d words where no cut is, last missed at %.1f s\n",
                    k ? "seek to" : "start at", places[k], answered, matched, double(s.shift) / double(kSecond), least, s.leadS, cuts, told, early, wrong, lastMissed);
        CHECK_MSG(answered >= 0, "no answer within %.0f s", hold); CHECK_EQ(wrong, 0); CHECK_MSG(told + early == cuts, "%d cuts came too late", cuts - told - early);
    }
}
