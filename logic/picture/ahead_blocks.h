// logic/picture/ahead_blocks.h: what reading a film ahead of the player says about each of its pictures, and the bytes it travels and is kept in: the same between
// the program that reads (engines/ahead), the player that asks (platform/ahead/client.h) and the file it is kept in (platform/ahead/kept.h).
// Pure. Contract: tests/contract/ahead.cpp.
#pragma once
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <vector>
#include "../../base/fnv.h"

namespace pm::ahead {

inline constexpr int64_t kSecond = 10'000'000;   // film time is in 100 ns, as DirectShow's and the decoder's after rescaling
inline constexpr int64_t kNowhere = std::numeric_limits<int64_t>::min(), kForever = std::numeric_limits<int64_t>::max();

// One picture of the film. score: how sure the network is that this is the last one of its shot; light: its mean light; change: what changed since the picture
// before without the change of the mean light (logic/picture/cut.h mrSad), the two a player's guard measures too, by which scan and playback are matched
struct Picture { int64_t at = 0; uint8_t score = 0, light = 0, change = 0; bool operator==(const Picture&) const = default; };

inline constexpr float kByte = 255.0f, kMostChange = 0.25f;   // change is kept as a root: steps of 0.0001 near 0.003, of 0.002 near 0.1, where films differ
inline uint8_t ToByte(float x) { return uint8_t(std::lround(std::clamp(x, 0.0f, 1.0f) * kByte)); }
inline float FromByte(uint8_t b) { return float(b) / kByte; }
inline uint8_t ChangeToByte(float x) { return ToByte(std::sqrt(std::clamp(x, 0.0f, kMostChange) / kMostChange)); }
inline float ChangeFromByte(uint8_t b) { return FromByte(b) * FromByte(b) * kMostChange; }

// Some pictures that follow one another. fresh: they do not follow the ones of the block before
struct Block { bool fresh = true; std::vector<Picture> pictures; bool operator==(const Block&) const = default; };

// A message, on the pipe and in the file alike: its kind, its length, a sum over its bytes, its bytes
enum class Kind : uint8_t { Block = 'B', Film = 'F', State = 'S', Asked = 'A', Heard = 'P' };   // the last two go to the program
inline constexpr size_t kHead = sizeof(Kind) + 2 * sizeof(uint32_t), kMostBytes = size_t{ 1 } << 24;

namespace bytes {
inline constexpr int kSeven = 7;
inline constexpr uint8_t kMore = 0x80, kLow = 0x7f;
template <class T> void Put(std::string& s, T v) { char b[sizeof v]; std::memcpy(b, &v, sizeof v); s.append(b, sizeof v); }
template <class T> bool Get(std::string_view& s, T& v) { if (s.size() < sizeof v) return false; std::memcpy(&v, s.data(), sizeof v); s.remove_prefix(sizeof v); return true; }
// a whole number of any sign in as few bytes as it needs
inline void PutSmall(std::string& s, int64_t v)
{
    uint64_t z = (uint64_t(v) << 1) ^ uint64_t(v >> (std::numeric_limits<int64_t>::digits));
    for (; z >= kMore; z >>= kSeven) s += char(uint8_t(z) | kMore);
    s += char(z);
}
inline bool GetSmall(std::string_view& s, int64_t& v)
{
    uint64_t z = 0;
    for (int at = 0; !s.empty() && at < std::numeric_limits<uint64_t>::digits; at += kSeven) {
        const uint8_t c = uint8_t(s.front()); s.remove_prefix(1);
        z |= uint64_t(c & kLow) << at;
        if (!(c & kMore)) { v = int64_t(z >> 1) ^ -int64_t(z & 1); return true; }
    }
    return false;
}
}  // namespace bytes

inline std::string Message(Kind kind, std::string_view body)
{
    std::string s;
    s.reserve(kHead + body.size());
    bytes::Put(s, kind); bytes::Put(s, uint32_t(body.size())); bytes::Put(s, Fnv1a32(body.data(), body.size()));
    return s.append(body);
}
// the first whole message of the bytes that came so far, taken off them. Torn: what stands there is none (a file that was cut off in the middle, bytes lost)
enum class Took { One, NotYet, Torn };
inline Took Take(std::string_view& from, Kind& kind, std::string_view& body)
{
    std::string_view s = from; uint32_t size = 0, sum = 0;
    if (!bytes::Get(s, kind) || !bytes::Get(s, size) || !bytes::Get(s, sum)) return Took::NotYet;
    if (size > kMostBytes) return Took::Torn;
    if (s.size() < size) return Took::NotYet;
    body = s.substr(0, size);
    if (Fnv1a32(body.data(), body.size()) != sum) return Took::Torn;
    from = s.substr(size);
    return Took::One;
}

// the times as the change of their distance: a film with an even pace costs one byte a picture
inline std::string Pack(const Block& b)
{
    std::string s;
    bytes::Put(s, uint8_t(b.fresh)); bytes::PutSmall(s, int64_t(b.pictures.size()));
    int64_t last = 0, step = 0;
    for (const Picture& p : b.pictures) {
        bytes::PutSmall(s, p.at - last - step);
        step = p.at - last; last = p.at;
        bytes::Put(s, p.score); bytes::Put(s, p.light); bytes::Put(s, p.change);
    }
    return s;
}
inline bool Unpack(std::string_view s, Block& b)
{
    uint8_t fresh = 0; int64_t n = 0;
    if (!bytes::Get(s, fresh) || !bytes::GetSmall(s, n) || n < 0 || size_t(n) > s.size()) return false;
    b.fresh = fresh != 0; b.pictures.assign(size_t(n), {});
    int64_t last = 0, step = 0;
    for (Picture& p : b.pictures) {
        int64_t d = 0;
        if (!bytes::GetSmall(s, d) || !bytes::Get(s, p.score) || !bytes::Get(s, p.light) || !bytes::Get(s, p.change)) return false;
        step += d; last += step; p.at = last;
    }
    return s.empty();
}

// What the program says of itself, for a status line and a log: never a path or a title
enum class State : uint8_t { Opening, Reading, Ahead, Resting, Covered, Refused, Failed };
struct Said { State state = State::Opening; std::string text; };
inline std::string Pack(const Said& s) { return std::string(1, char(s.state)) + s.text; }
inline bool Unpack(std::string_view s, Said& out) { if (s.empty() || uint8_t(s[0]) > uint8_t(State::Failed)) return false; out = { State(s[0]), std::string(s.substr(1)) }; return true; }

// What a player asks for: which film (its path, as UTF-8), and the graphics card the player uses (its LUID; 0: it does not know)
struct Asked { uint64_t card = 0; std::string film; };
inline std::string Pack(const Asked& a) { std::string s; bytes::Put(s, a.card); return s + a.film; }
inline bool Unpack(std::string_view s, Asked& a) { if (!bytes::Get(s, a.card)) return false; a.film = s; return true; }

// The film as the decoder found it. start: the time of its first picture; end: of its last (kForever: not known); picture: how long one stands
struct Film { int64_t start = 0, end = kForever, picture = kSecond; bool operator==(const Film&) const = default; };
inline std::string Pack(const Film& f) { std::string s; bytes::Put(s, f.start); bytes::Put(s, f.end); bytes::Put(s, f.picture); return s; }
inline bool Unpack(std::string_view s, Film& f) { return bytes::Get(s, f.start) && bytes::Get(s, f.end) && bytes::Get(s, f.picture) && s.empty() && f.picture > 0; }

}  // namespace pm::ahead
