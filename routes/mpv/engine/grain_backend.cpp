// film grain removal in front of an engine that has none of its own (grain_backend.h): when, and on which device
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include "../../../engines/gpu/grain_front.h"
#include "../../../logic/settings/route_tells.h"   // RouteTakes
#include "grain_backend.h"

namespace pme {

Backend* TakeGrainOut(std::unique_ptr<Backend> engine, const pmeng_stream& st, const pm::grain::Wish& wish, pmeng_output& out, std::string& why)
{
    if (engine->TakesGrainOut() || !pm::RouteTakes(pm::RouteId(engine->Route()), pm::settings::kRow_grainRemoval)) return engine.release();
    auto in = std::make_unique<GrainBackend>();
    pm::grain::Wish asked = wish; asked.shownW = int(out.width); asked.shownH = int(out.height);
    const bool another = out.transfer != st.transfer; if (another) asked.back = false;   // the film shown in another kind of light: its codes are not those the grain was measured in
    pmvs::gpu::OpenGrainStage(in->stage, st.width, st.height, LumaOf(st.fmt), asked);
    const std::string line = in->stage.front.line() + (another && wish.back && in->stage.later() ? ", not put back, the picture is shown as HDR" : "");
    Log(line);
    if (wish.on) {   // at the end of what the engine says of itself, which gives way where the two are too long
        const std::string tail = "; " + line; const size_t n = std::min(std::strlen(out.description), sizeof(out.description) - 1 - std::min(tail.size(), sizeof(out.description) - 1));
        std::snprintf(out.description + n, sizeof(out.description) - n, "%s", tail.c_str());
    }
    if (!in->stage.later()) return engine.release();
    if (out.mem != PMENG_MEM_CPU) { why = "grain removal takes frames in host memory"; return nullptr; }   // the filter comes again with them (its copy fallback)
    in->engine = std::move(engine);
    return in.release();
}

} // namespace pme
