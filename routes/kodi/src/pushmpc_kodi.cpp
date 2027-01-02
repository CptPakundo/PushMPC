// inputstream.pushmpc: PushMPC frame generation inside Kodi's own VideoPlayer (Kodi 21 Omega, 22 Piers).
//
// How Kodi lets an add-on do this (Kodi source, xbmc/cores/VideoPlayer, 21.3-Omega and 22 Piers):
//   - CDVDFactoryInputStream asks every enabled inputstream add-on CInputStreamAddon::Supports(); with no ListItem
//     property it matches addon.xml's @protocols (every link from the web) and @extension (files of this PC and its network).
//   - A stream reported with INPUTSTREAM_FEATURE_DECODE gets externalInterfaces, and CDVDFactoryCodec::CreateVideoCodec
//     then creates CAddonVideoCodec on *this* add-on (IAddonInstance::CreateInstance on our inputstream instance).
//   - VideoPlayerVideo polls GetPicture until VC_BUFFER, so one packet may yield several pictures; each carries its own
//     pts, and RenderManager picks pictures by pts at the display rate.
// Audio and subtitle streams are reported without DECODE, so Kodi decodes, renders and passes them through as usual.
//
// This file: what Kodi calls. The work is in the files beside it, one subject each (adapter.h).
#include "adapter.h"
#include "../../../base/clock.h"

namespace pmkodi {
namespace {
constexpr double kLongEndMs = 200;   // the film's end: whoever pressed stop waits for it; one that takes longer is named in the log

// ------------------------------------------------------------------------------------------------------- the decoder
class CPushVideoCodec : public kodi::addon::CInstanceVideoCodec
{
public:
    CPushVideoCodec(const kodi::addon::IInstanceInfo& instance, InputSys* in) : CInstanceVideoCodec(instance)
    {
        m_sys.kodi = this; m_sys.in = in;
    }
    ~CPushVideoCodec() override { Log(ADDON_LOG_DEBUG, "decoder closing"); Teardown(); Log(ADDON_LOG_DEBUG, "decoder closed"); }

    bool Open(const kodi::addon::VideoCodecInitdata&) override
    {
        CodecSys* const sys = &m_sys;
        const AVStream* st = FileVideo(sys->in);
        if (!st) return false;
        // probes (thumbnails, stream details) never open the stream and get Kodi's own decoder; should one still ask us
        if (!Playback(sys->in)) { Log(ADDON_LOG_INFO, "a probe asked for the add-on's decoder: declined"); return false; }
        if (HdrToldNew(sys->in)) return false;
        PlanAgain(sys->in);
        EngineOpen(sys);
        if (!DecoderOpen(sys, st->codecpar)) return false;
        HdrPlays(sys);
        Log(ADDON_LOG_INFO, "decoder %s%s, x%d, output %dx%d", DecoderName(sys).c_str(), HwDecoding(sys) ? " (hardware)" : "",
            PaceK(sys), PlanOutW(sys->in), PlanOutH(sys->in));
        if (PcOn(sys)) Log(ADDON_LOG_INFO, "pushcore route: %s", HwDecoding(sys) ? "decoder frames straight into pushcore (D3D11, no copy)" : "software decoding, frames uploaded to pushcore");
        return true;
    }
    bool Reconfigure(const kodi::addon::VideoCodecInitdata&) override { HdrRecoloured(&m_sys); return true; }
    bool AddData(const DEMUX_PACKET& packet) override { return DecoderSend(&m_sys, packet); }
    VIDEOCODEC_RETVAL GetPicture(VIDEOCODEC_PICTURE& picture) override { return DecoderPicture(&m_sys, picture); }
    const char* GetName() override { return "pushmpc"; }
    void Reset() override { Log(ADDON_LOG_DEBUG, "decoder reset"); Flush(&m_sys); }

private:
    void Teardown()
    {
        HeldClose(&m_sys);
        HdrOver(&m_sys);
        if (const unsigned long long n = InPlaceCount(&m_sys)) Log(ADDON_LOG_INFO, "zero copy: %llu pictures written in place", n);
        struct Step { const char* what; void (*close)(CodecSys*); };
        constexpr Step kSteps[] = { { "Kodi's frame buffers", ReleaseImports }, { "the decoder's hardware pictures", DecoderCloseGpu },
#if defined(_WIN32)
                                    { "pushcore", PcClose },
#endif
                                    { "the engine, with what the film measured", IoClose }, { "the planes", PicsClose }, { "the decoder", DecoderClose } };
        const double from = pm::MonoMs(); double at = from; std::string took;
        for (const Step& s : kSteps) { s.close(&m_sys); const double now = pm::MonoMs(); took += (took.empty() ? "" : ", ") + std::string(s.what) + " " + std::to_string(int(now - at)); at = now; }
        if (at - from > kLongEndMs) Log(ADDON_LOG_WARNING, "the film's end took %d ms: %s", int(at - from), took.c_str());
    }
    CodecSys m_sys;
};

// -------------------------------------------------------------------------------------------------- the input stream
class CPushInputStream : public kodi::addon::CInstanceInputStream
{
public:
    explicit CPushInputStream(const kodi::addon::IInstanceInfo& instance) : CInstanceInputStream(instance) {}
    ~CPushInputStream() override { Close(); }

    ADDON_STATUS CreateInstance(const kodi::addon::IInstanceInfo& instance, KODI_ADDON_INSTANCE_HDL& hdl) override
    {
        if (!instance.IsType(ADDON_INSTANCE_VIDEOCODEC)) return ADDON_STATUS_NOT_IMPLEMENTED;
        hdl = new CPushVideoCodec(instance, &m_sys);
        return ADDON_STATUS_OK;
    }
    void GetCapabilities(kodi::addon::InputstreamCapabilities& caps) override
    {
        caps.SetMask(LinkCan(&m_sys));   // asked behind Open
    }
    bool Open(const kodi::addon::InputstreamProperty& props) override
    {
        OptionsRead(&m_sys);
        const std::string url = props.GetURL();
        Log(ADDON_LOG_INFO, "%s, Kodi API %s: opening %s", PM_ADDON_VERSION, PM_KODI22 ? "22" : "21", AddressName(url).c_str());
        if (!LinkOpen(&m_sys, url)) return false;
        if (!LinkOurs(&m_sys)) return true;
        FileFonts(&m_sys);
        PlanDecide(&m_sys);
        return true;
    }
    void Close() override { FileClose(&m_sys); }
    bool IsRealTimeStream() override { return FileLive(&m_sys); }

    bool GetStreamIds(std::vector<unsigned int>& ids) override { ids = FileIds(&m_sys); return !ids.empty(); }
    bool GetStream(int streamid, kodi::addon::InputstreamInfo& info) override { return StreamInfo(&m_sys, streamid, info); }
    void EnableStream(int streamid, bool enable) override { FileEnable(&m_sys, streamid, enable); }
    // VideoPlayer opens the streams it plays; Kodi's thumbnail and stream-detail probes never do: engine and benchmark
    // only here
    bool OpenStream(int streamid) override
    {
        FileEnable(&m_sys, streamid, true);
        if (FileIsVideo(&m_sys, streamid)) PlanPrepare(&m_sys);
        return true;
    }

    void DemuxReset() override {}
    void DemuxAbort() override { m_sys.file.stop = true; }   // from another thread: the film is being closed
    void DemuxFlush() override { FileFlush(&m_sys); }
    void DemuxSetSpeed(int speed) override { PlanSpeed(&m_sys, speed); }
    DEMUX_PACKET* DemuxRead() override { return LinkOurs(&m_sys) ? FileRead(&m_sys, *this) : LinkWaits(&m_sys, *this); }
    bool DemuxSeekTime(double timeMs, bool backwards, double& startpts) override { return FileSeek(&m_sys, timeMs, backwards, startpts); }

    // the bytes of what Kodi's own demuxer takes apart
    int ReadStream(uint8_t* to, unsigned int size) override { return LinkRead(&m_sys, to, size); }
    int64_t SeekStream(int64_t to, int whence) override { return LinkSeek(&m_sys, to, whence); }
    int64_t LengthStream() override { return LinkLength(&m_sys); }

    bool GetTimes(kodi::addon::InputstreamTimes& times) override
    {
        const int64_t us = FileDuration(&m_sys);
        if (us < 0) return false;
        times.SetStartTime(0);
        times.SetPtsStart(0);
        times.SetPtsBegin(0);
        times.SetPtsEnd(double(us));
        return true;
    }
    int GetTotalTime() override { const int64_t us = FileDuration(&m_sys); return us > 0 ? int(us / 1000) : -1; }

    // chapters are 1-based in Kodi's API; positions in milliseconds
    int GetChapterCount() override { return FileChapters(&m_sys); }
    int GetChapter() override { return -1; }   // VideoPlayer computes the current chapter from the play position
    const char* GetChapterName(int ch) override { return FileChapterName(&m_sys, ch); }
    int64_t GetChapterPos(int ch) override { return FileChapterMs(&m_sys, ch); }
    bool SeekChapter(int ch) override
    {
        if (!FileHasChapter(&m_sys, ch)) return false;
        double start = 0;
        return FileSeek(&m_sys, double(FileChapterMs(&m_sys, ch)), true, start);   // a real variable: no null-reference case here
    }

    // Kodi tells the add-on the screen size before Open (CInputStreamAddon::DetectScreenResolution)
    void SetVideoResolution(unsigned int width, unsigned int height) override { PlanScreen(&m_sys, int(width), int(height)); }
    void SetVideoResolution(unsigned int width, unsigned int height, unsigned int, unsigned int) override { PlanScreen(&m_sys, int(width), int(height)); }

private:
    InputSys m_sys;
};

// -------------------------------------------------------------------------------------------------------- the add-on
class CPushAddon : public kodi::addon::CAddonBase
{
public:
    // Kodi loads an add-on's settings at the first read, without a lock, and opens a file it has not played before on two
    // threads at once (the player and its stream-detail probe): two first reads in Open() collided, and one thread died or
    // got default values, so a switched-off add-on processed the video. Create() runs under Kodi's instance lock, before
    // any instance exists: after this read every later one finds the settings loaded.
    ADDON_STATUS Create() override
    {
#ifndef _WIN32
        pm::SideNamed() = kodi::vfs::TranslateSpecialProtocol("special://temp/");   // where the status text's files lie; service.py asks Kodi for the same
#endif
        const Settings s = Settings::Read();
        Log(ADDON_LOG_INFO, "settings loaded: %s", !s.readable ? "Kodi could not read them" : s[ks::kKodi_enable] ? "on" : "off");
        return ADDON_STATUS_OK;
    }
    ADDON_STATUS CreateInstance(const kodi::addon::IInstanceInfo& instance, KODI_ADDON_INSTANCE_HDL& hdl) override
    {
        if (instance.IsType(ADDON_INSTANCE_INPUTSTREAM)) {
            hdl = new CPushInputStream(instance);
            return ADDON_STATUS_OK;
        }
        return ADDON_STATUS_NOT_IMPLEMENTED;
    }
};

} // namespace
} // namespace pmkodi

ADDONCREATOR(pmkodi::CPushAddon)
