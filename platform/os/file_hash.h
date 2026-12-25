// A file's SHA-256 as 64 upper-case hex digits; "" = it cannot be read. Windows: BCrypt (the processor's own instructions, a big DLL at its first
// use is tens of megabytes) and the wide path; elsewhere base/sha256.h.
#pragma once
#include "../../base/sha256.h"
#include <filesystem>
#include <string>
#ifdef _WIN32
#include "win.h"
#include <bcrypt.h>
#include <vector>
#pragma comment(lib, "bcrypt.lib")
#endif

namespace pm {
inline std::string FileHash(const std::filesystem::path& p)
{
#ifdef _WIN32
    constexpr DWORD kChunk = 1u << 20;
    constexpr size_t kDigest = 32;
    const HANDLE f = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return {};
    BCRYPT_ALG_HANDLE alg = nullptr; BCRYPT_HASH_HANDLE h = nullptr;
    std::vector<UCHAR> buf(kChunk); UCHAR d[kDigest]{}; DWORD got = 0; std::string hex;
    bool ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 && BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) == 0;
    while (ok && (ok = ReadFile(f, buf.data(), kChunk, &got, nullptr) != 0) && got) ok = BCryptHashData(h, buf.data(), got, 0) == 0;
    if (ok && BCryptFinishHash(h, d, sizeof(d), 0) == 0) for (const UCHAR c : d) { hex += "0123456789ABCDEF"[c >> 4]; hex += "0123456789ABCDEF"[c & 0xF]; }
    if (h) BCryptDestroyHash(h);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    CloseHandle(f);
    return hex;
#else
    std::error_code e; std::string hex; uint64_t size = 0;
    return std::filesystem::is_regular_file(p, e) && Sha256::File(p.string(), hex, size) ? hex : "";
#endif
}
}  // namespace pm
