// logic/components/zip.h: the directory of a zip (a wheel and a nupkg are zips), so that members of one can be loaded without the rest (ranges.h).
// Pure: std only; the numbers are PKWARE's APPNOTE 6.3.10 (4.3.7 local header, 4.3.12 directory entry, 4.3.14 to 4.3.16 the ends, 4.5.3 zip64).
//   Find   where the directory lies, from the archive's last bytes (kTail of them are always enough)
//   List   its members; end = where the next member or the directory starts, so a member with all that belongs to it is the bytes [at, end)
//   Close  the directory that makes a zip of one piece of the archive: these members, plain files whatever the archive says they are
// Unpacking stays the host's: what Close ends is a zip like any other.
#pragma once
#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace pm { namespace zip {
enum : size_t {   // sizes and places
    kEnd = 22, kEndCount = 10, kEndSize = 12, kEndAt = 16, kEndNote = 20, kMostNote = 65535,
    kLocator = 20, kLocatorAt = 8, kEnd64 = 56, kEnd64Size = 40, kEnd64At = 48,
    kEntry = 46, kMadeBy = 4, kEntrySize = 24, kPacked = 20, kNameLen = 28, kExtraLen = 30, kNoteLen = 32, kAttributes = 38, kEntryAt = 42,
    kLocal = 30, kLocalNameLen = 26, kLocalExtraLen = 28,
    kShort = 2, kLong = 4, kHuge = 8, kField = 4   // the widths of numbers; an extra field's own head
};
inline constexpr size_t kTail = kEnd + kMostNote + kLocator + kEnd64;
inline constexpr uint64_t kIn64 = 0xFFFFFFFF;   // the number stands in the zip64 field
inline constexpr std::string_view kEndMark = "PK\5\6", kLocatorMark = "PK\6\7", kEnd64Mark = "PK\6\6", kEntryMark = "PK\1\2", kLocalMark = "PK\3\4";

inline uint64_t Get(std::string_view b, size_t at, size_t width) { uint64_t v = 0; for (size_t i = width; i-- > 0;) v = v << 8 | (at + i < b.size() ? uint8_t(b[at + i]) : 0); return v; }
inline void Put(std::string& b, size_t at, size_t width, uint64_t v) { for (size_t i = 0; i < width; i++, v >>= 8) b[at + i] = char(v & 0xFF); }

struct Place { uint64_t at = 0, size = 0; };
struct Member { std::string name, entry; uint64_t packed = 0, size = 0, at = 0, end = 0; size_t atPlace = kEntryAt, atWidth = kLong; };   // entry: its bytes in the directory; atPlace, atWidth: where they say at

inline bool Find(std::string_view tail, uint64_t from, Place& p) {   // from: where tail starts in the archive
    size_t e = tail.size() < kEnd ? tail.npos : tail.rfind(kEndMark, tail.size() - kEnd);
    while (e != tail.npos && e + kEnd + Get(tail, e + kEndNote, kShort) != tail.size()) e = e ? tail.rfind(kEndMark, e - 1) : tail.npos;   // the mark inside a note
    if (e == tail.npos) return false;
    p = { Get(tail, e + kEndAt, kLong), Get(tail, e + kEndSize, kLong) };
    if (e >= kLocator && tail.substr(e - kLocator, kLocatorMark.size()) == kLocatorMark) {
        const uint64_t at = Get(tail, e - kLocator + kLocatorAt, kHuge);
        if (at < from || at - from > tail.size() - kEnd64 || tail.substr(size_t(at - from), kEnd64Mark.size()) != kEnd64Mark) return false;
        p = { Get(tail, size_t(at - from) + kEnd64At, kHuge), Get(tail, size_t(at - from) + kEnd64Size, kHuge) };
    }
    return p.at + p.size <= from + e && p.at + p.size >= p.at;
}
inline std::vector<Member> List(std::string_view d, uint64_t at) {   // d: the directory's bytes, at: where it lies; none = not readable
    std::vector<Member> r;
    for (size_t i = 0; i < d.size();) {
        const std::string_view h = d.substr(i);
        const size_t name = size_t(Get(h, kNameLen, kShort)), extra = size_t(Get(h, kExtraLen, kShort)), all = kEntry + name + extra + size_t(Get(h, kNoteLen, kShort));
        if (h.substr(0, kEntryMark.size()) != kEntryMark || all > h.size()) return {};
        Member m{ std::string(h.substr(kEntry, name)), std::string(h.substr(0, all)), Get(h, kPacked, kLong), Get(h, kEntrySize, kLong), Get(h, kEntryAt, kLong) };
        for (size_t x = kEntry + name; x + kField <= kEntry + name + extra;) {
            const size_t len = size_t(Get(h, x + kShort, kShort));
            if (Get(h, x, kShort) == 1) {   // zip64: only the numbers that did not fit, in this order
                size_t v = x + kField;
                for (uint64_t* n : { &m.size, &m.packed, &m.at }) if (*n == kIn64) { *n = Get(h, v, kHuge); if (n == &m.at) { m.atPlace = v; m.atWidth = kHuge; } v += kHuge; }
            }
            x += kField + len;
        }
        r.push_back(std::move(m)); i += all;
    }
    std::vector<uint64_t> starts; for (const Member& m : r) starts.push_back(m.at);
    std::sort(starts.begin(), starts.end());
    for (Member& m : r) {
        const auto next = std::upper_bound(starts.begin(), starts.end(), m.at);
        m.end = next == starts.end() ? at : *next;
        if (m.end > at || m.end < m.at || m.end - m.at < kLocal || m.end - m.at - kLocal < m.packed) return {};
    }
    return r;
}
// the member's own header in the piece names the same file: the unpacker may go by either
inline bool Same(std::string_view header, const Member& m) {
    return header.substr(0, kLocalMark.size()) == kLocalMark && Get(header, kLocalNameLen, kShort) == m.name.size() && header.substr(kLocal, m.name.size()) == m.name;
}
inline std::string Close(const std::vector<Member>& members, uint64_t from, uint64_t size) {   // the piece is the archive's bytes [from, from + size); "" = more than a plain zip can say
    std::string d;
    if (size >= kIn64 || members.size() >= kMostNote) return d;
    for (const Member& m : members) {
        std::string e = m.entry;
        Put(e, kMadeBy, kShort, 0); Put(e, kAttributes, kLong, 0);   // no link, no folder
        Put(e, m.atPlace, m.atWidth, m.at - from);
        d += e;
    }
    std::string end(kEnd, '\0'); end.replace(0, kEndMark.size(), kEndMark);
    Put(end, kEndCount - kShort, kShort, members.size()); Put(end, kEndCount, kShort, members.size()); Put(end, kEndSize, kLong, d.size()); Put(end, kEndAt, kLong, size);
    return d + end;
}
} }  // namespace pm::zip
