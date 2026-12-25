// PushMPC installer and updater: shared helpers (Win32 only, no third-party code).
//   strings, files, SHA-256, component manifests, registry, versions, processes, logging,
//   JSON, release manifests and their RSA-SHA256 signature, downloads (WinHTTP, resumable).
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "../../../../logic/json.h"                    // JValue, JsonParse, JsonEscape (pure)
#include "../../../../logic/components/release_list.h"   // Release, ParseRelease, CheckSignature (pure)
#include "../../../../engine/include/pushmpc/pm_data_root.h"   // the names table, the registry root seam, pm::DataRoot
namespace pm {

// ------------------------------------------------------------------ constants (the contract with the filter and the docs)
constexpr const wchar_t* kRepoUrl = names::kRepoUrl;                          // the names table (pm_names.h)
constexpr const wchar_t* kRepoApiReleases = names::kRepoApiReleases;
constexpr const wchar_t* kDefaultFeed = names::kDefaultFeed;
inline std::wstring UpdateKeyDefault() { return RegKey(names::kRegSubUpdate); } // HKCU: LastCheck, Status, AvailableVersion, Message, ...
constexpr const wchar_t* kUninstallKey = names::kUninstallKey;                // HKCU
constexpr const wchar_t* kFilterClsid = names::kFilterClsid;
constexpr const wchar_t* kTaskFolder = names::kTaskFolder;
constexpr const wchar_t* kTaskName = names::kTaskName;
constexpr const wchar_t* kUpdaterExe = names::kUpdaterExe;
constexpr const wchar_t* kSetupExe = names::kSetupExe;   // the maintenance copy of PushMPC-Setup.exe in the install folder
constexpr const wchar_t* kPublisher = names::kPublisher;

// ------------------------------------------------------------------ strings
std::wstring Widen(const std::string& s);
std::string Narrow(const std::wstring& s);
std::wstring Lower(std::wstring s);
std::string Trim(const std::string& s);
std::wstring TrimW(const std::wstring& s);
bool StartsWithI(const std::wstring& s, const std::wstring& prefix);
std::wstring Format(const wchar_t* fmt, ...);
std::wstring ErrorText(DWORD err);
std::wstring UtcNowIso();       // 2026-11-23T10:15:00Z
std::wstring HumanBytes(uint64_t n);

// ------------------------------------------------------------------ files
std::wstring JoinPath(const std::wstring& a, const std::wstring& b);
std::wstring ParentDir(const std::wstring& p);
std::wstring FileName(const std::wstring& p);
std::wstring ModulePath(HMODULE m = nullptr);
std::wstring TempDir();
bool FileExists(const std::wstring& p);
bool DirExists(const std::wstring& p);
bool EnsureDir(const std::wstring& p);
bool RemoveTree(const std::wstring& p);                          // files and folders, recursive
bool CopyTree(const std::wstring& from, const std::wstring& to); // into "to" (created)
bool MoveDir(const std::wstring& from, const std::wstring& to);  // same volume rename
uint64_t FileSize(const std::wstring& p);
uint64_t TreeSize(const std::wstring& p);
bool ReadFileBytes(const std::wstring& p, std::string& out);
bool WriteFileBytes(const std::wstring& p, const std::string& data);   // via a temp file + rename
bool FilesEqual(const std::wstring& a, const std::wstring& b);

// ------------------------------------------------------------------ hashes
std::string Sha256Hex(const void* data, size_t n);                 // upper-case hex
bool Sha256File(const std::wstring& p, std::string& hexOut, std::atomic<bool>* cancel = nullptr);
std::string FileDigest(const std::wstring& p, const std::string& kind);   // sha512 | gitblob (logic/components/discover.h Digest), in hex; "" = not readable, another kind

// ------------------------------------------------------------------ component manifests (manifest.txt, see pushmpc-install.ps1)
struct ManifestFile { std::string sha; uint64_t size = 0; std::wstring rel; };
struct Manifest {
    bool valid = false;
    std::map<std::string, std::string> kv;
    std::vector<ManifestFile> files;
    std::string get(const std::string& k) const { auto i = kv.find(k); return i == kv.end() ? std::string() : i->second; }
};
Manifest ReadManifest(const std::wstring& dir);
// "" = every file present with its size (and hash when fullHash); else the first problems
std::wstring CheckManifestFiles(const std::wstring& dir, const Manifest& m, bool fullHash);

// ------------------------------------------------------------------ registry (HKCU)
std::wstring RegGetStr(HKEY root, const std::wstring& key, const std::wstring& name, const std::wstring& def = L"");
DWORD RegGetDword(HKEY root, const std::wstring& key, const std::wstring& name, DWORD def);
bool RegHasValue(HKEY root, const std::wstring& key, const std::wstring& name);
bool RegSetStr(HKEY root, const std::wstring& key, const std::wstring& name, const std::wstring& v);
bool RegSetDword(HKEY root, const std::wstring& key, const std::wstring& name, DWORD v);
bool RegDeleteTreeKey(HKEY root, const std::wstring& key);

// ------------------------------------------------------------------ versions: pm::update::CompareVersions (logic/update/update.h)
int CompareVersions(const std::string& a, const std::string& b);

// ------------------------------------------------------------------ logging (UTF-8, one line per call, timestamped)
class Log {
public:
    static void Open(const std::wstring& path);   // rotates at 2 MB (.old.log)
    static void Write(const std::wstring& line);
    static void Writef(const wchar_t* fmt, ...);
    static void SetEcho(std::function<void(const std::wstring&)> f);
private:
    static std::wstring path_;
};

// ------------------------------------------------------------------ processes
struct Holder { DWORD pid = 0; std::wstring name; std::wstring module; };
// processes that have a module loaded from one of these folders; mpc-hc / mpc-be processes whose modules cannot be
// read count as holders too (we cannot prove they do not hold the files)
std::vector<Holder> FindHolders(const std::vector<std::wstring>& dirs);
std::vector<DWORD> FindPlayerProcesses();          // the processes of the players table's rows that are closed (Row::close), this session
bool ClosePlayersGracefully(DWORD waitMs);          // WM_CLOSE to their top-level windows, then wait
// Runs a command hidden (no window), calls onLine for every output line (UTF-8 decoded); cancelEvent may be null.
// Returns the exit code, or -1 if it could not start.
int RunHidden(const std::wstring& cmdline, const std::function<void(const std::string&)>& onLine, HANDLE cancelEvent = nullptr,
              const std::wstring& workDir = L"");
std::wstring QuoteArg(const std::wstring& a);
std::wstring PowerShellExe();
std::wstring SystemExe(const wchar_t* name);       // %SystemRoot%\System32\<name>

// ------------------------------------------------------------------ JSON: logic/json.h (the one parser; pure)
// ------------------------------------------------------------------ the release list (release.json): logic/components/release_list.h (the one reader; pure)
// CheckSignature's RSA-SHA256 (PKCS#1 v1.5), by Windows; modulus and exponent big-endian
std::string WindowsRsa(const std::vector<uint8_t>& modulus, const std::vector<uint8_t>& exponent, const std::string& data, const std::vector<uint8_t>& signature);

// ------------------------------------------------------------------ downloads
struct Progress {
    std::function<void(uint64_t done, uint64_t total)> onBytes;   // total 0 = unknown
    std::atomic<bool>* cancel = nullptr;
    std::function<bool(int status)> again;   // Download: the server answered with this status instead of the file, 0 = it did not answer: whether it is asked once more (none = the usual tries)
};
enum class DlResult { Ok, Cancelled, Failed };
bool IsHttpUrl(const std::wstring& u);
bool IsFileUrl(const std::wstring& u);
std::wstring FileUrlToPath(const std::wstring& u);
// http(s): resumable (<dest>.part + Range), redirects followed; file:// or a path: copied. sha256 "" = no check.
// A finished file whose SHA-256 matches is reused without a download.
DlResult Download(const std::wstring& url, const std::wstring& dest, const std::string& sha256, const Progress& pr, std::wstring& err);
// one request for the bytes [from, from + count) of url (components::Fetch::Range): head = the answer's header lines ("" = no answer), to = what came of a
// partial answer's body; no redirect is followed. false = cancelled, or to cannot be written
bool Range(const std::wstring& url, uint64_t from, uint64_t count, const std::wstring& to, const Progress& pr, std::string& head, std::wstring& err);
// one request for a small page: its status, 0 = no whole answer came (of more than maxBytes: 413)
int Page(const std::wstring& url, std::string& out, std::wstring& err, size_t maxBytes = 8 << 20);
// ... of a page or a file, asked up to three times; status: Page's last
bool Fetch(const std::wstring& url, std::string& out, std::wstring& err, size_t maxBytes = 8 << 20, int* status = nullptr);
// relative "url" of a component: against <repository>/releases/download/<tag>/ for an http feed with a tag, else the feed's folder
std::wstring ResolveUrl(const std::wstring& feedUrl, const Release& rel, const std::string& url);
void SetUserAgent(const std::wstring& ua);

} // namespace pm
