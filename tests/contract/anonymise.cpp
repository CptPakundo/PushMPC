// Module "anonymise": pm::Anonymise (platform/os/anonymise.h), the Help tab's and the About page's diagnostics scrub, on made-up folders and names
// (never this PC's: every row passes all five). One row per step of the header's list: input -> the whole expected output.
#include "logic_test.h"
#include "../../platform/os/diagnostics.h"
#include "../../platform/store/own_root.h"

LOGIC_MODULE(anonymise) {
    {   // the newest log of a folder: its errors, then its last lines
        const pm::test::OwnRoot own(L"diag"); const std::filesystem::path dir(own.data);
        const auto put = [&](const char* name, const std::string& text) { if (FILE* f = _wfopen((dir / name).c_str(), L"wb")) { fwrite(text.data(), 1, text.size(), f); fclose(f); } };
        put("a.log", "old error\n"); std::string t = "open failed\n"; for (int i = 0; i < 300; ++i) t += "line " + std::to_string(i) + "\n";
        std::filesystem::last_write_time(dir / "a.log", std::filesystem::file_time_type::clock::now() - std::chrono::hours(1)); put("b.log", t); put("c.txt", "error\n");
        const std::wstring got = pm::diag::NewestLog(dir.wstring(), L"*.log");
        CHECK_MSG(got.starts_with(L"\r\n[Errors in the log]\r\nopen failed\r\n\r\n[Last 200 log lines]\r\nline 100\r\n") && got.ends_with(L"line 299\r\n"), "diagnostics: the newest log: %ls", got.substr(0, 120).c_str());
        CHECK(pm::diag::NewestLog(dir.wstring(), L"filter-*.log").empty());
    }
    const pm::anon::Names pc{ L"C:\\Users\\Mirelle\\AppData\\Local", L"C:\\Users\\Mirelle\\AppData\\Roaming", L"C:\\Users\\Mirelle", L"Mirelle", L"OAKDESK7" };
    // the shield row: a user name inside the project's public repository URL stays there, and only there
    const std::wstring repo = pm::anon::RepoKey(), owner = repo.substr(repo.find(L'/') + 1, repo.find(L'/', repo.find(L'/') + 1) - repo.find(L'/') - 1);
    pm::anon::Names inRepo = pc; inRepo.user = owner;
    const pm::anon::Names tux{ L"", L"", L"/home/mirelle", L"mirelle", L"oakdesk7", true }, mac{ L"", L"", L"/Users/mirelle", L"mirelle", L"oakdesk7", true };
    struct Row { const char* id; std::wstring in, want; const pm::anon::Names* names; };
    const Row rows[] = {
        { "video path", L"opened E:\\Shows\\Some Show - Episode 2.mkv now", L"opened <video>.mkv now", &pc },
        { "video name", L"name Other.Show.S01E01.avi; next", L"name <video>.avi; next", &pc },
        { "unc", L"play \\\\nas\\share\\movie.m2ts", L"play <video>.m2ts", &pc },
        { "video quoted", L"open \"My Film (2020).mp4\" done", L"open \"<video>.mp4\" done", &pc },
        { "numbers kept", L"VSR 1.264 ms, H.264 stream", L"VSR 1.264 ms, H.264 stream", &pc },
        { "localappdata", L"log C:\\Users\\Mirelle\\AppData\\Local\\PushMPC\\logs\\filter-1.log", L"log %LOCALAPPDATA%\\PushMPC\\logs\\filter-1.log", &pc },
        { "appdata", L"ini C:\\Users\\Mirelle\\AppData\\Roaming\\MPC-HC\\mpc-hc.ini", L"ini %APPDATA%\\MPC-HC\\mpc-hc.ini", &pc },
        { "profile", L"dump C:\\Users\\Mirelle\\Desktop\\crash.dmp", L"dump %USERPROFILE%\\Desktop\\crash.dmp", &pc },
        { "other path", L"core F:\\Tools\\PushMPC\\pushcore.dll; ok", L"core F:\\<path>; ok", &pc },
        { "system kept", L"exe C:\\Program Files\\MPC-HC\\mpc-hc64.exe", L"exe C:\\Program Files\\MPC-HC\\mpc-hc64.exe", &pc },
        { "user", L"user Mirelle signed in", L"user <user> signed in", &pc },
        { "computer", L"host oakdesk7 up", L"host <computer> up", &pc },
        { "Linux: video path", L"opened /home/mirelle/My Films/Some Show - Episode 2.mkv now", L"opened <video>.mkv now", &tux },
        { "Linux: home folder", L"log /home/mirelle/.local/state/pushmpc/logs/vsplugin-1.log", L"log ~/.local/state/pushmpc/logs/vsplugin-1.log", &tux },
        { "Linux: other path", L"data=/mnt/Stuff of mine/x; ok", L"data=/<path>; ok", &tux },
        { "Linux: system kept, what follows it not", L"exe /usr/bin/mpv --conf=/srv/a/b", L"exe /usr/bin/mpv --conf=/<path>", &tux },
        { "Linux: no path", L"24000/1001 and/or 3 / 4, https://example.org/x at Oakdesk7 of mirelle", L"24000/1001 and/or 3 / 4, https://example.org/x at <computer> of <user>", &tux },
        { "macOS: home folder and a disk", L"/Users/mirelle/Library/Logs/PushMPC/a.log, /Volumes/Films/b", L"~/Library/Logs/PushMPC/a.log, /<path>", &mac },
        // the RC1 crash (std::regex_error on a long log): a linear scan takes any length
        { "long", std::wstring(20000, L'x') + L".mkv " + std::wstring(5000, L'a') + L" b.mkv c", L"<video>.mkv " + std::wstring(5000, L'a') + L" <video>.mkv c", &pc },
        { "repository kept", L"feed https://" + repo + L"/releases/latest/download/release.json; HTTPS://" + repo + L"; user " + owner + L" at C:\\Users\\Mirelle\\x; host ok",
          L"feed https://" + repo + L"/releases/latest/download/release.json; HTTPS://" + repo + L"; user <user> at %USERPROFILE%\\x; host ok", &inRepo },
    };
    for (const Row& r : rows) {
        const std::wstring got = pm::Anonymise(r.in, *r.names);
        if (got != r.want && r.want.size() < 300) std::printf("  anonymise row %s: got \"%ls\"\n", r.id, got.c_str());
        else if (got != r.want) std::printf("  anonymise row %s: got %zu chars, want %zu\n", r.id, got.size(), r.want.size());
        CHECK(got == r.want);
    }
    CHECK(owner.size() >= 3 && repo.find(owner) != std::wstring::npos);   // the shield row's name is a real part of the URL (3+ characters are replaced)
}
