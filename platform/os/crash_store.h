// HDR tier Gaming crash records on disk (Windows): FileCrashStore (ICrashStore of logic/hdr/gaming.h) and the player's
// default root. Liveness of a record's owner: platform/os/process.h.
#pragma once
#include "../../logic/hdr/gaming.h"
#include "process.h"
#ifdef _WIN32
#include <string_view>
#include "win.h"   // windows.h lean, without min / max
#include "writer_lock.h"
#include "../../engine/include/pushmpc/pm_data_root.h"

namespace pm::hdr {

// Crash records on disk: one file per record under root (default %LOCALAPPDATA%\PushMPC\hdr, see DefaultCrashRoot),
// named after the FNV-1a hash of the key + the owner pid (the key holds ':'), written to a temp file in the same folder
// and renamed over the old one. Load skips temp files, unreadable files, files whose name does not match their body,
// and records whose restore target is Gaming.
class FileCrashStore : public ICrashStore {
public:
    explicit FileCrashStore(std::wstring root) : root_(std::move(root)) {}
    const std::wstring& Root() const { return root_; }
    std::wstring NameFor(const std::string& key, uint32_t pid) const
    {
        wchar_t b[64];
        swprintf(b, 64, L"%016llx_%u.rec", (unsigned long long)Fnv1a64(reinterpret_cast<const uint8_t*>(key.data()), key.size()), pid);
        return b;
    }
    bool Write(const CrashRecord& r) override
    {
        if (root_.empty()) return false;
        const size_t cut = root_.find_last_of(L"\\/");
        if (cut != std::wstring::npos && cut > 3) CreateDirectoryW(root_.substr(0, cut).c_str(), nullptr);   // PushMPC, then hdr
        if (root_.empty()) return false;   // no root = no record = no switch
        CreateDirectoryW(root_.c_str(), nullptr);
        const std::string body = "pmhdr1\n" + r.key + "\n" + r.gdiName + "\n" + std::to_string(int(r.prior)) + "\n" + std::to_string(r.ownerPid)
            + "\n" + std::to_string(r.ownerStart) + "\n";
        const std::wstring fin = root_ + L"\\" + NameFor(r.key, r.ownerPid);
        const std::wstring tmp = fin + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
        HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        DWORD n = 0;
        const bool ok = WriteFile(h, body.data(), DWORD(body.size()), &n, nullptr) && n == body.size() && FlushFileBuffers(h);
        CloseHandle(h);
        if (!ok || !MoveFileExW(tmp.c_str(), fin.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) { DeleteFileW(tmp.c_str()); return false; }
        return true;
    }
    void Clear(const std::string& key, uint32_t pid) override { DeleteFileW((root_ + L"\\" + NameFor(key, pid)).c_str()); }
    std::vector<CrashRecord> Load() override
    {
        std::vector<CrashRecord> out;
        ForEach(L".rec", [&](const std::wstring& name) {
            CrashRecord r; bool ours = true;
            if (Parse(root_ + L"\\" + name, r, ours) && NameFor(r.key, r.ownerPid) == name) out.push_back(r);
        });
        return out;
    }
    std::shared_ptr<void> Turn(bool patient) override
    {
        const auto l = std::make_shared<WriterLock>(names::kLentMutexWin, patient ? INFINITE : WriterLock::kWaitMs);
        return l->held() ? std::shared_ptr<void>(l) : nullptr;
    }
    // A record no reader can use (read in full, of this format, damaged or under another record's name) and the temp file of a
    // writer that is gone go; a file that cannot be read now or of another format stays. A writer at work holds its temp file
    // open alone, so the delete fails (between its close and its rename: its Write fails, and no record = no switch).
    void Prune() override
    {
        ForEach(L".rec", [&](const std::wstring& name) {
            CrashRecord r; bool ours = false;
            const bool good = Parse(root_ + L"\\" + name, r, ours) && NameFor(r.key, r.ownerPid) == name;
            if (ours && !good) DeleteFileW((root_ + L"\\" + name).c_str());
        });
        ForEach(L".tmp", [&](const std::wstring& name) {
            DeleteFileW((root_ + L"\\" + name).c_str());
        });
    }

private:
    template <class Use> void ForEach(const std::wstring& ext, Use use) const
    {
        WIN32_FIND_DATAW fd;
        HANDLE f = FindFirstFileW((root_ + L"\\*" + ext).c_str(), &fd);
        if (f == INVALID_HANDLE_VALUE) return;
        do {
            const std::wstring name = fd.cFileName;
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && name.size() > ext.size() && name.compare(name.size() - ext.size(), ext.size(), ext) == 0) use(name);   // "*.rec" also matches 8.3 names
        } while (FindNextFileW(f, &fd));
        FindClose(f);
    }
    // ours: the whole file was read and it is not another version's record
    static bool Parse(const std::wstring& path, CrashRecord& r, bool& ours)
    {
        ours = false;
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        char buf[2048]; DWORD n = 0;
        const bool rd = ReadFile(h, buf, sizeof(buf), &n, nullptr) != 0;
        CloseHandle(h);
        const std::string_view head(buf, n);
        ours = rd && (!head.starts_with("pmhdr") || head.starts_with("pmhdr1\n"));
        if (!rd || n == 0 || n >= sizeof(buf)) return false;
        std::vector<std::string> ln; std::string cur;
        for (DWORD i = 0; i < n; ++i) { if (buf[i] == '\n') { ln.push_back(cur); cur.clear(); } else cur += buf[i]; }
        if (!cur.empty() || ln.size() != 6 || ln[0] != "pmhdr1" || ln[1].empty() || ln[2].empty()) return false;
        char* e = nullptr;
        const long pr = std::strtol(ln[3].c_str(), &e, 10);
        if (ln[3].empty() || *e || (pr != int(OutputMode::Sdr) && pr != int(OutputMode::Hdr10))) return false;   // never Gaming
        const unsigned long long pid = std::strtoull(ln[4].c_str(), &e, 10);
        if (ln[4].empty() || *e || pid == 0 || pid > 0xffffffffull) return false;
        const unsigned long long st = std::strtoull(ln[5].c_str(), &e, 10);
        if (ln[5].empty() || *e) return false;
        r.key = ln[1]; r.gdiName = ln[2]; r.prior = OutputMode(pr); r.ownerPid = uint32_t(pid); r.ownerStart = st;
        return true;
    }
    std::wstring root_;
};
// The player's default root; the tests only read it (their temp root must stay out of its folder), never write there.
inline std::wstring DefaultCrashRoot()
{
    return pm::DataPath(L"hdr");
}
}  // namespace pm::hdr
#endif
