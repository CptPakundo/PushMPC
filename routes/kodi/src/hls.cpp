// hls.cpp: a link that is an HLS list. FFmpeg's reader goes through the list; every list and piece it asks for comes through Kodi's own file layer, with the headers the link names. That reader
// does not change the quality while it plays, so one is chosen when the link opens (hls_list.h): by the screen, and by what the line carried when the first pieces came
#include "adapter.h"
#include "../../../base/clock.h"
#include "../../../base/program_end.h"   // StayLoaded
#include <condition_variable>
#include <mutex>
#include <thread>

namespace pmkodi {

namespace {
struct Lines {   // what each server's line carried last, bits a second: of this Kodi's life, for the next link's first choice
    std::mutex lock; std::map<std::string, double> of;
    double Of(const std::string& server) { const std::lock_guard<std::mutex> l(lock); const auto i = of.find(server); return i == of.end() ? 0 : i->second; }
    void Set(const std::string& server, double bits) { const std::lock_guard<std::mutex> l(lock); of[server] = bits; }
};
Lines& Line() { static Lines l; return l; }
std::string Server(const std::string& url) { return url.substr(0, url.find('/', hls::Host(url))); }

// One file of the list, fetched on a thread of its own. Kodi's file layer lets nobody out of a call to a server that is silent, for up to twenty seconds, and a viewer who stops the film waits for no
// server: then the thread is left in there, with the file, and this library stays loaded for it. Whoever reads here only looks into what has come
struct Fetch {
    static constexpr size_t kMost = 8u << 20;   // bytes ahead of the reader
    static_assert(kMost >= hls::kMost);   // a list is read whole before anybody reads on
    static constexpr int kLookMs = 50, kLetGoMs = 300;
    std::mutex lock; std::condition_variable on;
    std::string got, found; size_t at = 0;      // what has come, how much of it was read; where it was found
    int64_t all = 0; double ms = 0;             // what came in which time, the server's answer with it
    bool over = false, bad = false, left = false;
    std::unique_ptr<kodi::vfs::CFile> file = std::make_unique<kodi::vfs::CFile>();

    // link, its headers: in Kodi's form, behind a |. to: where the piece ends in its file, 0: it is the whole of it
    void Run(const std::string& link, const std::string& headers, int64_t from, int64_t to)
    {
        const auto said = [this](auto&& change) { { const std::lock_guard<std::mutex> l(lock); change(); } on.notify_all(); };
        const double start = pm::MonoMs();
        kodi::vfs::CFile& kodis = *file;   // whoever leaves this thread in there lets go of the pointer
        // not through Kodi's read-ahead: that is another thread and some megabytes for each of these small files
        // a part is asked for as one: Kodi's seek would leave a second connection open, at the file's beginning, and the server sends on both (seekable=0: else
        // Kodi puts a range of its own before this one). One that knows no parts gives the whole file, which is right for a part that begins it
        const auto begin = [&] {
            const int64_t at = from + all;
            const std::string part = to > from ? (headers.empty() ? "|" : "&") + std::string("seekable=0&Range=bytes%3D") + std::to_string(at) + "-" + std::to_string(to - 1) : std::string();
            return kodis.OpenFile(link + headers + part, ADDON_READ_TRUNCATED | ADDON_READ_CHUNKED | ADDON_READ_NO_CACHE) && !Left()
                && (at <= 0 || kodis.GetPropertyValue(ADDON_FILE_PROPERTY_RESPONSE_HEADER, "Content-Range").starts_with("bytes " + std::to_string(at) + "-"));
        };
        bool good = begin(); int64_t again = -1;
        const std::string where = good && !Left() ? kodis.GetPropertyValue(ADDON_FILE_PROPERTY_EFFECTIVE_URL, "") : std::string();
        said([&] { bad = !good; over = bad; found = where; });
        std::vector<char> some(1 << 16);
        const auto next = [&] { return to > from ? size_t(std::min<int64_t>(int64_t(some.size()), to - from - all)) : some.size(); };   // all: this thread alone writes it until it is over
        while (good && !Left()) {
            const double asked = pm::MonoMs(); const ssize_t n = kodis.Read(some.data(), next()); const double now = pm::MonoMs();
            // a connection broke within a part: Kodi cannot take that up, since its own range does not go with ours. Once at each place the rest is asked for here
            if (n <= 0 && to > from && again != all && !Left()) { again = all; kodis.Close(); if (begin()) continue; }
            std::unique_lock<std::mutex> l(lock);
            ms += now - (all ? asked : start); good = n > 0; bad = n < 0; over = !good;
            if (good) { got.append(some.data(), size_t(n)); all += n; good = next() > 0; over = !good; }
            on.notify_all();
            on.wait(l, [&] { return left || over || got.size() - at < kMost; });
        }
        if (!Left()) kodis.Close();   // with the last byte, not when the film has come to it: until then a server counts it, and one that knows no parts goes on sending
        said([&] { over = true; });
    }
    bool Left() { const std::lock_guard<std::mutex> l(lock); return left; }
    // bytes there, its end, or the viewer stops
    template <class Enough> void Wait(std::unique_lock<std::mutex>& l, const std::atomic<bool>& stop, Enough&& enough) { while (!stop && !over && !enough()) on.wait_for(l, std::chrono::milliseconds(kLookMs)); }
};
struct Piece {   // while FFmpeg reads it
    InputSys* in; std::shared_ptr<Fetch> from = std::make_shared<Fetch>(); std::thread thread;
    Piece(InputSys* sys, const std::string& link, int64_t at, int64_t to) : in(sys) { thread = std::thread([f = from, link, headers = sys->list.headers, at, to] { f->Run(link, headers, at, to); }); }
    ~Piece()
    {
        std::unique_lock<std::mutex> l(from->lock);
        from->left = true; from->on.notify_all();
        if (from->on.wait_for(l, std::chrono::milliseconds(Fetch::kLetGoMs), [&] { return from->over; })) { l.unlock(); thread.join(); return; }
        pm::StayLoaded("the thread is in this library");
        static_cast<void>(from->file.release());   // Kodi's layer has it
        thread.detach();
        Log(ADDON_LOG_INFO, "a server does not answer: what was asked of it is left to itself");
    }
    // what the line carries, the answer's delay with it, since each piece pays that again. By the largest pieces: a sound's small one is over before the line is full
    void Tell() const
    {
        constexpr double kBitsInMs = 8 * 1000;   // a byte a millisecond, as bits a second
        InList& l = in->list;
        if (from->all <= 0 || from->ms <= 0 || 2 * from->all < l.largest) return;
        l.largest = std::max(l.largest, from->all); l.line = double(from->all) * kBitsInMs / from->ms;
        Line().Set(l.server, l.line);
    }
    static int Read(void* opaque, uint8_t* to, int size)
    {
        Piece& p = *static_cast<Piece*>(opaque); Fetch& f = *p.from;
        std::unique_lock<std::mutex> l(f.lock);
        f.Wait(l, p.in->file.stop, [&] { return f.at < f.got.size(); });
        if (p.in->file.stop) return AVERROR_EXIT;
        if (f.at == f.got.size()) return f.bad ? AVERROR(EIO) : AVERROR_EOF;
        const size_t n = std::min(size_t(size), f.got.size() - f.at);
        std::memcpy(to, f.got.data() + f.at, n); f.at += n;
        if (f.at > Fetch::kMost / 2) { f.got.erase(0, f.at); f.at = 0; }
        p.Tell(); l.unlock(); f.on.notify_all();
        return int(n);
    }
};
std::string Rest(kodi::vfs::CFile& file)
{
    std::string text; char some[16384];
    while (text.size() < hls::kMost) { const ssize_t n = file.Read(some, sizeof(some)); if (n <= 0) break; text.append(some, size_t(n)); }
    return text;
}

int Open(AVFormatContext* fmt, AVIOContext** pb, const char* url, int, AVDictionary** options)
{
    auto* const in = static_cast<InputSys*>(fmt->opaque);
    if (in->file.stop) return AVERROR_EXIT;
    const std::string link = hls::Address(url);   // everything a list names comes by here: qualities, sounds, pieces, and the list itself when it is read again
    if (link.rfind("http://", 0) != 0 && link.rfind("https://", 0) != 0) return AVERROR(EACCES);   // a list from the web names nothing else: no file of this PC, no key of FFmpeg's own
    const auto option = [&](const char* name) { const AVDictionaryEntry* const o = options ? av_dict_get(*options, name, nullptr, 0) : nullptr; return o ? hls::Whole(o->value) : 0; };
    auto p = std::make_unique<Piece>(in, link, option("offset"), option("end_offset"));
    Fetch& f = *p->from; constexpr std::string_view kList = "#EXTM3U";
    { std::unique_lock<std::mutex> l(f.lock);
      f.Wait(l, in->file.stop, [&] { return f.got.size() >= kList.size(); });
      if (in->file.stop) return AVERROR_EXIT;
      if (f.got.empty()) return f.bad ? AVERROR(ENOENT) : AVERROR_EOF;
      if (f.got.starts_with(kList)) {   // a list is read whole, and is no measure of the line
          f.Wait(l, in->file.stop, [&] { return f.got.size() >= hls::kMost; });
          if (in->file.stop) return AVERROR_EXIT;
          in->list.large = in->list.large || f.got.size() >= hls::kMost;
          in->list.locked = in->list.locked || (!in->list.large && hls::Encrypted(f.got));
          if (in->list.large || in->list.locked) return AVERROR(EACCES);
          f.got = hls::InFull(f.got, f.found.empty() ? link : f.found); f.all = 0;
          in->list.large = in->list.large || f.got.empty();
          if (f.got.empty()) return AVERROR(EACCES);
      } }
    constexpr int kBuf = 1 << 16;
    *pb = avio_alloc_context(static_cast<uint8_t*>(av_malloc(kBuf)), kBuf, 0, p.get(), &Piece::Read, nullptr, nullptr);
    if (!*pb) return AVERROR(ENOMEM);
    p.release();
    return 0;
}
int Close(AVFormatContext*, AVIOContext* pb)
{
    if (!pb) return 0;
    delete static_cast<Piece*>(pb->opaque);
    av_freep(&pb->buffer); avio_context_free(&pb);
    return 0;
}
int Text(void* opaque, uint8_t* to, int size)
{
    InList& l = static_cast<InputSys*>(opaque)->list;
    const size_t n = std::min(size_t(size), l.text.size() - l.at);
    if (!n) return AVERROR_EOF;
    std::memcpy(to, l.text.data() + l.at, n); l.at += n;
    return int(n);
}
bool Takes(const std::string& codecs)   // what FFmpeg knows for a picture and this build has no decoder for
{
    const AVCodecTag* const tags[] = { avformat_get_mov_video_tags(), nullptr };
    for (size_t at = 0; at < codecs.size();) {
        const size_t end = std::min(codecs.find(',', at), codecs.size()); std::string one = codecs.substr(at, end - at); one.erase(0, one.find_first_not_of(' ')); at = end + 1;
        if (one.size() < 4) continue;
        const AVCodecID id = av_codec_get_id(tags, MKTAG(one[0], one[1], one[2], one[3]));
        if (id != AV_CODEC_ID_NONE && !avcodec_find_decoder(id)) return false;
    }
    return true;
}
void Take(InputSys* in, size_t n)
{
    InList& l = in->list; const hls::Quality& q = l.best[n];
    l.now = n; l.text = hls::InFull(hls::Alone(l.whole, q), l.url); l.at = 0; l.line = 0; l.largest = 0; l.large = l.text.empty();
    Log(ADDON_LOG_INFO, "the list's quality %zu of %zu, best first: %dx%d, %.2f Mbit/s; screen %dx%d", n + 1, l.best.size(), q.w, q.h, q.bits / 1e6, ScreenW(in), ScreenH(in));
}
} // namespace

bool ListRead(InputSys* in)
{
    InList& l = in->list; const std::string& link = in->file.url;
    const size_t options = link.find('|');
    l = {};
    l.headers = options == link.npos ? "" : link.substr(options);
    l.url = in->file.io.file.GetPropertyValue(ADDON_FILE_PROPERTY_EFFECTIVE_URL, "");   // behind the server's redirects
    if (l.url.empty()) l.url = link.substr(0, options);
    l.server = Server(l.url);
    l.whole = Rest(in->file.io.file);
    in->file.io.file.Close();
    l.is = true;
    l.large = l.whole.size() >= hls::kMost;
    l.locked = !l.large && hls::Encrypted(l.whole);
    if (l.large || l.locked) return false;
    l.best = hls::BestFirst(hls::Qualities(l.whole), ScreenW(in), ScreenH(in), Takes);
    if (l.best.empty()) { l.text = hls::InFull(l.whole, l.url); l.at = 0; l.large = l.text.empty(); }
    else Take(in, hls::Carried(l.best, Line().Of(l.server)));
    return !l.large;
}
bool ListLighter(InputSys* in)
{
    InList& l = in->list;
    if (l.best.empty() || l.line <= 0) return false;
    const size_t n = hls::Carried(l.best, l.line);
    Log(ADDON_LOG_INFO, "the line carries %.2f Mbit/s", l.line / 1e6);
    if (l.best[n].bits >= l.best[l.now].bits) return false;
    Take(in, n);
    return true;
}
AVIOContext* ListInto(InputSys* in, AVFormatContext* fmt, AVDictionary** options)
{
    fmt->opaque = in; fmt->io_open = &Open; fmt->io_close2 = &Close;
    // no connection of FFmpeg's own is there to be kept or doubled, and what a piece is its bytes say, not its name
    for (const char* o : { "http_persistent", "http_multiple", "extension_picky" }) av_dict_set(options, o, "0", 0);
    for (const char* o : { "allowed_extensions", "allowed_segment_extensions" }) av_dict_set(options, o, "ALL", 0);
    constexpr int kBuf = 1 << 14;
    return avio_alloc_context(static_cast<uint8_t*>(av_malloc(kBuf)), kBuf, 0, in, &Text, nullptr, nullptr);
}
double ListBits(const InputSys* in) { return in->list.best.empty() ? 0 : in->list.best[in->list.now].bits; }

} // namespace pmkodi
