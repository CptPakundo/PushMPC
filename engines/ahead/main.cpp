// The program that reads a film ahead of the player that plays it and says which of its pictures are surely the last of a shot. A player's side starts it (platform/ahead/client.h) and speaks with
// it over its input and its output, in the messages of logic/picture/ahead_blocks.h; when its input ends, it ends. What it read is kept for the next time (platform/ahead/kept.h).
//   (no words)                                      for a player
//   --film <file> --out <file.csv>                  a whole film at once, no player: a line for each picture, and what it took
// Ends with 0, or 1: it cannot work (it has said why), 2: words it does not know.
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <chrono>
#include <cstdio>
#include <functional>
#include <map>
#include "film.h"
#include "network.h"
#include "../../base/clock.h"
#include "../../base/fmt.h"
#include "../../engine/include/pushmpc/pm_data_root.h"
#include "../../platform/ahead/kept.h"
#include "../../platform/gpu/adapter.h"
#include "../../platform/os/slow_disk.h"

using namespace pm::ahead;

namespace {
// what the loop waits for: an answer, a word of the player
class Bell {
public:
    void Ring() { { std::lock_guard lock(m_); rung_ = true; } wake_.notify_all(); }
    void Wait(double ms) { std::unique_lock lock(m_); wake_.wait_for(lock, std::chrono::duration<double, std::milli>(ms), [&] { return rung_; }); rung_ = false; }
private:
    std::mutex m_; std::condition_variable wake_; bool rung_ = false;
};

// what the player says, read on a thread of its own
struct Player {
    std::mutex m; Asked asked; Heard heard; bool gone = false;
    void Listen(Bell& bell)
    {
        constexpr auto kEndMs = std::chrono::milliseconds(3000);
        std::string text; char part[4096];
        for (int n; (n = _read(_fileno(stdin), part, sizeof part)) > 0;) {
            text.append(part, size_t(n));
            std::string_view left = text, body; Kind kind{};
            Took took;
            while ((took = Take(left, kind, body)) == Took::One) {
                std::lock_guard lock(m);
                if (Asked a; kind == Kind::Asked && Unpack(body, a)) asked = a;
                if (Heard h; kind == Kind::Heard && Unpack(body, h)) heard = h;
            }
            if (took == Took::Torn) break;
            text.erase(0, text.size() - left.size());
            bell.Ring();
        }
        { std::lock_guard lock(m); gone = true; }
        bell.Ring();
        std::this_thread::sleep_for(kEndMs);   // the loop ends by itself; one that hangs in a driver ends here
        ExitProcess(0);
    }
};
void Say(Kind kind, const std::string& body) { const std::string m = Message(kind, body); _write(_fileno(stdout), m.data(), unsigned(m.size())); }

double ProcessorSeconds()
{
    FILETIME t[4]; GetProcessTimes(GetCurrentProcess(), &t[0], &t[1], &t[2], &t[3]);
    const auto of = [](const FILETIME& f) { return double(uint64_t(f.dwHighDateTime) << 32 | f.dwLowDateTime) / double(kSecond); };
    return of(t[2]) + of(t[3]);
}

struct World {
    FilmReader& film; Network& network; Bell& bell; Kept& kept;
    Player* player = nullptr; std::FILE* out = nullptr;
    int64_t done = kNowhere; bool covered = false; long long pictures = 0; double opened = 0, asked = 0; int runs = 0; bool onCard = false; std::string how = film.Why();   // opened, asked: when the film was open, and the network asked for the first time
    double reading = 0, running = 0, paced = 0, rested = 0, full = 0;   // ms in the film, in the network; waited between two pictures, at rest, with as many pictures read as the network may have before it
    At at; double answered = Now(), told = answered;   // told: the last answer, or the last word about what it is at

    double Now() const { return pm::MonoMs(); }
    bool Gone() const { if (network.State() == Network::Is::Failed) return true; if (!player) return covered; std::lock_guard lock(player->m); return player->gone; }
    Heard Listen() { if (at.state == State::Reading && Now() - told > kDryMs) Tell(); if (player) { std::lock_guard lock(player->m); return player->heard; } return { .at = done }; }   // no player: as if one stood wherever everything before it is read
    void Wait(double ms, Do::Why why) { const double from = Now(); bell.Wait(ms); (why == Do::Why::None ? full : why == Do::Why::Pace ? paced : rested) += Now() - from; }
    bool Ready() const { return network.State() == Network::Is::Ready; }
    bool Seek(int64_t t) { const double from = Now(); const bool found = film.Seek(t); reading += Now() - from; return found; }
    Got Read(Small& s) { const double from = Now(); const Got g = film.Read(s); reading += Now() - from; pictures += g == Got::Picture; return g; }
    void Ask(const Windows::Window& w, bool card) 
    {
        onCard = card && network.HasCard();
        if (!asked) { asked = Now(); Tell(); }
        network.Ask(w, card);
    }
    bool Answer(Ran& r) { if (!network.Answer(r)) return false; running += r.ms; ++runs; return true; }
    void Say(const Block& b)
    {
        kept.Add(b); done = b.pictures.back().at; answered = told = Now();
        if (player) ::Say(Kind::Block, Pack(b));
        if (out) for (const Picture& p : b.pictures) std::fprintf(out, "%lld,%.4f,%.4f,%.5f\n", static_cast<long long>(p.at), FromByte(p.score), FromByte(p.light), ChangeFromByte(p.change));
    }
    void Hurry(bool on)
    {
        if (!player) return;
        if (on) { SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END); SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS); }   // never beside the player: behind it
        else { SetPriorityClass(GetCurrentProcess(), IDLE_PRIORITY_CLASS); SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN); }   // reading the disk behind everybody too
    }
    void Say(const At& a) { at = a; covered = a.state == State::Covered; Tell(); }
    // what it is at and why, and where its time went: at each change, and while it reads and no answer comes
    void Tell()
    {
        told = Now();
        if (!player) return;
        std::string s = how + (!asked ? "" : onCard ? ", judged there" : ", judged on the processor");
        switch (at.why) {
        case Do::Why::Quiet: s += "; rests: the player gets going"; break;
        case Do::Why::Late: s += "; rests: the player lost pictures"; break;
        case Do::Why::Saving: s += "; rests: on battery"; break;
        default: if (at.state == State::Reading) s += at.hurry ? "; right behind the player" : "; when nobody else works";
        }
        if (at.state == State::Reading && told - answered > kDryMs) s += pm::Fmt("; no answer for %.0f s", (told - answered) / kMilli);
        const auto [file, card] = film.Waited();
        Heard h; { std::lock_guard lock(player->m); h = player->heard; }
        s += pm::Fmt(" (so far %lld pictures in %.1f s: in the film %.1f, of it for the file %.1f and for the card %.1f; for the network %.1f; paced %.1f, at rest %.1f; %d windows in %.1f s; processor %.1f s; the player has lost %d pictures)", pictures, (told - opened) / kMilli, reading / kMilli,
                     file / kMilli, card / kMilli, full / kMilli, paced / kMilli, rested / kMilli, runs, running / kMilli, ProcessorSeconds(), h.late);
        ::Say(Kind::State, Pack(Said{ at.state, s }));
    }
    static constexpr double kMilli = 1000, kDryMs = 10'000;
};
}  // namespace

int wmain(int argc, wchar_t** argv)
{
    constexpr int kCannot = 1, kUnknown = 2;
    std::map<std::wstring, std::wstring> words;
    for (int i = 1; i + 1 < argc; i += 2) words[argv[i]] = argv[i + 1];
    const bool alone = words.contains(L"--film");
    if (argc > 1 && (!alone || !words.contains(L"--out"))) { std::fprintf(stderr, "what it takes stands at the top of main.cpp\n"); return kUnknown; }
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    _setmode(_fileno(stdin), _O_BINARY); _setmode(_fileno(stdout), alone ? _O_TEXT : _O_BINARY);

    Bell bell; Player player; Kept kept;
    const double from = pm::MonoMs();
    Plan plan(from);
    const auto cannot = [&](State s, const std::string& why) {
        if (alone) std::printf("%s\n", why.c_str()); else Say(Kind::State, Pack(Said{ s, why }));
        return kCannot;
    };
    const auto step = [&](const char* what) { if (!alone) Say(Kind::State, Pack(Said{ State::Opening, what })); };   // what it is at, for whoever asks why nothing came yet
    Asked asked;
    if (alone) asked.film = pm::stored::Bytes(words[L"--film"]);
    else {
        std::thread([&] { player.Listen(bell); }).detach();   // ends with the program
        for (bool gone = false; asked.film.empty() && !gone;) { bell.Wait(Plan::kPollMs); std::lock_guard lock(player.m); asked = player.asked; gone = player.gone; }
        if (asked.film.empty()) return 0;
    }
    const std::wstring path = pm::stored::Wide(asked.film); const uint64_t card = asked.card ? asked.card : pm::FirstGpu().luid;
    const std::filesystem::path pmml = pm::MlRuntimeFolder(), model = pmml / "cut-model" / "transnetv2.onnx";
    step("opening the film");
    Network network(pmml, model, card, [&] { bell.Ring(); });   // loads while the film is opened
    std::string why;
    if (!LoadFfmpeg(why)) return cannot(State::Failed, why);
    step("FFmpeg is loaded");
    FilmReader film;
    if (const auto opened = film.Open(path, card); opened != FilmReader::Opened::Yes) return cannot(opened == FilmReader::Opened::Refused ? State::Refused : State::Failed, film.Why());
    plan.Know(film.TheFilm(), !alone && pm::SlowDisk(path));
    World w{ film, network, bell, kept };
    w.opened = pm::MonoMs();
    if (alone) {
        if (_wfopen_s(&w.out, words[L"--out"].c_str(), L"w") || !w.out) return cannot(State::Failed, "the list cannot be written");
        std::fprintf(w.out, "at,score,light,change\n");
    } else {
        step("looking for what was read of it before");
        w.player = &player;
        Say(Kind::Film, Pack(film.TheFilm()));
        for (const Block& b : kept.Open(pm::DataPath(L"cache\\cuts"), path, NameOf(model) + std::to_string(film.VideoStream()))) { plan.Kept(b.pictures.front().at, b.pictures.back().at); Say(Kind::Block, Pack(b)); }
    }
    step(film.Why().c_str());
    const bool ok = ReadAhead(w, plan) && network.State() != Network::Is::Failed;
    if (w.out) std::fclose(w.out);
    if (!ok) return cannot(State::Failed, network.Why().empty() ? film.Why() : network.Why());
    if (alone) {
        const double s = (pm::MonoMs() - from) / 1000;
        std::printf("%s, network on %s; film open after %.1f s, network asked after %.1f s; %lld pictures in %.1f s, %.0f a second; of these s reading %.1f, waiting %.1f; %d windows of %.1f ms; processor %.1f s, %.2f ms a picture\n", film.Why().c_str(), w.onCard ? "the graphics card" : "the processor",
                    (w.opened - from) / 1000, (w.asked - from) / 1000, w.pictures, s, double(w.pictures) / s, w.reading / 1000, (w.full + w.paced + w.rested) / 1000, w.runs, w.running / std::max(1, w.runs), ProcessorSeconds(), ProcessorSeconds() * 1000 / double(std::max(1LL, w.pictures)));
    }
    return 0;
}
