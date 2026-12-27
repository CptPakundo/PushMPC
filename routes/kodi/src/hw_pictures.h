// hw_pictures: a hardware decoder whose pictures stay on the graphics device: the engine takes them there, and nobody has their planes (Android: android/ahb_path.h).
// One picture is out at a time, from Receive to Release. A call of the engine's that stands in Fill has the decoder with it: whoever hands Fill over shares the ownership (decoder.cpp).
#pragma once
#include <cstdint>
#include <string>

namespace pmk {

class HwPictures {
public:
    virtual ~HwPictures() = default;
    // one packet (pts in microseconds); false: there is no room for it now, offer it again later
    virtual bool Send(const uint8_t* data, int size, int64_t pts) = 0;
    virtual void SendEnd() = 0;   // drain
    // the next picture, if one is ready, and its time in microseconds; eof: none comes any more
    virtual bool Receive(int64_t& pts, bool& eof) = 0;
    // ... into a free source slot of the engine: the slot, or -1 with the reason. Waits for the graphics card, so the picture can go back right after
    virtual int Fill(void* gpuEngine, std::string& err) = 0;
    virtual void Release() = 0;
    virtual void Flush() = 0;
    virtual int Width() const = 0;
    virtual int Height() const = 0;
    virtual int Bits() const = 0;
};

} // namespace pmk
