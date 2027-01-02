// Module "live": what plays, as the app reads it (logic/status/live.h, platform/os/live_table.h, live_watch.h). The words against the on-screen
// status's own; then real processes: this program again as a player (--tool live_player), in a data folder of the run's own.
#include "logic_test.h"
#include "logic/status/live.h"
#include "platform/os/status_file.h"
#include "platform/os/live_watch.h"
#include "platform/store/own_root.h"
#include <atomic>
#include <fstream>
#include <thread>

using namespace pm;
namespace {
int64_t g_now = 1000;
live::Facts Playing(int mult, int vsr)
{
    live::Facts f;
    f.gpu.family = kRtx50; f.w = 1920; f.h = 1080; f.outW = 3840; f.outH = 2160; f.fps = 23.976; f.outFps = 23.976 * mult;
    f.st.fg = mult > 1; f.st.fgMethod = FgMethod::Dlssg; f.st.multiplier = mult; f.st.sr = vsr > 0; f.st.srMethod = Upscaler::Rtx; f.st.srLevel = vsr;
    return f;
}
std::string Join(const std::vector<std::string>& v) { std::string s; for (const auto& x : v) s += (s.empty() ? "" : " | ") + x; return s; }
#define ROW(ok, name, got) CHECK_MSG(ok, "live: %s: %s", name, std::string(got).c_str())
}

LOGIC_MODULE(live)
{
    std::vector<std::string> put; std::optional<live::Record> r;
    live::Teller t("mpc-hc64", [&](const std::string& s) { put.push_back(s); r = live::Read(s); }, [] { return g_now; }, [] { return g_now * 1000.0; });
    t.Say(Playing(3, 4));
    ROW(r && Join(r->runs) == "3x DLSS Frame Generation | RTX Video Super Resolution level 4 | 24 \u2192 72 fps" && r->video == "1920x1080 \u2192 3840x2160"
        && r->player == "mpc-hc64", "what runs, in the status's words", r ? Join(r->runs) + " / " + r->video : "none");
    {   // the same words as the box's headline, part for part
        OsdHeadIn h; h.st = Playing(3, 4).st; h.srcFps = 23.976; h.outFps = 72;
        std::string box; for (const auto& s : OsdHeadlineSegments(h, Playing(3, 4).gpu)) box += (box.empty() ? "" : " | ") + live::Plain(OsdSegText(s, false));
        ROW(r && box == Join(r->runs), "the box's headline says the same", box);
    }
    for (int i = 0; i < 1000; ++i) t.Say(Playing(3, 4), OsdWhy::GpuOver);
    ROW(put.size() == 1 && t.Written() == 1, "the same facts are written once", std::to_string(put.size()));
    g_now = 2000; t.Say(Playing(2, 4), OsdWhy::GpuOver);
    ROW(r && r->change == "3x \u2192 2x DLSS Frame Generation" && r->why == "the GPU could not keep up" && r->changed == 2000, "the last change and its reason", r ? r->change + " / " + r->why : "none");
    g_now = 3000; t.Say(Playing(2, 4));
    ROW(r && r->changed == 2000 && put.size() == 2, "a change stays until the next one", std::to_string(put.size()));
    t.Say(Playing(2, 3));
    ROW(r && r->why.empty() && r->changed == 3000, "a change nobody gave a reason for has none", r ? r->change + " / " + r->why : "none");
    { live::Facts f; f.off = L"this video is interlaced"; t.Say(f); }
    ROW(r && r->runs.empty() && r->off == "this video is interlaced", "nothing runs: why", r ? r->off : "none");
    { const std::string was = put.back(), half = std::string(was).replace(was.find("interlaced"), 10, "interwoven");
      ROW(!live::Read(half) && !live::Read(was.substr(0, was.size() / 2)) && live::Read(was + "     "), "half a record is none", half); }
    {   // the facts a pushcore host and an engine without pushcore hand in
        PushCoreStats run{}; run.fgBackend = PUSHCORE_FG_DLSSG; run.srMethod = PUSHCORE_SR_METHOD_RTX; run.animeSrModel = ~0u;
        PushCoreOutputInfo out{}; out.width = 3840; out.height = 2160; out.hdrOutput = 1;
        PushCoreSettings set{}; set.srQuality = 3; run.outputs = 1;
        t.New(); t.Say(live::CoreFacts(run, out, set, 2, 1920, 1080, 24, false, Playing(2, 0).gpu));
        ROW(r && Join(r->runs) == "2x DLSS Frame Generation | RTX Video Super Resolution level 3 | 24 \u2192 48 fps | SDR\u2192HDR" && r->change.empty(), "a graph's facts", r ? Join(r->runs) + " / " + r->change : "none");
        PushCoreStats first = run; first.outputs = 0; first.srMethod = PUSHCORE_SR_METHOD_NONE;   // opened again at 3x, no picture yet
        const auto say = [&](const PushCoreStats& x, OsdWhy why) { t.Say(live::CoreFacts(x, out, set, 3, 1920, 1080, 24, false, Playing(2, 0).gpu), why); };
        say(first, OsdWhy::SourceRate);
        ROW(r && r->change.empty() && r->runs.size() == 3, "a graph before its first picture is no change", r ? Join(r->runs) + " / " + r->change : "none");
        say(run, OsdWhy::None);
        ROW(r && r->change == "2x \u2192 3x DLSS Frame Generation" && !r->why.empty(), "its first picture names the change and the reason given before it", r ? r->change + " / " + r->why : "none");
        {   // both guards and the crosshair's on: PushFlow has no guard (its RIFE version, picked by hand, has: nothing is said), XeSS and VPL have none of the three, whatever PushFlow's version, DLSS has all, and at 1x nothing is made
            constexpr const char* kNone = "FgBorderGuard method|FgAntiFlicker method|HudProtect method|";
            struct { uint32_t fg, mult, pick; const char* want; } const kSteps[] = { { PUSHCORE_FG_PUSHFLOW, 2, 0, "FgBorderGuard method|FgAntiFlicker method|" }, { PUSHCORE_FG_PUSHFLOW, 2, 1u << PUSHCORE_IMPL_RIFE_SHIFT, "FgBorderGuard method|FgAntiFlicker method|" }, { PUSHCORE_FG_PUSHFLOW, 2, 2u << PUSHCORE_IMPL_RIFE_SHIFT, "" }, { PUSHCORE_FG_XEFG, 2, 2u << PUSHCORE_IMPL_RIFE_SHIFT, kNone }, { PUSHCORE_FG_VPL, 2, 0, kNone },
                { PUSHCORE_FG_DLSSG, 2, 0, "" }, { PUSHCORE_FG_PUSHFLOW, 1, 0, "" } };
            for (const auto& k : kSteps) {
                PushCoreStats is = run; is.fgBackend = k.fg; PushCoreSettings on = set; on.extMask |= PUSHCORE_EXT_FG_GUARDS; on.fgGuards = 3; on.hudProtect = 1; on.implPick = k.pick; std::string got;
                for (const live::Lack& l : live::CoreFacts(is, out, on, k.mult, 1920, 1080, 24, false, Playing(2, 0).gpu).lacks) got += l.row + " " + l.why + "|";
                ROW(got == k.want, "the steps a method does not have", got);
            }
            ROW(live::CoreFacts([&] { PushCoreStats is = run; is.fgBackend = PUSHCORE_FG_PUSHFLOW; return is; }(), out, set, 2, 1920, 1080, 24, false, Playing(2, 0).gpu).lacks.empty(), "nobody asked for them", "");
        }
        {   // Colour vision assist asked of the core, whose pictures leave without it: why
            Gpu whole = Playing(2, 0).gpu, old = whole; old.stages &= ~settings::kStage_vision; PushCoreSettings eyes = set; eyes.extMask |= PUSHCORE_EXT_COLOUR_VISION; PushCoreOutputInfo has = out; has.recoloured = 1;
            const auto why = [&](const PushCoreSettings& s, const PushCoreOutputInfo& o, const Gpu& g) { std::string got; for (const live::Lack& l : live::CoreFacts(run, o, s, 2, 1920, 1080, 24, false, g).lacks) got += l.row + " " + l.why + "|"; return got; };
            ROW(why(eyes, has, whole).empty() && why(set, out, old).empty() && why(eyes, out, whole) == "ColourVision failed|" && why(eyes, out, old) == "ColourVision oldCore|", "the assist: it runs, nobody asked, its pass is not made, the core is too old", why(eyes, out, whole) + why(eyes, out, old));
        }
        t.New(); t.Say(live::EngineFacts("portable-cpu", 1280, 720, 1280, 720, 25, 2));
        ROW(r && Join(r->runs) == "2x CPU engine | 25 \u2192 50 fps" && r->video == "1280x720", "an engine's facts", r ? Join(r->runs) : "none");
        // no engine: the film as it is, with no rate as if somebody made one, in the app's record and over the picture; an engine that adds no picture still says its rate
        { live::Facts none = live::EngineFacts("", 1280, 720, 1280, 720, 24, 1); none.lacks = { { "GrainRemoval", "slow", 60, 24 } }; t.New(); t.Say(none); const std::string over = stored::Bytes(OsdPlainText(t.Status().Lines(OsdDetail::Basic, 0)));
          ROW(r && r->runs.empty() && r->off.empty() && r->lacks.size() == 1 && r->video == "1280x720", "nothing runs: no rate", r ? Join(r->runs) : "none"); ROW(over.find("fps") == over.npos && over.find("PushMPC on") != over.npos, "nothing runs: over the picture", over);
          t.New(); t.Say(live::EngineFacts("grain", 1280, 720, 1280, 720, 24, 1)); ROW(r && Join(r->runs) == "film grain removal | 24 \u2192 24 fps", "grain removal alone", r ? Join(r->runs) : "none"); t.New(); t.Say(live::EngineFacts("portable-cpu", 1280, 720, 1280, 720, 25, 2)); }
        // what the user switched on and does not run: data in the record. A record without it is the one from before there was any; an app from then finds its words in one with it, and an app of
        // today none in one from then. As a line of text between an engine's module and its host it is the same
        const std::string plain = put.back(); live::Facts with = live::EngineFacts("portable-cpu", 1280, 720, 1280, 720, 25, 2); const live::Lack slow{ "GrainRemoval", "slow", 59.7, 24.4 }; with.lacks = { slow }; t.Say(with);
        const std::string more = put.back();
        ROW(plain.find("lacks") == plain.npos && plain.substr(0, plain.rfind(",\"sum\"")) == more.substr(0, more.find(",\"lacks\"")) && live::Read(plain)->lacks.empty(), "nothing lacking: the record as it was", plain);
        ROW(r && r->lacks == std::vector<live::Lack>{ slow } && Join(r->runs) == "2x CPU engine | 25 \u2192 50 fps", "what does not run, with its numbers", more);
        JValue asOld; std::string no; ROW(JsonParse(more, asOld, no) && asOld.str("video") == "1280x720" && asOld.get("runs")->a.size() == 2 && asOld.get("changed"), "an older app reads past it", no);
        {   // two of one film, told again and again as the player tells them: news once, each in its place
          const live::Lack eyes{ "ColourVision", "dolby" }; std::vector<live::Lack> all; int news = 0; for (int i = 0; i < 3; ++i) news += live::Takes(all, slow) + live::Takes(all, eyes);
          ROW(news == 2 && all.size() == 2 && all[0] == slow && live::Takes(all, { slow.row }) && !live::Takes(all, { slow.row }) && all.size() == 1 && all[0] == eyes, "two lacks at once", std::to_string(news) + " news"); }
        { const live::Lack eyes{ "ColourVision", "dolby" }; const std::string two = live::WithLack(live::WithLack("", slow), eyes), again = live::WithLack(two, { "GrainRemoval" }); const auto all = live::ReadLacks(two);   // of one engine module, in its one line
          ROW(all.size() == 2 && all[0] == slow && all[1] == eyes && live::ReadLacks(again).size() == 2 && live::ReadLacks(again)[1].why.empty() && live::ReadLacks("").empty() && live::ReadLacks(live::LackText(slow)).size() == 1, "two that do not run: '%s', then '%s'", two.c_str(), again.c_str()); }
        ROW(live::ReadLack(live::LackText(slow)) == slow && live::ReadLack(live::LackText({ "GrainRemoval" })) == live::Lack{ "GrainRemoval" } && live::ReadLack("").why.empty(), "as a line of text", live::LackText(slow));
        t.Say(live::EngineFacts("portable-cpu", 1280, 720, 1280, 720, 25, 2)); ROW(r && r->lacks.empty() && put.back() == plain, "it runs again", put.back());
        const size_t n = put.size(); t.Again(); t.Say(live::EngineFacts("portable-cpu", 1280, 720, 1280, 720, 25, 2));
        ROW(put.size() == n + 1, "after a stop it is told again", std::to_string(put.size() - n));
    }
#ifdef _WIN32
    const std::wstring was = pm_env_wstr(L"" PM_DATA_DIR_ENV);
    const std::filesystem::path dir = std::filesystem::path(pm_env_wstr(L"" PM_DATA_DIR_ENV)) / "live_rows";
    SetEnvironmentVariableW(L"" PM_DATA_DIR_ENV, dir.c_str());
    wchar_t self[MAX_PATH] = {}; GetModuleFileNameW(nullptr, self, MAX_PATH);
    struct Player { HANDLE h = nullptr; uint32_t pid = 0; };
    const auto start = [&](const wchar_t* how) {   // a player that shows one record, then waits; "quit": it ends at once after it, nothing closed
        Player p; StartHidden(self, std::wstring(L"\"") + self + L"\" --tool live_player " + how, CREATE_NO_WINDOW, true, nullptr, &p.h); p.pid = GetProcessId(p.h); return p; };
    const auto until = [](auto&& ok) { for (int i = 0; i < 12000 && !ok(); ++i) Sleep(5); return ok(); };
    const auto files = [&] { int n = 0; std::error_code e; for (std::filesystem::directory_iterator i(live::Folder(), e), end; !e && i != end; ++i) ++n; return n; };
    std::atomic<int> woken{ 0 };
    {
        live::Watch watch([&] { ++woken; });
        const Player a = start(L"stay"), b = start(L"stay");
        ROW(until([] { return live::List().size() == 2; }), "two players at once", std::to_string(live::List().size()));
        const auto l = live::List();
        ROW(l.size() == 2 && live::Read(l[0].text) && live::Read(l[1].text) && l[0].file == (std::min)(std::to_string(a.pid), std::to_string(b.pid)) + "-0", "each under its process", l.empty() ? "none" : l[0].text);
        Sleep(100); const int quiet = woken; Sleep(300);
        ROW(quiet > 0 && woken == quiet, "no signal while nothing changes", std::to_string(quiet) + " then " + std::to_string(woken));
        TerminateProcess(a.h, 1); WaitForSingleObject(a.h, 5000);
        ROW(until([&] { return woken > quiet; }) && live::List().size() == 1 && files() == 1, "a killed player's entry goes", std::to_string(live::List().size()) + " listed, " + std::to_string(files()) + " files");
        {   // a write into a file that stays open wakes the watch too
            live::Slot s; s.Put("one"); Sleep(200); const int before = woken; s.Put("two");
            ROW(until([&] { return woken > before; }), "a write wakes the app", std::to_string(woken - before));
        }
        TerminateProcess(b.h, 1); WaitForSingleObject(b.h, 5000);
        {   // a setting that does not run is told when it is found out, in the film's record, and taken back when it runs again
            live::Showing s; const live::Lack slow{ "GrainRemoval", "slow", 59.7, 24.4 }; const auto now = [] { for (const auto& x : live::List()) if (const auto y = live::Read(x.text)) return y->lacks; return std::vector<live::Lack>{ { "none" } }; };
            s.Say(live::EngineFacts("portable-cpu", 1280, 720, 1280, 720, 25, 2)); const auto before = now(); s.Lacks(slow); const auto then = now(); s.Lacks({ "GrainRemoval" }); const auto after = now();
            ROW(before.empty() && then == std::vector<live::Lack>{ slow } && after.empty(), "a reason comes and goes in the film", std::to_string(before.size()) + ", " + std::to_string(then.size()) + ", " + std::to_string(after.size()));
            {   // the film's screen in variable refresh: on, refused and gone again, each told at once and once
                const vrr::SwitchRow* amd = nullptr; for (const auto& r : vrr::kSwitchRows) if (r.film) amd = &r;
                const auto is = [] { for (const auto& x : live::List()) if (const auto y = live::Read(x.text)) return Join(y->runs) + (y->lacks.empty() ? "" : " / " + y->lacks[0].row + " " + y->lacks[0].why); return std::string("none"); };
                const std::string was = is(); std::string got; for (const vrr::FilmWord w : { vrr::FilmWord{ amd }, vrr::FilmWord{ amd, true }, vrr::FilmWord{} }) { s.Screen(w); std::string t = is(); if (t.starts_with(was)) t = t.substr(was.size()); got += "[" + t + "]"; }
                ROW(got == "[ | FreeSync on for this screen][ / VrrSwitch refused][]", "the film's screen comes and goes in the film", got);
            }
            // an engine that a film before has left hanging: beside the one that plays in its place, and where none does the film goes on without PushMPC; one record either way
            const auto one = [] { std::vector<live::Record> all; for (const auto& x : live::List()) if (const auto y = live::Read(x.text)) all.push_back(*y); return all; };
            s.Lacks(live::EngineAway()); const auto beside = one(); s.Say(live::EngineFacts("", 1280, 720, 1280, 720, 25, 1)); const auto none = one(); s.Output(true); const auto shown = one(); s.Output(false);
            ROW(beside.size() == 1 && beside[0].off.empty() && Join(beside[0].runs).rfind("2x CPU engine", 0) == 0 && beside[0].lacks == std::vector<live::Lack>{ live::EngineAway() }, "the engine is away, another one plays", beside.empty() ? "none" : beside[0].off + Join(beside[0].runs));
            ROW(none.size() == 1 && none[0].runs.empty() && none[0].off == live::Plain(live::kLeft) && shown.size() == 1 && shown[0].off.empty() && !shown[0].runs.empty(), "the engine is away and nothing plays; the output's HDR is something", none.empty() ? "none" : none[0].off);
            // it is the word of the engine that told it. Whoever opens next may say nothing of the setting: another video, the same one opened again (switched off meanwhile), and one behind a video's end
            s.Stop(); live::FileShowing f; const auto say = [&] { f.Say(live::EngineFacts("pushcore", 1280, 720, 1280, 720, 25, 2)); };
            const struct { const char* what; std::function<void()> next; } kinds[] = { { "another video", [&] { f.Film(8); } }, { "the same video opened again", [&] { f.Film(7); } }, { "a video's end", [&] { f.Stop(); } } };
            for (const auto& k : kinds) { f.Film(7); f.Lacks(slow); say(); const auto told = now(); k.next(); say(); const auto next = now(); ROW(told == std::vector<live::Lack>{ slow } && next.empty(), k.what, std::to_string(told.size()) + " told before the first word, then " + std::to_string(next.size())); }
        }
        const Player q = start(L"quit"); WaitForSingleObject(q.h, 5000);
        ROW(until([] { return live::List().empty(); }) && files() == 0, "a quick quit leaves nothing", std::to_string(files()));
        { std::filesystem::create_directories(live::Folder()); if (FILE* f = _wfopen((live::Folder() / "77-0").c_str(), L"wb")) { fputs(put[0].c_str(), f); fclose(f); } }   // a power cut
        ROW(live::List().empty() && files() == 0, "a file nobody holds is no player", std::to_string(files()));
        for (const Player& p : { a, b, q }) CloseHandle(p.h);
    }
    {   // a reader beside a writer: whole records only
        live::Slot s; std::atomic<bool> end{ false }; int whole = 0, none = 0, mixed = 0;
        const auto text = [](int i) { live::Record x; x.player = x.off = x.change = std::string(size_t(50 + 400 * (i % 2)), char('a' + i % 2)); return live::Text(x); };
        s.Put(text(0));
        std::thread w([&] { for (int i = 1; !end; ++i) s.Put(text(i)); });
        for (int i = 0; i < 6000; ++i) for (const auto& x : live::List()) { const auto y = live::Read(x.text); !y ? ++none : y->player == y->change && y->player == y->off ? ++whole : ++mixed; }
        end = true; w.join();
        ROW(whole > 3000 && mixed == 0, "a reader beside a writer sees whole records", std::to_string(whole) + " whole, " + std::to_string(none) + " none, " + std::to_string(mixed) + " mixed");
        printf("live: %d whole, %d none, %d mixed\n", whole, none, mixed);
    }
    {   // a folder that takes no record (Android's shared storage): one try; a name another video has is no refusal; and after a refusal one try at each change, by the next name where one is taken
        int asked = 0; std::filesystem::path at; const auto never = [&](const std::filesystem::path&, bool&) { ++asked; return live::kNoFile; };
        int name = 0; live::FirstFree(dir, name, false, at, never); const int refused = std::exchange(asked, 0);
        const live::File third = live::FirstFree(dir, name, false, at, [&](const std::filesystem::path& p, bool& taken) { taken = ++asked < 3; return taken ? live::kNoFile : live::Hold(p, taken); });
        ROW(refused == 1 && asked == 3 && third != live::kNoFile, "one refusal ends it, a taken name does not", std::to_string(refused) + " and " + std::to_string(asked)); live::LetGo(third, at);
        asked = name = 0; const auto all = [&](const std::filesystem::path&, bool& taken) { ++asked; taken = true; return live::kNoFile; }; live::FirstFree(dir, name, true, at, all); live::FirstFree(dir, name, true, at, all);
        ROW(asked == 2 && name == 2, "after a refusal: one name at a time, the next one the next time", std::to_string(asked) + " tries, the name " + std::to_string(name));
        const std::filesystem::path no = dir / "no folder"; { std::ofstream(no) << "x"; } SetEnvironmentVariableW(L"" PM_DATA_DIR_ENV, no.c_str());
        std::error_code e; live::Slot s, next; s.Put("one"); std::filesystem::remove(no, e); s.Put("two"); const auto there = live::List(); next.Put("three");
        ROW(there.size() == 1 && there[0].text == "two" && live::List().size() == 2, "refused once, a video's record is there with its next change; and the next video's", std::to_string(there.size()) + " and " + std::to_string(live::List().size()));
    }
    SetEnvironmentVariableW(L"" PM_DATA_DIR_ENV, was.c_str());
    std::error_code e; std::filesystem::remove_all(dir, e);
    {   // a video's start asks for the update check under the one rule; the updater here is a program that ends at once
        const test::OwnRoot own(L"live");
        const auto last = [] { return UpdateAsks().last ? std::to_string(UpdateAsks().last) : std::string(); };
        live::Showing s; const auto video = [&] { s.Stop(); s.Say(Playing(2, 0)); };
        video(); Sleep(200); ROW(last().empty(), "no updater here: nothing is asked", last());
        wchar_t sys[MAX_PATH] = {}; GetSystemDirectoryW(sys, MAX_PATH); std::filesystem::copy_file(std::filesystem::path(sys) / "where.exe", UpdaterPath(), e);
        WriteUpdatePrefs(false, L"Stable"); video(); Sleep(200); ROW(HaveUpdater() && last().empty(), "automatic updates off: nothing is asked", last());
        WriteUpdatePrefs(true, L"Stable"); video(); ROW(until([&] { return !last().empty(); }), "a video's start asks for the update check", last());
        const std::string first = last(); video(); Sleep(200); ROW(last() == first, "the same player's next video asks nothing", last());
        // the player's own output shows the video in HDR, the engine in front of it knows nothing of that (VLC)
        const auto now = [] { const auto l = live::List(); const auto x = l.size() == 1 ? live::Read(l[0].text) : std::optional<live::Record>(); return x.value_or(live::Record{}); };
        const auto before = now(); s.Output(false); const bool still = now() == before; s.Output(true); const auto on = now(); s.Say(Playing(3, 0)); const auto more = now(); s.Output(false); const auto off = now();
        ROW(still && Join(on.runs) == Join(before.runs) + " | SDR\u2192HDR" && on.change == "SDR\u2192HDR off \u2192 on" && Join(more.runs).ends_with("SDR\u2192HDR") && Join(off.runs).find("HDR") == std::string::npos,
            "HDR by the player's own output", Join(on.runs) + " / " + on.change + " / " + Join(more.runs) + " / " + Join(off.runs));
        // ... and enlarges it, with what the engine did not: never over the engine's own upscaler
        s.Output(false, Upscaler::Rtx); const auto vsr = now(); s.Output(false, Upscaler::Nis); const auto nis = now(); s.Say(Playing(2, 4)); const auto both = now(); s.Output(false); const auto none = now();
        ROW(Join(vsr.runs).find("RTX Video Super Resolution") != std::string::npos && Join(vsr.runs).find("level") == std::string::npos && Join(nis.runs).find("NVIDIA Image Scaling") != std::string::npos && Join(both.runs).find("level 4") != std::string::npos && Join(both.runs).find("Image Scaling") == std::string::npos && Join(none.runs) == Join(both.runs),
            "enlarged by the player's own output", Join(vsr.runs) + " / " + Join(nis.runs) + " / " + Join(both.runs) + " / " + Join(none.runs));
        // ... and does not draw Colour vision assist, which nobody else does there: told while the user asks for it
        std::string eyes; const auto say = [&](const char* why, bool asked) { s.Output(false, Upscaler::Auto, {}, why); s.Eyes(asked); eyes += "["; for (const auto& l : now().lacks) eyes += l.row + " " + l.why; eyes += "]"; };
        say("output", true); say("output", false); say("failed", true); say("", true); ROW(eyes == "[ColourVision output][][ColourVision failed][]", "the assist, which the player's own output does not draw", eyes);
    }
#endif
}

#ifdef _WIN32
LOGIC_TOOL(live_player)
{
    live::Showing s;
    s.Say(Playing(2, 0));
    if (argc > 0 && std::string(argv[argc - 1]) == "quit") TerminateProcess(GetCurrentProcess(), 0);
    Sleep(20000);   // no row waits longer
    return 0;
}
#endif
// what plays now, as the app reads it: one line per video
LOGIC_TOOL(live)
{
    (void)argc; (void)argv;
    for (const auto& x : live::List()) printf("%s %s\n", x.file.c_str(), x.text.substr(0, x.text.find_last_of('}') + 1).c_str());
    return 0;
}
