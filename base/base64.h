// Base64 both ways (RFC 4648, with padding), small and dependency-free: the HDR profile store (logic/hdr) and the release list's signature
// and key (logic/components/release_list.h). UnB64 takes no blanks or line ends; false = not base64.
#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace pm {

inline constexpr char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
inline constexpr int kB64Bytes = 3, kB64Bits = 6, kB64Last = 63;   // three bytes are four signs of six bits
inline std::string B64(const std::vector<uint8_t>& b)
{
    std::string o;
    for (size_t i = 0; i < b.size(); i += kB64Bytes) {
        const size_t left = b.size() - i;
        const uint32_t v = uint32_t(b[i]) << 16 | (left > 1 ? uint32_t(b[i + 1]) << 8 : 0) | (left > 2 ? b[i + 2] : 0);
        for (size_t k = 0; k < 4; ++k) o += k <= left ? kB64[v >> (kB64Bits * (kB64Bytes - int(k))) & kB64Last] : '=';
    }
    return o;
}
inline bool UnB64(const std::string& s, std::vector<uint8_t>& b)
{
    b.clear();
    if (s.size() % 4) return false;
    for (size_t i = 0; i < s.size(); i += 4) {
        uint32_t v = 0; int pad = 0;
        for (int k = 0; k < 4; ++k) {
            const char c = s[i + k];
            const char* p = c && c != '=' ? std::strchr(kB64, c) : nullptr;
            if (c != '=' && !p) return false;
            pad += c == '=';
            v = v << kB64Bits | uint32_t(p ? p - kB64 : 0);
        }
        for (int k = 0; k < kB64Bytes - pad; ++k) b.push_back(uint8_t(v >> (16 - 8 * k)));
    }
    return true;
}

}  // namespace pm
