// iina_film: what PushMPC does with a film in IINA: the engine for a marked graph, its pictures, what goes on when an engine stands, and the functions that stand in for libavfilter's.
// iina_bridge.mm puts them into libmpv's imports and tells what mpv says; nothing here is the Mac's own but Core Video's pixel buffers (tests/e2e/iina_film_test.cpp has stand-ins for them).
#pragma once
#include <atomic>
#include <vector>
extern "C" {
#include <libavfilter/avfilter.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
}

namespace pmiina {

void Log(const char* f, ...)   // iina_bridge.mm: the bridge's log file
#if defined(__GNUC__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;

// ------------------------------------------------------------------------------------------------ FFmpeg through dlsym
// (the plugin links no FFmpeg: it uses the copy IINA loaded)
struct Av {
    unsigned (*avutil_version)() = nullptr;
    unsigned (*avfilter_version)() = nullptr;
    AVFrame* (*frame_alloc)() = nullptr;
    void (*frame_free)(AVFrame**) = nullptr;
    int (*frame_copy_props)(AVFrame*, const AVFrame*) = nullptr;
    int (*frame_get_buffer)(AVFrame*, int) = nullptr;
    void (*frame_move_ref)(AVFrame*, AVFrame*) = nullptr;
    void (*frame_unref)(AVFrame*) = nullptr;
    int (*frame_ref)(AVFrame*, const AVFrame*) = nullptr;
    AVBufferRef* (*buffer_create)(uint8_t*, size_t, void (*)(void*, uint8_t*), void*, int) = nullptr;
    AVBufferRef* (*buffer_ref)(const AVBufferRef*) = nullptr;
    void (*buffer_unref)(AVBufferRef**) = nullptr;
    void (*frame_remove_side_data)(AVFrame*, AVFrameSideDataType) = nullptr;
    AVBufferRef* (*hwframe_ctx_alloc)(AVBufferRef*) = nullptr;
    int (*hwframe_ctx_init)(AVBufferRef*) = nullptr;
    int (*hwdevice_ctx_create)(AVBufferRef**, enum AVHWDeviceType, const char*, AVDictionary*, int) = nullptr;
    int (*hwframe_transfer_data)(AVFrame*, const AVFrame*, int) = nullptr;
    bool Load();   // false: one is not there (the log names it)
};
extern Av g_av;

// what the plug-in's own thread hears from mpv and tells it (calling into mpv from the filter, which runs on mpv's core thread, could deadlock)
extern std::atomic<double> g_displayFps, g_containerFps, g_speed;
extern std::atomic<bool> g_rateReset;     // a new file: the rate and the interlace verdict start over
extern std::atomic<int> g_ilVerdict;      // 0 measuring, 1 progressive, 2 interlaced
extern std::atomic<int> g_contentClass;   // ContentDetect's class of the picture, measured on the frames

// a function of libavfilter's that is ours for a marked graph; original: where the one it stands for goes
struct Hook { const char* name; void** original; void* ours; bool required; };
const std::vector<Hook>& Hooks();

}  // namespace pmiina
