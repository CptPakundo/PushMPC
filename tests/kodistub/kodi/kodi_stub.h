// Stub Kodi dev-kit headers for the local syntax-only compile of the Kodi add-on (scripts/check-kodi.cmd, cl /Zs), and for the test that runs its sources
// without Kodi (tests/e2e/kodi_path_test.cpp).
// Written from the add-on's own use, NOT from Kodi: it proves the add-on's code against itself and the real ffmpeg / project
// headers, never the add-on against Kodi's real API (signatures of overrides, setters' argument types: cloud only).
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#if defined(_WIN32)
using ssize_t = std::intptr_t;   // as Kodi's own headers on Windows
#endif
#define S_(n) template <class... A> void n(A&&...) {}
enum ADDON_STATUS { ADDON_STATUS_OK, ADDON_STATUS_LOST_CONNECTION, ADDON_STATUS_NEED_RESTART, ADDON_STATUS_NEED_SETTINGS, ADDON_STATUS_UNKNOWN, ADDON_STATUS_PERMANENT_FAILURE, ADDON_STATUS_NOT_IMPLEMENTED };
enum ADDON_LOG { ADDON_LOG_DEBUG, ADDON_LOG_INFO, ADDON_LOG_WARNING, ADDON_LOG_ERROR, ADDON_LOG_FATAL };
enum { ADDON_READ_TRUNCATED = 1, ADDON_READ_CHUNKED = 2, ADDON_READ_CACHED = 4, ADDON_READ_NO_CACHE = 8, ADDON_READ_BITRATE = 16, ADDON_READ_MULTI_STREAM = 32, ADDON_READ_AUDIO_VIDEO = 64, ADDON_READ_AFTER_WRITE = 128, ADDON_READ_REOPEN = 256 };
enum { ADDON_FILE_PROPERTY_RESPONSE_HEADER = 1, ADDON_FILE_PROPERTY_EFFECTIVE_URL = 5 };
using KODI_ADDON_INSTANCE_HDL = void*;
using KODI_HANDLE = void*;
#define ADDON_INSTANCE_INPUTSTREAM 4
#define ADDON_INSTANCE_VIDEOCODEC 7
enum STREAM_CRYPTO_KEY_SYSTEM { STREAM_CRYPTO_KEY_SYSTEM_NONE = 0, STREAM_CRYPTO_KEY_SYSTEM_CLEARKEY = 4 };   // Kodi 21
#define STREAM_NOPTS_VALUE 0xFFF0000000000000
#define DVD_NOPTS_VALUE 0xFFF0000000000000
#define DVD_TIME_BASE 1000000
#define STREAM_TIME_BASE 1000000

struct DEMUX_PACKET { uint8_t* pData = nullptr; int iSize = 0; int iStreamId = 0; int64_t demuxerId = 0; int iGroupId = 0; void* pSideData = nullptr; int iSideDataElems = 0; double pts = 0, dts = 0, duration = 0; int recoveryPoint = 0; void* cryptoInfo = nullptr; };
#define DEMUX_SPECIALID_STREAMCHANGE -11

enum INPUTSTREAM_TYPE { INPUTSTREAM_TYPE_NONE, INPUTSTREAM_TYPE_VIDEO, INPUTSTREAM_TYPE_AUDIO, INPUTSTREAM_TYPE_SUBTITLE, INPUTSTREAM_TYPE_TELETEXT, INPUTSTREAM_TYPE_RDS, INPUTSTREAM_TYPE_ID3 };
enum INPUTSTREAM_CODEC_FEATURES { INPUTSTREAM_FEATURE_NONE = 0, INPUTSTREAM_FEATURE_DECODE = 1 };
enum INPUTSTREAM_FLAGS { INPUTSTREAM_FLAG_NONE = 0, INPUTSTREAM_FLAG_DEFAULT = 1, INPUTSTREAM_FLAG_DUB = 2, INPUTSTREAM_FLAG_ORIGINAL = 4, INPUTSTREAM_FLAG_COMMENT = 8, INPUTSTREAM_FLAG_LYRICS = 16, INPUTSTREAM_FLAG_KARAOKE = 32, INPUTSTREAM_FLAG_FORCED = 64, INPUTSTREAM_FLAG_HEARING_IMPAIRED = 128, INPUTSTREAM_FLAG_VISUAL_IMPAIRED = 256 };
enum INPUTSTREAM_CAPABILITIES_MASK { INPUTSTREAM_SUPPORTS_IDEMUX = 1, INPUTSTREAM_SUPPORTS_IPOSTIME = 2, INPUTSTREAM_SUPPORTS_IDISPLAYTIME = 4, INPUTSTREAM_SUPPORTS_SEEK = 8, INPUTSTREAM_SUPPORTS_PAUSE = 16, INPUTSTREAM_SUPPORTS_ITIME = 32, INPUTSTREAM_SUPPORTS_ICHAPTER = 64 };
enum STREAMCODEC_PROFILE { CodecProfileUnknown = 0, CodecProfileNotNeeded, DTSCodecProfile, DTSCodecProfileES, DTSCodecProfile9624, DTSCodecProfileHDHRA, DTSCodecProfileHDMA, DTSCodecProfileHDExpress, AACCodecProfileMAIN, AACCodecProfileLOW, AACCodecProfileHE, AACCodecProfileHEV2 };
enum INPUTSTREAM_COLORSPACE { INPUTSTREAM_COLORSPACE_UNSPECIFIED = 2 };
enum INPUTSTREAM_COLORPRIMARIES { INPUTSTREAM_COLORPRIMARY_UNSPECIFIED = 2 };
enum INPUTSTREAM_COLORRANGE { INPUTSTREAM_COLORRANGE_UNKNOWN = 0 };
enum INPUTSTREAM_COLORTRC { INPUTSTREAM_COLORTRC_UNSPECIFIED = 2 };
enum VIDEOCODEC_RETVAL { VC_NONE = 0, VC_ERROR, VC_BUFFER, VC_PICTURE, VC_EOF };
enum VIDEOCODEC_FORMAT { VIDEOCODEC_FORMAT_UNKNOWN = 0, VIDEOCODEC_FORMAT_YV12, VIDEOCODEC_FORMAT_I420, VIDEOCODEC_FORMAT_NV12, VIDEOCODEC_FORMAT_YUV420P10, VIDEOCODEC_FORMAT_P010 };
enum VIDEOCODEC_PLANE { VIDEOCODEC_PICTURE_Y_PLANE, VIDEOCODEC_PICTURE_U_PLANE, VIDEOCODEC_PICTURE_V_PLANE, VIDEOCODEC_PICTURE_MAXPLANES = 3 };
enum VIDEOCODEC_PICTURE_FLAGS { VIDEOCODEC_PICTURE_FLAG_NONE = 0, VIDEOCODEC_PICTURE_FLAG_DROP = 1, VIDEOCODEC_PICTURE_FLAG_DRAIN = 2 };
enum VIDEOCODEC_PLATFORM_BUFFER { VIDEOCODEC_PLATFORM_BUFFER_NONE = 0, VIDEOCODEC_PLATFORM_BUFFER_DRM_PRIME = 1 };
enum VIDEOCODEC_HDR_TYPE { VIDEOCODEC_HDR_TYPE_NONE = 0, VIDEOCODEC_HDR_TYPE_HDR10 };   // Kodi 22
struct VIDEOCODEC_PICTURE { VIDEOCODEC_FORMAT videoFormat{}; uint32_t flags = 0; uint32_t width = 0, height = 0; uint8_t* decodedData = nullptr; size_t decodedDataSize = 0; uint32_t planeOffsets[VIDEOCODEC_PICTURE_MAXPLANES]{}; uint32_t stride[VIDEOCODEC_PICTURE_MAXPLANES]{}; int64_t pts = 0; KODI_HANDLE videoBufferHandle = nullptr;
#if PM_KODI22
    VIDEOCODEC_HDR_TYPE hdrType{};
#endif
};

struct kodi_version_t { std::string compile_name; int major = 22, minor = 0; std::string revision, tag, tag_revision; };

namespace kodi {
inline void KodiVersion(kodi_version_t&) {}
inline std::function<void(ADDON_LOG, const std::string&)>& LogTo() { static std::function<void(ADDON_LOG, const std::string&)> to; return to; }   // the test's own reader of it (none: nobody reads it)
template <class... A> void Log(ADDON_LOG level, const char* f, A&&... a) { if (!LogTo()) return; char line[4096]; std::snprintf(line, sizeof(line), f, a...); LogTo()(level, line); }
namespace addon {
inline int GetSettingInt(const std::string&, int d = 0) { return d; }
inline bool GetSettingBoolean(const std::string&, bool d = false) { return d; }
inline bool CheckSettingBoolean(const std::string&, bool&) { return true; }
class IInstanceInfo { public: bool IsType(int) const { return true; } };
class IAddonInstance { public: virtual ~IAddonInstance() = default; };
class CAddonBase { public: virtual ~CAddonBase() = default; virtual ADDON_STATUS Create() { return ADDON_STATUS_OK; }
    virtual ADDON_STATUS CreateInstance(const IInstanceInfo&, KODI_ADDON_INSTANCE_HDL&) { return ADDON_STATUS_NOT_IMPLEMENTED; } };
class InputstreamCapabilities { public: S_(SetMask) };
class InputstreamProperty { public: std::string GetURL() const { return {}; } };
class InputstreamMasteringMetadata { public: S_(SetPrimaryR_ChromaticityX) S_(SetPrimaryR_ChromaticityY) S_(SetPrimaryG_ChromaticityX) S_(SetPrimaryG_ChromaticityY) S_(SetPrimaryB_ChromaticityX) S_(SetPrimaryB_ChromaticityY) S_(SetWhitePoint_ChromaticityX) S_(SetWhitePoint_ChromaticityY) S_(SetLuminanceMax) S_(SetLuminanceMin) };
class InputstreamContentlightMetadata { public: S_(SetMaxCll) S_(SetMaxFall) };
class StreamCryptoSession { public: S_(SetFlags) S_(SetKeySystem) S_(SetSessionId) };
class InputstreamInfo { public: S_(SetAspect) S_(SetBitRate) S_(SetBitsPerSample) S_(SetBlockAlign) S_(SetChannels) S_(SetCodecFourCC) S_(SetCodecInternalName) S_(SetCodecName) S_(SetCodecProfile) S_(SetColorPrimaries) S_(SetColorRange) S_(SetColorSpace) S_(SetColorTransferCharacteristic) S_(SetContentLightMetadata) S_(SetCryptoSession) S_(SetExtraData) S_(SetFeatures) S_(SetFlags) S_(SetFpsRate) S_(SetFpsScale) S_(SetHeight) S_(SetLanguage) S_(SetMasteringMetadata) S_(SetName) S_(SetPhysicalIndex) S_(SetSampleRate) S_(SetStreamType) S_(SetWidth) };
class InputstreamTimes { public: S_(SetPtsBegin) S_(SetPtsEnd) S_(SetPtsStart) S_(SetStartTime) };
class VideoCodecInitdata { public: int GetCodecType() const { return 0; } };
class CInstanceInputStream : public IAddonInstance {
public:
    explicit CInstanceInputStream(const IInstanceInfo&) {}
    virtual ADDON_STATUS CreateInstance(const IInstanceInfo&, KODI_ADDON_INSTANCE_HDL&) { return ADDON_STATUS_NOT_IMPLEMENTED; }
    virtual void GetCapabilities(InputstreamCapabilities&) = 0;
    virtual bool Open(const InputstreamProperty&) = 0;
    virtual void Close() = 0;
    virtual bool IsRealTimeStream() { return false; }
    virtual bool GetStreamIds(std::vector<unsigned int>&) { return false; }
    virtual bool GetStream(int, InputstreamInfo&) { return false; }
    virtual void EnableStream(int, bool) {}
    virtual bool OpenStream(int) { return false; }
    virtual void DemuxReset() {}
    virtual void DemuxAbort() {}
    virtual void DemuxFlush() {}
    virtual void DemuxSetSpeed(int) {}
    virtual DEMUX_PACKET* DemuxRead() { return nullptr; }
    virtual bool DemuxSeekTime(double, bool, double&) { return false; }
    virtual bool GetTimes(InputstreamTimes&) { return false; }
    virtual int GetTotalTime() { return -1; }
    virtual int ReadStream(uint8_t*, unsigned int) { return -1; }
    virtual int64_t SeekStream(int64_t, int = SEEK_SET) { return -1; }
    virtual int64_t LengthStream() { return -1; }
    virtual int GetChapterCount() { return 0; }
    virtual int GetChapter() { return -1; }
    virtual const char* GetChapterName(int) { return nullptr; }
    virtual int64_t GetChapterPos(int) { return 0; }
    virtual bool SeekChapter(int) { return false; }
    virtual void SetVideoResolution(unsigned int, unsigned int) {}
    virtual void SetVideoResolution(unsigned int, unsigned int, unsigned int, unsigned int) {}
    DEMUX_PACKET* AllocateDemuxPacket(int n) { auto* const p = new DEMUX_PACKET; p->iSize = n; if (n > 0) p->pData = new uint8_t[size_t(n) + 64](); return p; }   // 64: what a decoder may read behind it
    DEMUX_PACKET* AllocateEncryptedDemuxPacket(int, unsigned int) { return nullptr; }
    void FreeDemuxPacket(DEMUX_PACKET* p) { if (p) delete[] p->pData; delete p; }
};
class CInstanceVideoCodec : public IAddonInstance {
public:
    explicit CInstanceVideoCodec(const IInstanceInfo&) {}
    virtual bool Open(const VideoCodecInitdata&) { return false; }
    virtual bool Reconfigure(const VideoCodecInitdata&) { return false; }
    virtual bool AddData(const DEMUX_PACKET&) { return false; }
    virtual VIDEOCODEC_RETVAL GetPicture(VIDEOCODEC_PICTURE&) { return VC_ERROR; }
    virtual const char* GetName() { return nullptr; }
    virtual void Reset() {}
    static inline bool (*give)(VIDEOCODEC_PICTURE&) = nullptr;   // a test's frame buffers
    bool GetFrameBuffer(VIDEOCODEC_PICTURE& p) { return give && give(p); }
    void ReleaseFrameBuffer(KODI_HANDLE) {}
};
}  // namespace addon
namespace vfs {
// A file of this PC, and the same behind http://<its path>, as Kodi's own file layer gives both; nothing is written. opens, steps: how often one was opened, and how often it was read on from another place.
// live: http has no length and steps back only over what was read already, which Kodi's cache still has
class CFile {
public:
    static inline int opens = 0, steps = 0; static inline bool live = false;
    bool OpenFile(const std::string& url, unsigned int = 0) { const bool net = url.rfind("http://", 0) == 0; Close(); m_f.open(net ? url.substr(7) : url, std::ios::binary); m_live = net && live; m_most = 0; opens += m_f.is_open(); return m_f.is_open(); }
    void Close() { if (m_f.is_open()) m_f.close(); m_f.clear(); }
    ssize_t Read(void* to, size_t n) { m_f.clear(); m_f.read(static_cast<char*>(to), std::streamsize(n)); const ssize_t got = ssize_t(m_f.gcount()); m_f.clear(); m_most = std::max(m_most, int64_t(m_f.tellg())); return got; }
    bool OpenFileForWrite(const std::string&, bool = false) { return false; } ssize_t Write(const void*, size_t) { return 0; }
    int64_t Seek(int64_t by, int whence = 0) { if (!m_f.is_open()) return -1; m_f.clear(); const int64_t at = int64_t(m_f.tellg()), to = whence == 0 ? by : whence == 1 ? at + by : Size() + by; if (to == at) return at; if (m_live && to > m_most) return -1; ++steps; m_f.seekg(to); return to; }
    std::string GetPropertyValue(int, const std::string&) const { return {}; }
    bool IoControlGetSeekPossible() const { return !m_live; }
    int64_t GetLength() const { return m_live ? 0 : Size(); }
private:
    int64_t Size() const { if (!m_f.is_open()) return 0; m_f.clear(); const auto at = m_f.tellg(); m_f.seekg(0, std::ios::end); const int64_t n = int64_t(m_f.tellg()); m_f.seekg(at); return n; }
    mutable std::ifstream m_f; bool m_live = false; int64_t m_most = 0;
};
inline std::string TranslateSpecialProtocol(const std::string& s) { return s; }
inline bool CreateDirectory(const std::string&) { return true; }
}  // namespace vfs
namespace gui {
inline int GetVideoResolution() { return 0; }
inline void* GetHWContext() { return nullptr; }
}  // namespace gui
}  // namespace kodi
#define ADDONCREATOR(T) T* pm_stub_creator() { return new T; }
