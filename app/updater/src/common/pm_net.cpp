// PushMPC installer and updater: downloads over WinHTTP (whole: resumable, redirects, SHA-256; one range of a file) and file copies.
#include "pm_common.h"
#include "../../../../logic/components/fetch.h"

#include <winhttp.h>
#include <shlwapi.h>
#include <algorithm>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "shlwapi.lib")

namespace pm {

static std::wstring g_ua = names::kProductName;
void SetUserAgent(const std::wstring& ua) { g_ua = ua; }

bool IsHttpUrl(const std::wstring& u) { return StartsWithI(u, L"http://") || StartsWithI(u, L"https://"); }
bool IsFileUrl(const std::wstring& u) { return StartsWithI(u, L"file:"); }
std::wstring FileUrlToPath(const std::wstring& u) {
    if (!IsFileUrl(u)) return u;
    wchar_t buf[2048]; DWORD n = 2048;
    if (PathCreateFromUrlW(u.c_str(), buf, &n, 0) == S_OK) return buf;
    return u.substr(5);
}

namespace {
struct Http {
    HINTERNET s = nullptr, c = nullptr, r = nullptr;
    ~Http() { if (r) WinHttpCloseHandle(r); if (c) WinHttpCloseHandle(c); if (s) WinHttpCloseHandle(s); }
};
// opens a GET request and receives the response headers; status out; from > 0: the rest from there; count > 0: these bytes alone, and no redirect is followed
bool Open(Http& h, const std::wstring& url, uint64_t from, uint64_t count, DWORD& status, std::wstring& err) {
    URL_COMPONENTS uc{ sizeof(uc) };
    wchar_t host[512]{}, path[4096]{};
    uc.lpszHostName = host; uc.dwHostNameLength = 512; uc.lpszUrlPath = path; uc.dwUrlPathLength = 4096;
    wchar_t extra[4096]{}; uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 4096;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) { err = L"bad URL " + url; return false; }
    h.s = WinHttpOpen(g_ua.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!h.s) h.s = WinHttpOpen(g_ua.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!h.s) { err = L"WinHttpOpen: " + ErrorText(GetLastError()); return false; }
    WinHttpSetTimeouts(h.s, 15000, 15000, 30000, 30000);
    DWORD proto = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | 0x2000 /* TLS 1.3 */;
    if (!WinHttpSetOption(h.s, WINHTTP_OPTION_SECURE_PROTOCOLS, &proto, sizeof(proto))) {
        proto = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
        WinHttpSetOption(h.s, WINHTTP_OPTION_SECURE_PROTOCOLS, &proto, sizeof(proto));
    }
    h.c = WinHttpConnect(h.s, host, uc.nPort, 0);
    if (!h.c) { err = L"connect: " + ErrorText(GetLastError()); return false; }
    std::wstring object = std::wstring(path) + extra;
    h.r = WinHttpOpenRequest(h.c, L"GET", object.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                             uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    if (!h.r) { err = L"request: " + ErrorText(GetLastError()); return false; }
    DWORD redir = count ? WINHTTP_OPTION_REDIRECT_POLICY_NEVER : WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    WinHttpSetOption(h.r, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof(redir));
    std::wstring hdr = L"Accept: */*\r\n";
    if (StartsWithI(url, L"https://api.github.com/")) hdr = L"Accept: application/vnd.github+json\r\n";
    if (count) hdr += Format(L"Range: bytes=%llu-%llu\r\n", from, from + count - 1);
    else if (from) hdr += Format(L"Range: bytes=%llu-\r\n", from);
    if (!WinHttpSendRequest(h.r, hdr.c_str(), DWORD(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) || !WinHttpReceiveResponse(h.r, nullptr)) {
        err = L"download: " + ErrorText(GetLastError()); return false;
    }
    DWORD sz = sizeof(status);
    WinHttpQueryHeaders(h.r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
    return true;
}
uint64_t ContentLength(Http& h) {
    wchar_t buf[64]{}; DWORD sz = sizeof(buf);
    if (!WinHttpQueryHeaders(h.r, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, buf, &sz, WINHTTP_NO_HEADER_INDEX)) return 0;
    return _wcstoui64(buf, nullptr, 10);
}
uint64_t ContentRangeTotal(Http& h) {
    wchar_t buf[128]{}; DWORD sz = sizeof(buf);
    if (!WinHttpQueryHeaders(h.r, WINHTTP_QUERY_CONTENT_RANGE, WINHTTP_HEADER_NAME_BY_INDEX, buf, &sz, WINHTTP_NO_HEADER_INDEX)) return 0;
    const wchar_t* slash = wcschr(buf, L'/');
    return slash ? _wcstoui64(slash + 1, nullptr, 10) : 0;
}
// the body into f, behind the done bytes that are there; no further than most
enum class Body { Whole, Cut, Cancelled, Unwritten };
Body Save(Http& h, HANDLE f, uint64_t most, uint64_t& done, uint64_t total, const Progress& pr, std::wstring& err) {
    std::vector<char> buf(1 << 18);
    for (ULONGLONG lastCb = 0; done <= most;) {
        if (pr.cancel && pr.cancel->load()) return Body::Cancelled;
        DWORD got = 0, put = 0;
        if (!WinHttpReadData(h.r, buf.data(), DWORD(buf.size()), &got)) { err = L"read: " + ErrorText(GetLastError()); return Body::Cut; }
        if (!got) break;
        if (!WriteFile(f, buf.data(), got, &put, nullptr) || put != got) { err = L"write failed: " + ErrorText(GetLastError()); return Body::Unwritten; }
        done += got;
        const ULONGLONG now = GetTickCount64();
        if (pr.onBytes && now - lastCb > 100) { pr.onBytes(done, total); lastCb = now; }
    }
    return total && done < total ? Body::Cut : Body::Whole;
}
bool CheckSha(const std::wstring& file, const std::string& sha, std::atomic<bool>* cancel) {
    if (sha.empty()) return true;
    std::string h;
    return Sha256File(file, h, cancel) && _stricmp(h.c_str(), sha.c_str()) == 0;
}
}

DlResult Download(const std::wstring& url0, const std::wstring& dest, const std::string& sha256, const Progress& pr, std::wstring& err) {
    EnsureDir(ParentDir(dest));
    if (FileExists(dest) && !sha256.empty() && CheckSha(dest, sha256, pr.cancel)) {
        if (pr.onBytes) pr.onBytes(FileSize(dest), FileSize(dest));
        return DlResult::Ok;
    }
    const std::wstring part = dest + L".part";
    // ----- a file or file:// URL: copy with progress
    if (!IsHttpUrl(url0)) {
        std::wstring src = FileUrlToPath(url0);
        if (!FileExists(src)) { err = L"not found: " + src; return DlResult::Failed; }
        struct Ctx { const Progress* pr; } ctx{ &pr };
        BOOL cancelFlag = FALSE;
        auto cb = [](LARGE_INTEGER total, LARGE_INTEGER done, LARGE_INTEGER, LARGE_INTEGER, DWORD, DWORD, HANDLE, HANDLE, LPVOID p) -> DWORD {
            auto* c = static_cast<Ctx*>(p);
            if (c->pr->onBytes) c->pr->onBytes(uint64_t(done.QuadPart), uint64_t(total.QuadPart));
            return (c->pr->cancel && c->pr->cancel->load()) ? PROGRESS_CANCEL : PROGRESS_CONTINUE;
        };
        if (!CopyFileExW(src.c_str(), part.c_str(), cb, &ctx, &cancelFlag, 0)) {
            DWORD e = GetLastError(); DeleteFileW(part.c_str());
            if (e == ERROR_REQUEST_ABORTED) return DlResult::Cancelled;
            err = L"copy " + src + L": " + ErrorText(e); return DlResult::Failed;
        }
    } else {
        // ----- http(s): resumable into <dest>.part
        int attempts = 0;
        for (;;) {
            if (pr.cancel && pr.cancel->load()) return DlResult::Cancelled;
            uint64_t have = FileSize(part);
            Http h; DWORD status = 0; std::wstring e;
            bool opened = Open(h, url0, have, 0, status, e);
            if (opened && status == 416 && have) {
                // the part may already be complete; else start over
                if (CheckSha(part, sha256, pr.cancel) && !sha256.empty()) break;
                DeleteFileW(part.c_str()); continue;
            }
            if (!opened || (status != 200 && status != 206)) {
                if (opened) e = Format(L"HTTP %lu for ", status) + url0;
                const bool again = !pr.again || pr.again(int(status));
                if (!again || (status >= 400 && status < 500 && status != 408 && status != 429)) { err = e; return DlResult::Failed; }
                if (++attempts >= 4) { err = e; return DlResult::Failed; }
                Log::Writef(L"download retry %d: %s", attempts, e.c_str());
                Sleep(2000u * attempts);
                continue;
            }
            bool append = status == 206 && have;
            uint64_t total = append ? ContentRangeTotal(h) : ContentLength(h);
            if (!append) have = 0;
            HANDLE f = CreateFileW(part.c_str(), FILE_GENERIC_WRITE, FILE_SHARE_READ, nullptr, append ? OPEN_ALWAYS : CREATE_ALWAYS, 0, nullptr);
            if (f == INVALID_HANDLE_VALUE) { err = L"cannot write " + part + L": " + ErrorText(GetLastError()); return DlResult::Failed; }
            if (append) { LARGE_INTEGER z{}; SetFilePointerEx(f, z, nullptr, FILE_END); }
            uint64_t done = have;
            const Body b = Save(h, f, UINT64_MAX, done, total, pr, e);
            CloseHandle(f);
            if (b == Body::Cancelled) return DlResult::Cancelled;
            if (b == Body::Unwritten) { err = e; return DlResult::Failed; }
            if (pr.onBytes) pr.onBytes(done, total);
            if (b == Body::Cut) {
                if (++attempts >= components::kTries) { err = e.empty() ? L"the connection closed early" : e; return DlResult::Failed; }
                Log::Writef(L"download interrupted at %llu of %llu bytes, resuming (%s)", done, total, e.c_str());
                Sleep(DWORD(components::kWaitMs * attempts));
                continue;
            }
            break;
        }
    }
    if (!CheckSha(part, sha256, pr.cancel)) {
        if (pr.cancel && pr.cancel->load()) return DlResult::Cancelled;
        DeleteFileW(part.c_str());
        err = L"the download does not match its SHA-256 (" + Widen(sha256) + L"), so it was deleted";
        return DlResult::Failed;
    }
    if (!MoveFileExW(part.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING)) { err = L"rename: " + ErrorText(GetLastError()); return DlResult::Failed; }
    return DlResult::Ok;
}

bool Range(const std::wstring& url, uint64_t from, uint64_t count, const std::wstring& to, const Progress& pr, std::string& head, std::wstring& err) {
    head.clear();
    if (pr.cancel && pr.cancel->load()) return false;
    Http h; DWORD status = 0, size = 0;
    if (!Open(h, url, from, count, status, err)) return true;
    WinHttpQueryHeaders(h.r, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, WINHTTP_NO_OUTPUT_BUFFER, &size, WINHTTP_NO_HEADER_INDEX);
    std::wstring lines(size / sizeof(wchar_t), L'\0');
    if (size && WinHttpQueryHeaders(h.r, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, lines.data(), &size, WINHTTP_NO_HEADER_INDEX)) head = Narrow(lines);
    if (status != HTTP_STATUS_PARTIAL_CONTENT) return true;   // its body may be the whole file: not read
    HANDLE f = CreateFileW(to.c_str(), FILE_GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) { err = L"cannot write " + to + L": " + ErrorText(GetLastError()); return false; }
    uint64_t done = 0;
    const Body b = Save(h, f, count, done, count, pr, err);
    CloseHandle(f);
    return b == Body::Whole || b == Body::Cut;
}

int Page(const std::wstring& url, std::string& out, std::wstring& err, size_t maxBytes) {
    out.clear();
    Http h; DWORD status = 0, got = 0;
    if (!Open(h, url, 0, 0, status, err)) return 0;
    if (status != HTTP_STATUS_OK) { err = Format(L"HTTP %lu for ", status) + url; return int(status); }
    for (char buf[16384];;) {
        if (!WinHttpReadData(h.r, buf, sizeof(buf), &got)) { err = L"read: " + ErrorText(GetLastError()); return 0; }
        if (!got) return int(status);
        out.append(buf, got);
        if (out.size() > maxBytes) { err = L"response too large: " + url; return HTTP_STATUS_REQUEST_TOO_LARGE; }
    }
}
bool Fetch(const std::wstring& url, std::string& out, std::wstring& err, size_t maxBytes, int* answered) {
    out.clear();
    if (!IsHttpUrl(url)) {
        std::wstring p = FileUrlToPath(url);
        if (!ReadFileBytes(p, out)) { err = L"cannot read " + p; return false; }
        return true;
    }
    for (int attempt = 1;; attempt++) {
        const int status = Page(url, out, err, maxBytes);
        if (answered) *answered = status;
        if (status == HTTP_STATUS_OK) return true;
        if ((status && status < HTTP_STATUS_SERVER_ERROR) || attempt >= 3) return false;
        Sleep(1500);
    }
}

std::wstring ResolveUrl(const std::wstring& feedUrl, const Release& rel, const std::string& url) { return Widen(ResolveUrl(Narrow(feedUrl), rel, url)); }

} // namespace pm
