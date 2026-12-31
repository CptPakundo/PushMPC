// Module "status_file": the status text as files for a player's script (platform/os/status_file.h, logic/status/osd_dds.h), in a temp folder of this run's
// own: nothing without a question, nothing while Off, the picture's file is the painter's canvas, a seek goes on, and all of it leaves again, also when a file
// cannot be removed at once. Judged by what the files say and in which order they were written; a time is only the bound of a wait.
#include "logic_test.h"
#include "logic/status/live.h"
#include "logic/status/osd_dds.h"
#include "platform/os/status_file.h"
#include <set>

using namespace pm;
namespace fs = std::filesystem;
namespace {
void PutEnv(const char* n, const std::string& v)
{
#ifdef _WIN32
    _putenv_s(n, v.c_str());
#else
    if (v.empty()) unsetenv(n); else setenv(n, v.c_str(), 1);
#endif
}
struct OwnTemp {   // the side files' folder for as long as this stands
    fs::path at = fs::temp_directory_path() / ("pm-status-file-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
#ifdef _WIN32
    const char* name = "TMP";
#else
    const char* name = "TMPDIR";
#endif
    std::string was;
    OwnTemp() { if (const char* v = pm_env(name)) was = v; fs::create_directories(at); PutEnv(name, at.string()); }
    ~OwnTemp() { PutEnv(name, was); std::error_code e; fs::remove_all(at, e); }
    std::string Names() const { std::set<std::string> s; for (const auto& f : fs::directory_iterator(at)) s.insert(f.path().filename().string()); std::string t; for (const auto& n : s) t += n + " "; return t; }
    void Put(const std::string& n, const std::string& text) const { std::ofstream(at / n, std::ios::binary) << text; }
    std::string Read(const std::string& n) const { std::ifstream f(at / n, std::ios::binary); std::stringstream s; s << f.rdbuf(); return s.str(); }
};
struct Line { uint64_t serial = 0; int x = 0, y = 0, w = 0, h = 0; std::string file; };
std::vector<Line> Parts(const std::string& list)
{
    std::vector<Line> v; std::istringstream in(list); Line l;
    while (in >> l.serial >> l.x >> l.y >> l.w >> l.h >> l.file) v.push_back(l);
    return v;
}
bool Whole(const std::string& list) { return list.ends_with("end\n"); }
#ifdef _WIN32
struct Shut {   // nobody else reads, writes or removes the file while this stands
    HANDLE h = INVALID_HANDLE_VALUE;
    explicit Shut(const fs::path& p) { for (int i = 0; i < 3000 && h == INVALID_HANDLE_VALUE; ++i) { h = CreateFileW(p.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr); if (h == INVALID_HANDLE_VALUE) Sleep(10); } }
    ~Shut() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
};
#endif
#define ROW(ok, name, got) CHECK_MSG(ok, "status_file: %s: %s", name, std::string(got).c_str())
}

LOGIC_MODULE(status_file)
{
    const OwnTemp temp;
#ifndef _WIN32
    SideNamed() = "/the player's own"; ROW(SideFile("status").starts_with("/the player's own/pushmpc-status-"), "the folder the player names comes first", SideFolder()); SideNamed().clear();
#endif
    const std::string mine = "pushmpc-status-" + std::to_string(SideSelf()), ask = mine + ".ask", list = mine + ".txt";
    const live::Facts film = live::EngineFacts("portable-vulkan", 1280, 720, 1280, 720, 25, 2);
    Settings on{}; on.osd = OsdMode::Always; on.osdDetail = OsdDetail::Stats; Settings off = on; off.osd = OsdMode::Off; Settings brief = on; brief.osd = OsdMode::Brief; brief.osdDetail = OsdDetail::Basic;
    const auto play = [](live::FileShowing& s, double ms, auto&& until) {   // pictures at 50 a second until it holds, or for so long
        for (const double end = MonoMs() + ms; MonoMs() < end; std::this_thread::sleep_for(std::chrono::milliseconds(20))) { s.Handed(Mono100ns(), 20, true); if (until()) return true; }
        return false;
    };
    const auto never = [] { return false; };
    constexpr double kLong = 60000;   // a bound for a busy machine, not a judgement
    const auto names = [&] { return !Parts(temp.Read(list)).empty(); };
    // ... and that nothing shows, as a player's script takes it (service.py, pushmpc-status.lua): there is no list, or one read whole names nothing. A read that fails says nothing: Windows refuses it
    // for a moment while the next list is put in its place
    const auto nothing = [&] { std::error_code e; const std::string t = temp.Read(list); return Whole(t) ? Parts(t).empty() : fs::status(temp.at / list, e).type() == fs::file_type::not_found; };
    const auto pictures = [&] { std::vector<fs::path> v; for (const auto& e : fs::directory_iterator(temp.at)) if (e.path().extension() == ".dds" || e.path().extension() == ".bgra") v.push_back(e.path()); return v; };
    const auto came = [&] {   // a text was named, now or before this look: then its picture lies beside a list that was written after it and names nothing any more
        if (names()) return true;
        std::error_code e; const auto told = fs::last_write_time(temp.at / list, e);
        if (e || !Whole(temp.Read(list))) return false;
        for (const fs::path& p : pictures()) if (const auto t = fs::last_write_time(p, e); !e && t < told) return true;
        return false;
    };
    const auto clean = [&] { live::FileShowing next; next.box.Look(off); return play(next, kLong, [&] { return temp.Names() == ask + " "; }); };   // the next film, its text Off
    {
        live::FileShowing s; s.Say(film); s.box.Look(on);
        play(s, 700, never); ROW(temp.Names().empty(), "no script, no file", temp.Names());
        temp.Put(ask, "1920 1080 srgb bg"); play(s, 700, never); ROW(temp.Names() == ask + " ", "half a question is none", temp.Names());
        s.box.Look(off); temp.Put(ask, "1920 1080 srgb bgra 1 end\n"); play(s, 700, never); ROW(temp.Names() == ask + " ", "no file while Off", temp.Names());

        s.box.Look(on); StatusBox::Picture p; std::vector<Line> at;
        const auto same = [&] {   // the list names what the painter gives now
            const std::string t = temp.Read(list); at = Parts(t); p = s.box.Get(1920, 1080, OsdInk::Srgb);
            return Whole(t) && p && p->graphs && at.size() == 2 && at[0].serial == p->text->serial && at[1].serial == p->graphs->serial;
        };
        const bool laid = play(s, kLong, same); std::string sizes; bool bytes = laid;
        if (laid) for (int i = 0; i < 2; ++i) {
            const OsdCanvas& c = (i ? p->graphs : p->text)->canvas; const std::string f = temp.Read(at[size_t(i)].file);
            bytes = bytes && f.size() == c.bgra.size() && !std::memcmp(f.data(), c.bgra.data(), f.size()) && at[size_t(i)].x == c.x && at[size_t(i)].y == c.y && at[size_t(i)].w == c.w && at[size_t(i)].h == c.h;
            sizes += std::to_string(f.size()) + " of " + std::to_string(c.bgra.size()) + " ";
        }
        ROW(bytes, "the picture's file is the painter's canvas, byte for byte, and its place", sizes + temp.Read(list));

        // another output, as Kodi asks: on a grid of two, straight colours; while the script still reads the old list
        std::ifstream reading(temp.at / list); temp.Put(ask, "2560 1440 srgb dds 2 end\n");
        std::string f; OsdCanvas c;
        const bool dds = play(s, kLong, [&] {
            if (const auto v = pictures(); std::any_of(v.begin(), v.end(), [](const fs::path& f) { return f.extension() == ".dds"; })) reading.close();   // the new list is due and cannot be put down until now
            at = Parts(temp.Read(list)); p = s.box.Get(2560, 1440, OsdInk::Srgb);
            if (!p || at.empty() || at[0].serial != p->text->serial || !at[0].file.ends_with(".dds")) return false;
            f = temp.Read(at[0].file); c = OsdOnGrid(p->text->canvas, 2); if (!c.w) c = p->text->canvas;
            return true;
        });
        size_t wrong = dds && f.size() == 128 + c.bgra.size() && f.starts_with("DDS ") && f.substr(84, 4) == "ARGB" ? 0 : 1;
        if (!wrong) for (size_t i = 0; i < c.bgra.size(); ++i) { const int a = uint8_t(f[128 + (i | 3)]), v = uint8_t(f[128 + i]); wrong += uint8_t((i & 3) == 3 ? a : (v * a + 127) / 255) != c.bgra[i]; }
        ROW(wrong == 0 && !at.empty() && at[0].x % 2 == 0 && at[0].y % 2 == 0 && at[0].w % 2 == 0 && at[0].h % 2 == 0, "dds: full colours that multiply back to the canvas, on whole steps", std::to_string(wrong));
        std::set<uint64_t> lists;   // four lists later: what was never taken away would be more than four pictures by now
        ROW(play(s, kLong, [&] { at = Parts(temp.Read(list)); if (at.size() == 2) lists.insert(at[1].serial); return lists.size() >= 4 && at.size() == 2 && pictures().size() <= 4; }), "only this list's pictures and the last one's stay", temp.Names());
        std::ifstream again(temp.at / list); s.box.Look(off); s.Handed(Mono100ns(), 20, true);
        ROW(nothing(), "Off: the list names nothing at the next picture, though the script still reads it", temp.Read(list));
        again.close(); ROW(play(s, kLong, [&] { return temp.Names() == ask + " "; }), "and all is taken away once it has read", temp.Names());
        s.box.Look(on); ROW(play(s, kLong, [&] { return Parts(temp.Read(list)).size() == 2; }), "and on again it comes again", temp.Names());
        temp.Put(ask, "2560 14"); ROW(!play(s, 1500, [&] { return nothing(); }), "a question that is half written while the text stands is no word against it", temp.Names());
        temp.Put(ask, "2560 1440 srgb dds 2 end\n");
        {
#ifdef _WIN32
            const Shut shut(temp.at / list);   // at the film's end nothing at all can be done to the list
#endif
            s.Stop();
        }
        ROW(clean(), "what the end of a film could not take away goes with the next film", temp.Names());
        s.box.Look(on); const bool back = play(s, kLong, names); s.Stop(); ROW(back && nothing(), "gone at the end", temp.Names()); clean();
    }
    {   // a seek: the player makes the engine again
        temp.Put(ask, "1280 720 srgb bgra 1 end\n");
        bool first = false, over = false, again = true, next = false;
        { const live::Held a; a->Film(7); a->Say(film); a->box.Look(brief); first = play(*a.operator->(), kLong, came); over = play(*a.operator->(), kLong, [&] { return nothing(); }); }
        const bool gone = nothing() && clean();
        { const live::Held b; b->Film(7); b->Say(film); b->box.Look(brief); again = play(*b.operator->(), 1200, names); }
        { const live::Held d; d->Film(8); d->Say(film); d->box.Look(brief); next = play(*d.operator->(), kLong, came); }
        clean();
        ROW(first && over && gone && !again && next, "a seek goes on, a new film begins", std::to_string(first) + std::to_string(over) + std::to_string(gone) + std::to_string(again) + std::to_string(next));
    }
    {   // the list cannot be written for a moment (a scanner holds it): Brief's text still comes
        const fs::path part = temp.at / (list + ".part"); fs::create_directories(part / "held"); double since = 0;
        const live::Held a; a->Film(9); a->Say(film); a->box.Look(brief);
        const bool there = play(*a.operator->(), kLong, [&] {
            if (!since && !pictures().empty()) since = MonoMs();
            if (since > 0 && MonoMs() - since > 700) { std::error_code e; fs::remove_all(part, e); }   // longer than one writing tries
            return came();
        });
        ROW(since > 0 && there, "a list that could not be written is written again", temp.Names());
    }
    {   // what a killed player left
        constexpr uint32_t kNobody = 2147483644;   // no system gives a process that number
#ifdef _WIN32
        const std::string runs = "pushmpc-status-4.txt";   // the system's own
#else
        const std::string runs = "pushmpc-status-1.txt";
#endif
        const std::string dead = "pushmpc-status-" + std::to_string(kNobody); temp.Put(dead + ".txt", "end\n"); temp.Put(dead + "-4.bgra", "x"); temp.Put(dead + ".ask", "x"); temp.Put(runs, "end\n"); temp.Put("pushmpc-status-notes", "x");
        live::FileShowing s; s.Say(film); s.box.Look(on); play(s, kLong, names); s.Stop();
        ROW(temp.Names() == "pushmpc-status-" + std::to_string(SideSelf()) + ".ask " + runs + " pushmpc-status-notes " || temp.Names() == runs + " " + ask + " pushmpc-status-notes ", "a dead player's files go, a living one's stay", temp.Names());
    }
}
