// What the pure modules (logic/update, logic/components) get from Windows: the file system and the one download.
#pragma once
#include "updater.h"
#include "../../../base/env.h"
#include "../../../platform/os/holders.h"                    // who uses the files
#include "../../../platform/os/pc_arch.h"
#include "../../../platform/os/playing.h"                    // and does a player run with any of them
#include "../../../platform/os/process.h"                    // is that player still running
#include "../../../platform/os/signed.h"                     // a vendor's signature on a fetched program file

namespace pm::updater {
inline std::wstring W(const fs::path& p) { return p.lexically_normal().wstring(); }
struct WinFs : update::Fs {
    bool Move(const fs::path& a, const fs::path& b) override { EnsureDir(ParentDir(W(b))); return MoveDir(W(a), W(b)); }
    bool Exists(const fs::path& p) override { return GetFileAttributesW(W(p).c_str()) != INVALID_FILE_ATTRIBUTES; }
    bool Write(const fs::path& p, const std::string& text) override { return WriteFileBytes(W(p), text); }   // flushed, then renamed
    void Remove(const fs::path& p) override { RemoveTree(W(p)); }
    bool RemoveFile(const fs::path& p) override { const DWORD e = DeleteFileW(W(p).c_str()) ? 0 : GetLastError(); return !e || e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND; }
    std::string Hash(const fs::path& p) override { std::string h; return Sha256File(W(p), h) ? h : std::string(); }
    std::function<void()> looking;   // a word for whoever waits, when the question who uses the files takes long
    update::Users Holders(const std::vector<fs::path>& at) override { return pm::Holders(at, looking); }
    std::optional<pm::Players> players;
    update::Users Films() override { return pm::Players::Films(); }
    update::Users Playing() override { if (!players) { cl::Facts here; here.arch = pm::PcArch(); players.emplace(InstallDir(), cl::PlayersFolders(here)); } return players->Playing(looking); }
};
// the component store's lock (logic/components: held from Load to Save by every writer): LockFileEx on <dir>\<kLockFile> (Setup's
// uninstall removes it with the store); it waits for another holder and is released when the handle closes or the process ends (never stale)
struct StoreLock {
    // a run that holds it says so to the step of Setup's it starts: what that step runs goes on under it
    struct Lent { Lent() { SetEnvironmentVariableW(L"PUSHMPC_STORE_HELD", L"1"); } ~Lent() { SetEnvironmentVariableW(L"PUSHMPC_STORE_HELD", nullptr); } };
    HANDLE h = INVALID_HANDLE_VALUE; bool ours = false;
    explicit StoreLock(const std::wstring& dir) {
        if (ours = pm_env_w(L"PUSHMPC_STORE_HELD", nullptr, 0) > 0; ours) return;
        EnsureDir(dir);
        h = CreateFileW((dir + L"\\" + Widen(pm::components::kLockFile)).c_str(), GENERIC_READ | GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        OVERLAPPED o{};
        if (h != INVALID_HANDLE_VALUE && !LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &o)) { CloseHandle(h); h = INVALID_HANDLE_VALUE; }
    }
    ~StoreLock() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    explicit operator bool() const { return ours || h != INVALID_HANDLE_VALUE; }
};
// the players write their notes below the data root: the install root of an installed copy (a copy elsewhere has none)
inline void PlayersNotes(const fs::path& root) { cl::TakeNotes(root, root, pm::ProcessRuns); }
// what the component engine and the update loop fetch, through the one download (SHA-256 checked). A pin's or a list's address: https;
// file:// and loopback only for developer tests (--test-loopback). feed: the update loop's own list names it, whatever the feed is
struct WinFetch : pm::components::Fetch {
    Progress pr; bool feed = false; std::wstring err; std::string host; bool pinned = true, mute = false;   // host: the one asked now; pinned: its file's hash is known; mute: it did not answer
    WinFetch() {
        rsa = WindowsRsa; pr.cancel = &g_parentGone; pr.onBytes = [this](uint64_t done, uint64_t of) { Coming(done, of); };
        pr.again = [this](int status) {
            if (mute = !status; mute) return !NoNetwork();
            Answered(host, true); const bool often = discover::Status(status) == discover::End::TooOften; if (often) shut.insert(host); return !often || pinned; };   // a newer version can wait, a part the user wants now is asked for again
    }
    bool Allowed(const std::wstring& u) const { return feed || StartsWithI(u, L"https://") || (g.testLoopback && (IsFileUrl(u) || StartsWithI(u, L"http://127.0.0.1:") || StartsWithI(u, L"http://localhost:"))); }
    static std::vector<fs::path> From() { std::vector<fs::path> r; std::wstringstream in(g.from); for (std::wstring d; std::getline(in, d, L'|');) if (!d.empty()) r.push_back(d); return r; }   // --from
    void Have(const pm::components::Pinned& p, const fs::path& to) override {   // an earlier run's download folder, then --from
        EnsureDir(ParentDir(W(to)));
        if (p.sha256.empty() || FileExists(W(to))) return;
        std::vector<fs::path> dirs = From(); dirs.insert(dirs.begin(), Dir(L"download"));
        for (const fs::path& d : dirs) {
            std::string sha; const std::wstring f = JoinPath(W(d), FileName(Widen(p.url)));
            if (FileExists(f) && Sha256File(f, sha) && pm::update::EqI(sha, p.sha256) && (CreateHardLinkW(W(to).c_str(), f.c_str(), nullptr) || CopyFileW(f.c_str(), W(to).c_str(), TRUE))) return;
        }
    }
    // a PushFPS or Veyra has the same files below its own folder, as they lie below runtime\ here
    bool Near(const pm::components::Pinned& p, const fs::path& to) override {
        const size_t cut = p.rel.find('/'); std::error_code e;
        for (const fs::path& d : From()) if (const fs::path f = cut == p.rel.npos ? fs::path() : d / p.rel.substr(cut + 1); !f.empty() && fs::file_size(f, e) == p.size && !e && fs::copy_file(f, to, fs::copy_options::overwrite_existing, e)) return true;
        return false;
    }
    bool Get(const pm::components::Pinned& p, const fs::path& to) override {
        const std::wstring u = Widen(p.url);
        if (!Allowed(u)) return false;
        Have(p, to); host = discover::Host(p.url); pinned = !p.sha256.empty(); mute = false;
        if (Dead(p.url) && !FileExists(W(to))) return false;
        const DlResult r = pm::Download(u, W(to), p.sha256, pr, err);
        if (mute && r == DlResult::Failed) Answered(host, false);
        stopped = r == DlResult::Cancelled || g_parentGone;
        return r == DlResult::Ok;
    }
    bool Range(const std::string& url, uint64_t from, uint64_t count, const fs::path& to, std::string& head) override {
        const bool came = IsHttpUrl(Widen(url)) && Allowed(Widen(url)) && pm::Range(Widen(url), from, count, W(to), pr, head, err);
        stopped = stopped || g_parentGone;
        return came;
    }
    // Windows' tar.exe reads a .7z only where it was built with LZMA (not proven on Windows 10): there 7-Zip's pinned extractor does. It lies
    // beside the archive, in the run's own folder, and goes with it
    bool Unpack(const fs::path& archive, const std::vector<std::string>& members, const fs::path& to) override {
        char head[6] = {}; std::ifstream(archive, std::ios::binary).read(head, sizeof head);
        const bool seven = std::string_view(head, sizeof head) == std::string_view("7z\xBC\xAF\x27\x1C", sizeof head);
        if (!(seven && pm_env_wstr(L"PUSHMPC_RIFE_UNPACK") == L"7zr") && Extract(W(archive), W(to), err, members)) return true;
        if (!seven) return false;
        pm::components::Pinned p; p.url = pm::components::kUnpackerUrl; p.sha256 = pm::components::kUnpackerSha256;
        const fs::path tool = archive.parent_path() / "7zr.exe";
        Log::Write(L"tar.exe does not read " + W(archive) + L": 7-Zip's extractor does");
        return Get(p, tool) && Extract(W(archive), W(to), err, members, W(tool));
    }
    bool Signed(const fs::path& file, const std::string& name) override { std::string who; return pm::SignedBy(file, name, who); }
    int Page(const std::string& url, std::string& body) override { const std::wstring u = Widen(url); return IsHttpUrl(u) && Allowed(u) ? pm::Page(u, body, err) : 0; }
    std::string Digest(const fs::path& file, const std::string& kind) override { return FileDigest(W(file), kind); }
    discover::Sign Signer(const fs::path& file, std::string& who) override { const Signature s = SignerOf(file, true, who); return s == Signature::Valid ? discover::Sign::Valid : s == Signature::Unasked ? discover::Sign::Unknown : discover::Sign::None; }
};
}  // namespace pm::updater
