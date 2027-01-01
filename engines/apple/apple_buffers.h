// apple_buffers.h: new CVPixelBuffers of the kind a decoder gave (its size and format, on an IOSurface, its colours), out of a pool: for a host that changes the decoder's picture in front of
// the engine, since the decoder still reads its own (film grain removal in IINA, routes/vapoursynth/src/iina_film.cpp).
#pragma once
#include <memory>
#include <string>

namespace pmvs::apple {

class BuffersLike {
public:
    BuffersLike();
    ~BuffersLike();
    void* Of(void* pixelBuffer, std::string& err);   // retained, and nothing of the picture in it yet; null: err
private:
    struct Impl; std::unique_ptr<Impl> m;
};

}  // namespace pmvs::apple
