// pmeng_stand.h: the engine module's stand-in for the Mac's hosts (apple_stand_test, iina_film_test): its calls answer PMENG_STUCK from the one that stands on, as the module's own bound does (bounded_backend.h), and `back` comes when the test says so
#pragma once
#include "../../routes/mpv/include/pmeng.h"
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>

namespace stand {
constexpr int kW = 64, kH = 48; enum Call { kNone, kSubmit, kWrite };
struct Module {
    Call at = kNone; int from = 0, submits = 0, writes = 0, ends = 0, without = 0; bool stuck = false; std::string options, asked, heard; const uint8_t* reads = nullptr; uint8_t* fills = nullptr; int queued = 0, k = 2;   // k: its pictures for one of the film's; heard: what it was told since its open (set), one after the other
    std::function<void(const pmeng_image&, int64_t pts)> sees;
    void (*back)(void*) = nullptr; void* its = nullptr;
    int Answer(Call c, int n) { stuck = stuck || (c == at && n >= from); return stuck ? PMENG_STUCK : PMENG_OK; }
};
inline Module m;
inline const pmeng_api* Api()
{
    static pmeng_api a = [] {
        pmeng_api t{}; t.structSize = sizeof(t); t.now = PMENG_NOW; t.oldest = PMENG_OLDEST; t.version = [] { return "stand"; };
        t.open = [](const pmeng_device*, const pmeng_stream* s, const char* o, pmeng_output* out, char*, uint32_t) -> void* { m.options = o; m.asked += m.options; m.heard += "open\n"; std::snprintf(out->engine, sizeof(out->engine), "apple"); out->mem = PMENG_MEM_CPU; out->fmt = s->fmt; out->width = s->width; out->height = s->height; out->multiplier = uint32_t(m.k); return &m; };
        t.submit = [](void*, const pmeng_image* i, int64_t pts, uint32_t f) { const int r = m.Answer(kSubmit, ++m.submits); if (r) { m.reads = i->data[0]; return r; } m.reads = i->data[0]; if (m.sees) m.sees(*i, pts); m.queued = f & PMENG_SUBMIT_DISCONTINUITY ? 0 : m.k - 1; return r; };
        t.peek = [](void*, pmeng_out_info* o, uint32_t) { if (m.stuck) return PMENG_STUCK; o->subframe = uint32_t(m.k - m.queued); o->multiplier = uint32_t(m.k); return m.queued > 0 ? 1 : 0; };
        t.write = [](void*, const pmeng_image* i) { const int r = m.Answer(kWrite, ++m.writes); if (r) { m.fills = i->data[0]; return r; } for (int y = 0; y < kH; ++y) std::memset(i->data[0] + y * i->linesize[0], 90, kW); --m.queued; return r; };
        t.skip = [](void*) { --m.queued; return 0; }; t.pending = [](void*) { return 0u; }; t.flush = [](void*) { return m.stuck ? PMENG_STUCK : PMENG_OK; }; t.close = [](void*) { ++m.ends; }; t.last_error = [](void*) { return m.stuck ? "it has not come back" : ""; };
        t.stats = [](void*, char* b, uint32_t n) { if (n) *b = 0; return 0; }; t.set = [](void*, const char* o) { m.heard += o; return m.stuck ? int(PMENG_STUCK) : 1; }; t.end = [](void*) { ++m.ends; return m.stuck ? PMENG_STUCK : PMENG_OK; };
        t.without = [](void*, const char*) { ++m.without; return 0; }; t.lent = [](void*, void (*back)(void*), void* its) { m.back = back; m.its = its; };
        return t;
    }();
    return &a;
}
}  // namespace stand
extern "C" const pmeng_api* pmeng_get_api(uint32_t) { return stand::Api(); }   // tests/support/apple_stand.h finds it here
