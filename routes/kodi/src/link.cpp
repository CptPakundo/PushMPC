// link.cpp: who plays an address: PushMPC, or Kodi's own player, which then takes over without the viewer seeing an error. Kodi asks this add-on for every link from the web (addon.xml), and where
// our Open fails it shows an error and tries nothing else (VideoPlayer.cpp, Prepare). So Open succeeds, and what we don't play goes back in one of two ways:
//   a file (one address, its bytes from front to end): Kodi's own demuxer and decoders read it through this add-on, out of the connection that is open already
//   a list of pieces (and a disc's image, which Kodi opens by its menus): whoever reads it asks for every piece by itself, with the link's own headers, and those Kodi's reader has only where the item is its own. So the add-on's service plays the
//   item again at its place, marked so that no add-on takes it (service.py, Again). The question is a side file with the address' digest, its going away the answer. Nobody answers: as a file
#include "adapter.h"
#include "../../../base/clock.h"
#include "../../../platform/os/side_file.h"
#include <thread>
extern "C" {
#include <libavutil/md5.h>
}

namespace pmkodi {

namespace {
constexpr double kAnswerMs = 2000;   // the service looks twenty times a second while something starts; only where it does not run is this waited for
constexpr double kAgainMs = 10000;   // ... and from its answer to Kodi's start: 0.2 s as measured (Kodi 21.3)
constexpr int kStepMs = 20;
constexpr int kSeekPossible = 0x10;  // Kodi's own word among the ways to seek (IFileTypes.h)

bool FromWeb(const std::string& url) { return url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0; }
bool Has(const std::string& head, const char* what) { return head.find(what) != std::string::npos; }
const char* ListOurs(InputSys* in)   // nullptr: it is
{
    const auto no = [&] { return in->list.large ? "a list longer than PushMPC reads" : in->list.locked ? "an encrypted list" : "a list PushMPC cannot read"; };
    if (!ListRead(in)) return no();
    for (;;) {
        if (!FileDemux(in)) return no();
        if (!ListLighter(in)) return nullptr;
        FileLeave(in);
    }
}
bool Disc(InputSys* in, const std::string& head)   // a disc's image: its first 32 KB are nobody's, and empty; then it says what it is
{
    constexpr size_t kName = 0x8001, kLong = 5;
    if (head.empty() || head.find_first_not_of('\0') != std::string::npos) return false;
    const std::string more = FileHead(in, kName + kLong);
    return more.find("CD001", kName) == kName || more.find("BEA01", kName) == kName;
}
std::string Digest(const std::string& s)
{
    uint8_t sum[16]; char two[3]; std::string hex;
    av_md5_sum(sum, reinterpret_cast<const uint8_t*>(s.data()), s.size());
    for (const uint8_t byte : sum) { std::snprintf(two, sizeof(two), "%02x", byte); hex += two; }
    return hex;
}

bool PlayedAgain(InputSys* in, const std::string& url)
{
    const std::string note = pm::SideFile("again"), sum = Digest(url);   // the address itself stays out of it: tokens stand in it
    if (note.empty() || !pm::SideWrite(note, sum.data(), sum.size())) return false;
    std::error_code e;
    for (const double from = pm::MonoMs(); pm::MonoMs() - from < kAnswerMs;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(kStepMs));
        if (!std::filesystem::exists(note, e) && !e) break;
    }
    if (std::filesystem::remove(note, e) || e) { Log(ADDON_LOG_WARNING, "the add-on's service does not play the link again"); return false; }   // who takes it away has decided
    in->link.who = InLink::Who::kAgain; in->link.since = pm::MonoMs();
    return true;
}
} // namespace

bool LinkOpen(InputSys* in, const std::string& url)
{
    const bool web = FromWeb(url);
    const double from = pm::MonoMs();
    // a server that answers quickly and not to our liking (a certificate) may do so to Kodi's own reader of lists, which is another; one that does not answer at all will not
    if (!FileReach(in, url)) return web && pm::MonoMs() - from < kAnswerMs && PlayedAgain(in, url);
    const std::string head = web ? FileHead(in, 1024) : std::string();
    const bool hls = Has(head, "#EXTM3U");
    const char* const apart = hls ? "an HLS list" : Has(head, "<MPD") ? "a DASH list" : Disc(in, head) ? "a disc" : nullptr;   // Kodi has other readers for these than for a file
    const char* const notOurs = web && !Config(in)[ks::kKodi_enable] ? "PushMPC is off"
                              : web && !Config(in)[ks::kKodi_kodiWeb] ? "links from the web are off in the add-on settings"
                              : hls ? ListOurs(in)
                              : apart ? apart
                              : !FileDemux(in) ? "nothing PushMPC can read" : nullptr;
    const char* const why = notOurs ? notOurs : !FileVideo(in) ? "no moving picture in it" : nullptr;
    if (!why) return true;
    Log(ADDON_LOG_INFO, "Kodi's own player takes it: %s", why);
    FileLeave(in);
    if (apart && PlayedAgain(in, url)) return true;
    in->list = {};
    in->link.who = InLink::Who::kKodi;
    return FileWhole(in);
}
bool LinkOurs(const InputSys* in) { return in->link.who == InLink::Who::kOurs; }
uint32_t LinkCan(const InputSys* in)
{
    if (in->link.who == InLink::Who::kAgain) return INPUTSTREAM_SUPPORTS_IDEMUX;
    if (!LinkOurs(in)) return INPUTSTREAM_SUPPORTS_SEEK | INPUTSTREAM_SUPPORTS_PAUSE;   // no IDEMUX: Kodi takes it apart
    return INPUTSTREAM_SUPPORTS_IDEMUX | INPUTSTREAM_SUPPORTS_ITIME | INPUTSTREAM_SUPPORTS_PAUSE | INPUTSTREAM_SUPPORTS_ICHAPTER | (FileLive(in) ? 0 : INPUTSTREAM_SUPPORTS_SEEK);
}
DEMUX_PACKET* LinkWaits(InputSys* in, kodi::addon::CInstanceInputStream& kodi)
{
    if (pm::MonoMs() - in->link.since > kAgainMs) { Log(ADDON_LOG_WARNING, "Kodi did not play the link again: it ends here"); return nullptr; }
    std::this_thread::sleep_for(std::chrono::milliseconds(kStepMs));
    return kodi.AllocateDemuxPacket(0);   // nothing yet
}
int LinkRead(InputSys* in, uint8_t* to, unsigned size) { return int(in->file.io.file.Read(to, size)); }
int64_t LinkSeek(InputSys* in, int64_t to, int whence)
{
    return whence == kSeekPossible ? int64_t(in->file.io.file.IoControlGetSeekPossible()) : in->file.io.file.Seek(to, whence);
}
int64_t LinkLength(const InputSys* in) { return LinkOurs(in) ? -1 : in->file.io.file.GetLength(); }

} // namespace pmkodi
