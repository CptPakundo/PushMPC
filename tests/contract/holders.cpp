// Module "holders": the question who uses a part's files (platform/os/holders.h) where no program can be planted: an answer that never comes, one the system does not give, and that both keep
// the files where they are (logic/update/mover.h). Real programs that hold a file, each kind of holding: tests/e2e/newest.py, with the real updater.
#include "logic_test.h"
#include "../../platform/os/child.h"
#include "../../platform/os/holders.h"
#include <atomic>
#include <chrono>

LOGIC_MODULE(holders)
{
    namespace fs = std::filesystem; using namespace std::chrono_literals; using namespace pm;
    struct Gate { std::mutex m; std::condition_variable open; bool is = false; std::atomic<int> asked{ 0 }, left{ 0 }; };
    const struct { const char* label; int dumb, stuck; Answers all; int told; } rows[] = {   // of 200 files: this one has no answer, this one never comes back (-1 = none)
        { "all answer", -1, -1, Answers::All, 0 }, { "one has no answer", 7, -1, Answers::Some, 0 }, { "one never comes back", -1, 7, Answers::Late, 1 } };
    for (const auto& r : rows) {
        std::vector<int> files(200); for (int i = 0; i < 200; i++) files[i] = i;
        const auto g = std::make_shared<Gate>(); int told = 0; const auto from = std::chrono::steady_clock::now();
        const Answers all = AskEach<int>(files, [g, r](const int& i) {
            g->asked++; if (i == r.stuck) { std::unique_lock l(g->m); g->open.wait(l, [&] { return g->is; }); g->left++; }
            return i != r.dumb; }, [&] { told++; }, { 100ms, 300ms, 60s });
        const auto took = std::chrono::steady_clock::now() - from;
        CHECK_MSG(all == r.all && told == r.told && g->asked == 200, "%s: %d, a word %d times, %d files asked", r.label, int(all), told, int(g->asked));
        CHECK_MSG(r.stuck < 0 || (took >= 300ms && took < 60s), "%s: it was waited for %lld ms", r.label, (long long)std::chrono::duration_cast<std::chrono::milliseconds>(took).count());
        { std::lock_guard l(g->m); g->is = true; } g->open.notify_all();   // it comes back after nobody waits any more, and finds what it writes to
        for (int i = 0; r.stuck >= 0 && !g->left && i < 1000; i++) std::this_thread::sleep_for(10ms);
        CHECK_MSG(g->left == int(r.stuck >= 0), "%s: the late one ended", r.label);
    }
    {   // every answer comes, each after a moment, and there is no end of them: the whole question has a bound too
        const auto asked = std::make_shared<std::atomic<int>>(0); const auto from = std::chrono::steady_clock::now();
        const Answers all = AskEach<int>(std::vector<int>(100000), [asked](const int&) { ++*asked; std::this_thread::sleep_for(20ms); return true; }, {}, { 100ms, 300ms, 500ms }); const auto took = std::chrono::steady_clock::now() - from;
        CHECK_MSG(all == Answers::Late && took >= 500ms && took < 30s && *asked < 100000, "a steady trickle: %d after %lld ms, %d asked", int(all), (long long)std::chrono::duration_cast<std::chrono::milliseconds>(took).count(), int(*asked));
    }
    {   // a program that says something now and then: each line is handed on while it runs, and one that takes too long is ended with what it said by then
        struct Program { std::vector<std::string> says; bool ends; size_t at = 0; std::string said; bool over = false; bool Running() { if (at < says.size()) said += says[at++]; else over = over || ends; return !over; } std::string Text() const { return said; } void End() { over = true; } };
        for (const bool ends : { true, false }) {
            Program p{ { "one\r\ntw", "o\n", "", "three" }, ends }; std::string got; size_t beside = 0;
            const bool own = Follow(p, [&](const std::string& l) { got += "[" + l + "]"; beside += !p.over; }, 300ms, 1ms);
            CHECK_EQ(got + (own ? " ended" : p.over ? " was ended" : " runs on") + " " + std::to_string(beside), std::string(ends ? "[one][two][three] ended 2" : "[one][two] was ended 2"));
        }
    }

    const fs::path root = fs::temp_directory_path() / ("pm-holders-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())); std::error_code e;
    const auto put = [&](const fs::path& p, const char* text) { fs::create_directories(p.parent_path()); std::ofstream(p, std::ios::binary) << text; };
    put(root / "part/a.dll", "old"); put(root / "staged/a.dll", "new");
    {   // off Windows a player may have its own copy of a library: that is ours by a name only this product uses, or by its bytes; a library everybody ships under one name is not
        const std::string own = "lib" + update::Key(names::kProductNameA) + "_plugin.so"; const fs::path d = root / "copies"; put(d / "ours/libMoltenVK.dylib", "ours 1"); put(d / "ours" / own, "ours 2"); put(d / "ours/notes.txt", "text");
        put(d / "a/libMoltenVK.dylib", "ours 1"); put(d / "b/libMoltenVK.dylib", "else 1"); put(d / "c/libMoltenVK.dylib", "longer than ours"); put(d / "a" / own, "from an older version"); put(d / "a/libother.so", "ours 1"); put(d / "a/notes.txt", "text");
        Copies c(FilesAt({ d / "ours" }).files); std::string t; for (const std::string& f : { std::string("a/libMoltenVK.dylib"), std::string("b/libMoltenVK.dylib"), std::string("c/libMoltenVK.dylib"), std::string("gone/libMoltenVK.dylib"), "a/" + own, std::string("a/libother.so"), std::string("a/notes.txt"), std::string("a/libMoltenVK.dylib") }) t += c.Is((d / f).generic_string()) ? "1" : "0";
        CHECK_EQ(t, std::string("10001001"));
    }
#ifdef _WIN32
    { std::ifstream mine(root / "part/a.dll"); CHECK_MSG(!Holders({ root / "part", root / "part/a.dll", root / "part/none.dll", root / "nowhere" }), "this program itself, a file and a folder that are not there: nobody"); }
    CHECK_MSG(Holders({ root / "part", "C:\\no|name.dll" }).Why() == update::kNotAsked, "a file that cannot be asked: not nobody, and not a matter of time");
#endif
    {   // the system does not say who uses the files: nothing moves, nobody is named, and nothing is left to do
        struct Mute : update::Fs {
            bool Move(const fs::path& a, const fs::path& b) override { std::error_code x; fs::create_directories(b.parent_path(), x); fs::rename(a, b, x); return !x; }
            bool Exists(const fs::path& p) override { return fs::exists(p); }
            void Remove(const fs::path& p) override { std::error_code x; fs::remove_all(p, x); }
            bool RemoveFile(const fs::path& p) override { std::error_code x; fs::remove(p, x); return !x; }
            std::string Hash(const fs::path&) override { return "AA"; }
            update::Users Holders(const std::vector<fs::path>& at) override { asked = at; update::Users u; u.unsaid = update::kNotInTime; return u; }
            std::vector<fs::path> asked;
        } mute;
        update::Leg l{ "part", "2", "part", "previous/part", "staged", { "part" } }; l.in = { { "a.dll", "AA", {} } }; l.out = { "a.dll" };
        update::Mover m{ root, mute, [](const auto&, bool, auto) { return true; }, { l } }; const update::Went went = m.Go(false);
        std::ifstream in(root / "part/a.dll"); std::string is; in >> is;
        CHECK_EQ(is + " " + std::to_string(int(went)) + " " + m.who.who + "| " + m.why + (fs::exists(m.Journal()) ? " journal" : ""), "old " + std::to_string(int(update::Went::Held)) + " | this system did not say in time which programs use its files");
        CHECK_MSG(mute.asked == std::vector<fs::path>({ root / "part", root / "part" / "a.dll" }), "it asks for the folder that holds the part and for the file that would go");
    }
    fs::remove_all(root, e);
}
