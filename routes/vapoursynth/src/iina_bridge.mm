// pushmpc-iina: PushMPC frame generation and super resolution INSIDE IINA, without modifying IINA.app
// An mpv C plugin (IINA 1.5.1's libmpv 0.42 has C plugins on, and IINA's
// entitlements disable library validation), loaded by the PushMPC IINA plugin with `load-script`. It patches libmpv's
// imports (GOT slots) of a handful of PUBLIC libavfilter functions, so mpv's own lavfi bridge (filters/f_lavfi.c)
// talks to us for one marked graph:
//   vf=@pushmpc:lavfi=[null@pushmpc]      (a no-op graph; "@pushmpc" in the graph string marks it)
//   avfilter_graph_parse2         remembers marked graphs; avfilter_graph_alloc_filter / _create_filter map filter
//                                 contexts (mpv's buffersrc / buffersink) to their graph; avfilter_graph_free forgets
//   av_buffersrc_add_frame        marked: the frame goes to our engine instead (NULL = EOF)
//   av_buffersrc_get_nb_failed_requests   marked: "wants input" while our output queue is empty
//   av_buffersink_get_frame_flags marked: our real and generated frames, in order; EAGAIN / EOF
//   av_buffersink_get_frame_rate  marked: the source rate x k
// Every other graph, and a marked one whose engine cannot run, passes straight through to libavfilter.
// Engines, best first (the same order as Plex for Mac): the apple backend on CVPixelBuffers (VideoToolbox-decoded
// frames, zero copy: AV_PIX_FMT_VIDEOTOOLBOX in and out, our own AVHWFramesContext when super resolution changes the
// size); else PushMPC's engine module (libpushmpc_engine.dylib: apple on software frames, then portable-vulkan on
// MoltenVK, then portable-cpu; VideoToolbox frames are downloaded for it) from the Mac engine bundle pushmpc-setup
// unpacks (~/.local/share/pushmpc/plex-mac, or PUSHMPC_ENGINE); else the built-in portable engine (CPU) for software
// yuv420p / yuv420p10. The log names the engine that ran ("engine: <name>").
// The film itself, engines and hooks, is iina_film.cpp; here is what is the Mac's: the log's file, libmpv's import slots, the mpv plug-in.
// ABI exposure: only public FFmpeg API (function names, AVFrame / AVHWFramesContext layout per major version); the
// majors are checked against the headers this was built with before anything is patched. arm64e (pointer
// authentication on GOT slots) is detected and refused.
#import <Foundation/Foundation.h>
#include "../../../base/env.h"   // the one environment reader
#include "iina_film.h"
#include <dlfcn.h>
#include <unistd.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach/mach.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>
#include <mpv/client.h>

using namespace pmiina;

// ------------------------------------------------------------------------------------------------ log
namespace { FILE* g_log = nullptr; }
void pmiina::Log(const char* f, ...)
{
    static std::mutex lk;
    std::lock_guard<std::mutex> g(lk);
    if (!g_log) {
        const char* home = pm_env("HOME");
        std::string dir = std::string(home ? home : "/tmp") + "/Library/Logs/PushMPC";
        [[NSFileManager defaultManager] createDirectoryAtPath:[NSString stringWithUTF8String:dir.c_str()] withIntermediateDirectories:YES attributes:nil error:nil];
        g_log = fopen((dir + "/iina-bridge.log").c_str(), "a");
        if (!g_log) g_log = stderr;
    }
    va_list ap; va_start(ap, f);
    fprintf(g_log, "pushmpc-iina: "); vfprintf(g_log, f, ap); fprintf(g_log, "\n"); fflush(g_log);
    va_end(ap);
}
namespace {

mpv_handle* g_mpv = nullptr;

// ------------------------------------------------------------------------------------------------ GOT patching
// libmpv's import slots (__got / __la_symbol_ptr in __DATA_CONST / __DATA) that hold target; returns the count
int PatchImage(const mach_header_64* mh, void* target, void* repl)
{
    int n = 0;
    const uint8_t* p = reinterpret_cast<const uint8_t*>(mh) + sizeof(mach_header_64);
    intptr_t slide = 0;
    for (uint32_t i = 0; i < _dyld_image_count(); ++i) if (_dyld_get_image_header(i) == reinterpret_cast<const mach_header*>(mh)) slide = _dyld_get_image_vmaddr_slide(i);
    for (uint32_t c = 0; c < mh->ncmds; ++c) {
        const auto* lc = reinterpret_cast<const load_command*>(p);
        if (lc->cmd == LC_SEGMENT_64) {
            const auto* seg = reinterpret_cast<const segment_command_64*>(lc);
            if (!strcmp(seg->segname, "__DATA_CONST") || !strcmp(seg->segname, "__DATA") || !strcmp(seg->segname, "__AUTH_CONST")) {
                const auto* sec = reinterpret_cast<const section_64*>(seg + 1);
                for (uint32_t s = 0; s < seg->nsects; ++s, ++sec) {
                    if (strcmp(sec->sectname, "__got") && strcmp(sec->sectname, "__la_symbol_ptr")) continue;
                    void** slots = reinterpret_cast<void**>(sec->addr + uint64_t(slide));
                    const size_t count = size_t(sec->size / sizeof(void*));
                    for (size_t k = 0; k < count; ++k) {
                        if (slots[k] != target) continue;
                        vm_address_t page = vm_address_t(&slots[k]) & ~vm_address_t(vm_page_size - 1);
                        // the page's current protection, restored afterwards (it is not always read-only: a __DATA
                        // page, or one the Objective-C runtime still writes to, must stay writable)
                        vm_address_t ra = page; vm_size_t rs = 0;
                        vm_region_basic_info_data_64_t info{};
                        mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
                        mach_port_t obj = MACH_PORT_NULL;
                        vm_prot_t orig = VM_PROT_READ;
                        if (vm_region_64(mach_task_self(), &ra, &rs, VM_REGION_BASIC_INFO_64, reinterpret_cast<vm_region_info_t>(&info), &cnt, &obj) == KERN_SUCCESS) orig = info.protection;
                        if (!(orig & VM_PROT_WRITE)) {
                            if (vm_protect(mach_task_self(), page, vm_page_size, false, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY) != KERN_SUCCESS) { Log("vm_protect failed"); continue; }
                        }
                        slots[k] = repl;
                        if (!(orig & VM_PROT_WRITE)) vm_protect(mach_task_self(), page, vm_page_size, false, orig);
                        ++n;
                    }
                }
            }
        }
        p += lc->cmdsize;
    }
    return n;
}

bool InstallHooks(std::string& why)
{
#if defined(__arm64e__)
    why = "arm64e build: pointer-authenticated imports are not patched";
    return false;
#endif
    if (!g_av.Load()) { why = "FFmpeg symbols missing"; return false; }
    if ((g_av.avutil_version() >> 16) != LIBAVUTIL_VERSION_MAJOR || (g_av.avfilter_version() >> 16) != LIBAVFILTER_VERSION_MAJOR) {
        why = "FFmpeg major versions differ from this build (libavutil " + std::to_string(g_av.avutil_version() >> 16) + " vs " + std::to_string(LIBAVUTIL_VERSION_MAJOR) +
              ", libavfilter " + std::to_string(g_av.avfilter_version() >> 16) + " vs " + std::to_string(LIBAVFILTER_VERSION_MAJOR) + ")";
        return false;
    }
    const mach_header_64* mpv = nullptr;
    {   // the image that defines the client API: a PushMPC libmpv stand-in (pushmpc-apps-mac.sh) re-exports the app's
        // original libmpv, and that original is the one whose imports go to libavfilter
        Dl_info di{};
        void* s = dlsym(RTLD_DEFAULT, "mpv_create");
        if (s && dladdr(s, &di) && di.dli_fbase && di.dli_fbase != _dyld_get_image_header(0)) {
            mpv = static_cast<const mach_header_64*>(di.dli_fbase);
            Log("libmpv: %s", di.dli_fname ? di.dli_fname : "?");
        }
    }
    for (uint32_t i = 0; !mpv && i < _dyld_image_count(); ++i) {
        const char* n = _dyld_get_image_name(i);
        if (n && strstr(n, "libmpv")) { mpv = reinterpret_cast<const mach_header_64*>(_dyld_get_image_header(i)); Log("libmpv: %s", n); break; }
    }
    if (!mpv) {
        // mpv linked statically into the executable (the mpv CLI): patch the main image instead
        mpv = reinterpret_cast<const mach_header_64*>(_dyld_get_image_header(0));
        Log("no libmpv image: patching the main executable %s", _dyld_get_image_name(0));
    }
    if (mpv->cputype == CPU_TYPE_ARM64 && (mpv->cpusubtype & ~CPU_SUBTYPE_MASK) == CPU_SUBTYPE_ARM64E) { why = "libmpv is arm64e"; return false; }
    const std::vector<Hook>& hooks = Hooks();
    for (const Hook& h : hooks) {
        *h.original = dlsym(RTLD_DEFAULT, h.name);
        if (!*h.original) { why = std::string("symbol ") + h.name + " not found"; return false; }
    }
    // all or nothing: count first
    for (const Hook& h : hooks) {
        const int n = PatchImage(mpv, *h.original, h.ours);
        Log("%s: %d import slot(s) patched", h.name, n);
        if (!n && h.required) { why = std::string("no import slot for ") + h.name + " in libmpv"; return false; }
    }
    return true;
}

} // namespace
// ------------------------------------------------------------------------------------------------ the mpv C plugin
extern "C" __attribute__((visibility("default"))) int mpv_open_cplugin(mpv_handle* handle)
{
    // This build serves one FFmpeg major (its structures). In a player with another libavutil major, the build made for
    // that major, pushmpc-iina-av<major>.so next to this file, runs instead (IINA's plugin and older Homebrew setups load
    // pushmpc-iina.so by name); without one, this build stays "not active" and says why.
    if (g_av.Load() && (g_av.avutil_version() >> 16) != LIBAVUTIL_VERSION_MAJOR) {
        Dl_info self{};
        if (dladdr(reinterpret_cast<void*>(&mpv_open_cplugin), &self) && self.dli_fname) {
            std::string sib = self.dli_fname;
            sib = sib.substr(0, sib.rfind('/') + 1) + "pushmpc-iina-av" + std::to_string(g_av.avutil_version() >> 16) + ".so";
            if (sib != self.dli_fname && access(sib.c_str(), R_OK) == 0) {
                if (void* h = dlopen(sib.c_str(), RTLD_NOW | RTLD_LOCAL)) {
                    using OpenFn = int (*)(mpv_handle*);
                    if (auto open = reinterpret_cast<OpenFn>(dlsym(h, "mpv_open_cplugin"))) {
                        Log("libavutil %u here, this build is for %d: %s runs instead", g_av.avutil_version() >> 16, LIBAVUTIL_VERSION_MAJOR, sib.c_str());
                        return open(handle);
                    }
                } else {
                    Log("%s could not be loaded: %s", sib.c_str(), dlerror());
                }
            }
        }
    }
    g_mpv = handle;
    static std::once_flag once;
    static bool ok = false;
    static std::string why;
    std::call_once(once, [] { ok = InstallHooks(why); });
    Log("%s (client %s)", ok ? "hooks installed: vf=@pushmpc:lavfi=[null@pushmpc] now runs PushMPC" : ("not active: " + why).c_str(), mpv_client_name(handle));
    if (ok) mpv_set_property_string(handle, "user-data/pushmpc/bridge", "active");
    else mpv_set_property_string(handle, "user-data/pushmpc/bridge", ("off: " + why).c_str());
    mpv_observe_property(handle, 1, "display-fps", MPV_FORMAT_DOUBLE);
    mpv_observe_property(handle, 2, "container-fps", MPV_FORMAT_DOUBLE);
    mpv_observe_property(handle, 3, "speed", MPV_FORMAT_DOUBLE);
    while (true) {
        mpv_event* e = mpv_wait_event(handle, 0.5);
        {   // ContentDetect's class for the IINA plugin's Auto content mode (main.js reads user-data/pushmpc/content)
            static int published = -1;
            const int cls = g_contentClass.load();
            if (cls != published) { published = cls; mpv_set_property_string(handle, "user-data/pushmpc/content", cls == 1 ? "anime" : cls == 0 ? "measuring" : "live"); }
        }
        if (e->event_id == MPV_EVENT_NONE) continue;
        if (e->event_id == MPV_EVENT_SHUTDOWN) break;
        if (e->event_id == MPV_EVENT_START_FILE) g_rateReset.store(true);   // a new file: its rate is measured afresh
        if (e->event_id == MPV_EVENT_PROPERTY_CHANGE) {
            auto* pr = static_cast<mpv_event_property*>(e->data);
            const double v = pr->format == MPV_FORMAT_DOUBLE && pr->data ? *static_cast<double*>(pr->data) : 0.0;
            (e->reply_userdata == 1 ? g_displayFps : e->reply_userdata == 2 ? g_containerFps : g_speed).store(v);
        }
    }
    g_mpv = nullptr;
    return 0;
}
