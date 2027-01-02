// hls_list.h: the text of an HLS list (RFC 8216): is it one we play, which of its qualities, and its addresses in full. No Kodi and no FFmpeg in it
#pragma once
#include <algorithm>
#include <charconv>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace pmkodi::hls {

constexpr size_t kMost = 8u << 20;   // bytes of a list, as it comes and with its addresses in full: a day of pieces has less. From there on it is none for us

inline std::vector<std::string_view> Lines(std::string_view text)
{
    std::vector<std::string_view> out;
    while (!text.empty()) {
        const size_t end = std::min(text.find('\n'), text.size());
        std::string_view line = text.substr(0, end);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.remove_suffix(1);
        if (!line.empty()) out.push_back(line);
        text.remove_prefix(std::min(end + 1, text.size()));
    }
    return out;
}
// where a tag's attribute stands in its line (empty: nowhere)
inline std::string_view Attribute(std::string_view line, std::string_view name)
{
    for (size_t at = line.find(':'); at < line.size();) {
        const size_t is = line.find('=', ++at);
        if (is == line.npos) break;
        std::string_view key = line.substr(at, is - at);
        while (!key.empty() && key.front() == ' ') key.remove_prefix(1);
        const bool quoted = is + 1 < line.size() && line[is + 1] == '"';
        const size_t from = is + 1 + quoted, to = std::min(line.find(quoted ? '"' : ',', from), line.size());
        if (key == name) return line.substr(from, to - from);
        at = line.find(',', to);
    }
    return {};
}
inline int64_t Whole(std::string_view digits) { int64_t n = 0; std::from_chars(digits.data(), digits.data() + digits.size(), n); return n; }   // 0: none
inline bool Tag(std::string_view line, std::string_view tag) { return line.substr(0, tag.size()) == tag; }

inline size_t Host(std::string_view address) { constexpr std::string_view kBefore = "://"; const size_t at = address.find(kBefore); return at == address.npos ? 0 : at + kBefore.size(); }   // where it begins
inline std::string Absolute(std::string_view base, std::string_view ref)
{
    if (ref.find("://") < ref.find_first_of("/?#")) return std::string(ref);
    base = base.substr(0, base.find_first_of("?#"));
    const size_t host = Host(base), path = std::min(base.find('/', host), base.size());
    if (ref.substr(0, 2) == "//") return std::string(base.substr(0, host - 2)) + std::string(ref);
    if (ref.empty() || ref[0] == '?') return std::string(base) + std::string(ref);
    if (ref[0] == '/') return std::string(base.substr(0, path)) + std::string(ref);
    std::string_view folder = path < base.size() ? base.substr(0, base.rfind('/')) : base;
    for (;;) {
        if (ref.substr(0, 2) == "./") ref.remove_prefix(2);
        else if (constexpr std::string_view kUp = "../"; ref.substr(0, kUp.size()) == kUp) { ref.remove_prefix(kUp.size()); if (folder.size() > path) folder = folder.substr(0, folder.rfind('/')); }
        else return std::string(folder) + '/' + std::string(ref);
    }
}
// an address that a list names, or that a server sent us on to, as Kodi's file layer may have it: behind a | that reads options for the request there, any header and even a body to post (Kodi's URL.cpp and
// CurlFile.cpp), and those are the link's own to bring
inline std::string Address(std::string_view named)
{
    constexpr char kHex[] = "0123456789ABCDEF"; constexpr unsigned char kDelete = 0x7f;
    std::string out;
    for (const unsigned char c : named) if (c == '|' || c <= ' ' || c == kDelete) ((out += '%') += kHex[c / 16]) += kHex[c % 16]; else out += char(c);
    return out;
}
// every address in full: behind a redirect the list's own one is another than the one that was asked. Nothing: it would be longer than kMost
inline std::string InFull(std::string_view text, std::string_view base)
{
    std::string out;
    for (const std::string_view line : Lines(text)) {
        const std::string_view uri = line[0] == '#' ? Attribute(line, "URI") : line;
        if (uri.empty()) out += line;
        else out.append(line.data(), uri.data()) += Absolute(base, uri), out.append(uri.data() + uri.size(), line.data() + line.size());
        out += '\n';
        if (out.size() >= kMost) return {};
    }
    return out;
}
inline bool Encrypted(std::string_view text)
{
    for (const std::string_view line : Lines(text)) if ((Tag(line, "#EXT-X-KEY:") || Tag(line, "#EXT-X-SESSION-KEY:")) && Attribute(line, "METHOD") != "NONE") return true;
    return false;
}

struct Quality {
    std::string lines;       // its tag and its address
    double bits = 0;         // a second, the peak the list names
    int w = 0, h = 0;
    std::string codecs, groups[3];   // the sound, the subtitles and the other views it belongs with
};
inline std::vector<Quality> Qualities(std::string_view text)
{
    std::vector<Quality> out; std::string_view tag;
    for (const std::string_view line : Lines(text)) {
        if (Tag(line, "#EXT-X-STREAM-INF:")) { tag = line; continue; }
        if (line[0] == '#' || tag.empty()) continue;
        Quality q; q.lines = std::string(tag) + '\n' + std::string(line) + '\n'; q.bits = double(Whole(Attribute(tag, "BANDWIDTH"))); q.codecs = Attribute(tag, "CODECS");
        const std::string_view size = Attribute(tag, "RESOLUTION"); q.w = int(Whole(size)); if (const size_t x = size.find('x'); x != size.npos) q.h = int(Whole(size.substr(x + 1)));
        int i = 0; for (const char* g : { "AUDIO", "SUBTITLES", "VIDEO" }) q.groups[i++] = Attribute(tag, g);
        out.push_back(std::move(q)); tag = {};
    }
    return out;
}
// Best first: the smallest picture that fills the screen (none does, or no screen is known: the largest), then the smaller ones; of one size the highest rate first. A larger one is never taken:
// nobody sees more of it. takes: can this add-on play what its codecs name; where it can play none, all stay
template <class Takes> std::vector<Quality> BestFirst(std::vector<Quality> all, int screenW, int screenH, Takes&& takes)
{
    const auto keep = [&](auto&& good) { if (std::any_of(all.begin(), all.end(), good)) std::erase_if(all, [&](const Quality& q) { return !good(q); }); };
    const auto area = [](const Quality& q) { return int64_t(q.w) * q.h; };
    keep([](const Quality& q) { return q.h > 0; });   // without a size: sound alone
    keep([&](const Quality& q) { return takes(q.codecs); });
    int64_t most = -1;
    for (const Quality& q : all) if (screenW > 0 && (q.w >= screenW || q.h >= screenH) && (most < 0 || area(q) < most)) most = area(q);
    if (most >= 0) std::erase_if(all, [&](const Quality& q) { return area(q) > most; });
    std::stable_sort(all.begin(), all.end(), [&](const Quality& a, const Quality& b) { return area(a) != area(b) ? area(a) > area(b) : a.bits > b.bits; });
    return all;
}
// the first the line carries (bits a second, 0: not known yet); it carries none: the lightest. The rate a list names is its heaviest piece's, so that is no margin of ours
inline size_t Carried(const std::vector<Quality>& best, double line)
{
    size_t least = 0;
    for (size_t i = 0; i < best.size(); ++i) { if (line <= 0 || best[i].bits <= line) return i; if (best[i].bits < best[least].bits) least = i; }
    return least;
}
// the list with this one quality, and of the sounds and subtitles beside it those it belongs with
inline std::string Alone(std::string_view text, const Quality& q)
{
    std::string out = "#EXTM3U\n";
    for (const std::string_view line : Lines(text))
        if (Tag(line, "#EXT-X-MEDIA:") ? std::find(std::begin(q.groups), std::end(q.groups), Attribute(line, "GROUP-ID")) != std::end(q.groups) : Tag(line, "#EXT-X-VERSION") || Tag(line, "#EXT-X-INDEPENDENT")) (out += line) += '\n';
    return out + q.lines;
}

} // namespace pmkodi::hls
