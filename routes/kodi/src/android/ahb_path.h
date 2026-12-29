// ahb_path: Android hardware decoding with zero copy into the GPU engine.
//   AMediaCodec (NDK, no Java VM) decodes into an AImageReader's surface; each frame is an AHardwareBuffer, imported
//   into Vulkan with its external format and a YCbCr conversion sampler; a compute pass (ahb2yuv.comp) writes it into
//   the engine's source slot. No CPU copy between the decoder and the engine.
// Fallbacks (in the add-on): FFmpeg's MediaCodec decoders (NDK mode, frames to the CPU), then software decoding.
// Built only for Android with PM_AHB (the shader compiled by glslang at build time).
#pragma once
#if defined(__ANDROID__) && defined(PM_AHB)
#include "../hw_pictures.h"
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>

struct AMediaCodec;
struct AImageReader;
struct AImage;
struct AHardwareBuffer;
struct AVBSFContext;
struct AVCodecParameters;
namespace pmvs::gpu { class Engine; }

namespace pmk {

// imports AHardwareBuffers into the engine's source slots (on the engine's Vulkan device)
class AhbImporter {
public:
    AhbImporter();
    ~AhbImporter();
    // fill a free source slot of the engine from buf; the slot, or -1 with the reason. Waits for the GPU (so the
    // decoder's buffer can go back right after).
    int Fill(pmvs::gpu::Engine& e, AHardwareBuffer* buf, int w, int h, std::string& err);

private:
    struct Impl;
    std::unique_ptr<Impl> m;
};

class AhbDecoder final : public HwPictures {
public:
    ~AhbDecoder() override;
    // codecpar: the demuxer's stream (H.264, HEVC, VP9, AV1); false with the reason when this device cannot
    bool Open(const AVCodecParameters* par, std::string& why);
    bool Send(const uint8_t* data, int size, int64_t pts) override;
    void SendEnd() override;
    bool Receive(int64_t& pts, bool& eof) override;
    int Fill(void* gpuEngine, std::string& err) override;
    void Release() override;
    void Flush() override;
    int Width() const override { return m_w; }
    int Height() const override { return m_h; }
    int Bits() const override { return m_bits; }

private:
    void Pump();
    AMediaCodec* m_codec = nullptr;
    AImageReader* m_reader = nullptr;
    AImage* m_held = nullptr;
    AHardwareBuffer* m_buf = nullptr;   // m_held's
    AhbImporter m_importer;
    AVBSFContext* m_bsf = nullptr;
    int m_w = 0, m_h = 0, m_bits = 8;
    bool m_eosIn = false, m_eosOut = false;
};

} // namespace pmk
#endif
