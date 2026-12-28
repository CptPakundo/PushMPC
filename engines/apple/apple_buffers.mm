// see apple_buffers.h
#include "apple_buffers.h"
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>

namespace pmvs::apple {

struct BuffersLike::Impl {
    CVPixelBufferPoolRef pool = nullptr; size_t w = 0, h = 0; OSType format = 0;
    ~Impl() { CVPixelBufferPoolRelease(pool); }
};
BuffersLike::BuffersLike() : m(std::make_unique<Impl>()) {}
BuffersLike::~BuffersLike() = default;

void* BuffersLike::Of(void* pixelBuffer, std::string& err)
{
    @autoreleasepool {
        CVPixelBufferRef from = static_cast<CVPixelBufferRef>(pixelBuffer), made = nullptr;
        const size_t w = CVPixelBufferGetWidth(from), h = CVPixelBufferGetHeight(from); const OSType format = CVPixelBufferGetPixelFormatType(from);
        if (!m->pool || w != m->w || h != m->h || format != m->format) {
            CVPixelBufferPoolRelease(m->pool); m->pool = nullptr;
            NSDictionary* const kind = @{ (__bridge NSString*)kCVPixelBufferPixelFormatTypeKey : @(format), (__bridge NSString*)kCVPixelBufferWidthKey : @(w), (__bridge NSString*)kCVPixelBufferHeightKey : @(h),
                                          (__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey : @{}, (__bridge NSString*)kCVPixelBufferMetalCompatibilityKey : @YES };
            if (const CVReturn r = CVPixelBufferPoolCreate(kCFAllocatorDefault, nullptr, (__bridge CFDictionaryRef)kind, &m->pool); r != kCVReturnSuccess) { m->pool = nullptr; err = "no pool of pixel buffers (" + std::to_string(r) + ")"; return nullptr; }
            m->w = w; m->h = h; m->format = format;
        }
        if (const CVReturn r = CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, m->pool, &made); r != kCVReturnSuccess) { err = "no pixel buffer (" + std::to_string(r) + ")"; return nullptr; }
        CVBufferPropagateAttachments(from, made);   // its colours
        return made;
    }
}

}  // namespace pmvs::apple
