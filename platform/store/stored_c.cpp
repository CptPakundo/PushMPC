// stored_c.h: the C seam onto this system's store. A route id no route has reads the store without a route (Enable has no route
// default: the same value).
#include "stored_c.h"
#include <cstring>
#include "settings_watch.h"

static pm::RouteId RouteOf(const char* route)
{
    int r = 0;
    while (r < pm::kRouteCount && std::strcmp(pm::kRoutes[r].id, route ? route : "") != 0) ++r;
    return pm::RouteId(r);
}
extern "C" int pm_store_enabled(const char* route) { return pm::store::Enabled(RouteOf(route)) ? 1 : 0; }
extern "C" void pm_store_tell(const char* route, void (*log)(void* ctx, const char* line), void* ctx)
{
    if (const pm::RouteId r = RouteOf(route); r != pm::kRouteCount) pm::store::TellRoute(r, [&](const std::string& line) { log(ctx, line.c_str()); });
}
struct pm_store_watch { pm::StoredWatch watch; };
extern "C" pm_store_watch* pm_store_watch_open(const char* route) { return new pm_store_watch{ pm::StoredWatch(RouteOf(route)) }; }
extern "C" int pm_store_watch_changed(pm_store_watch* w) { return w && w->watch.Changed() ? 1 : 0; }
const pm::Settings& pm_store_watch_last(const pm_store_watch* w) { return w->watch.Last(); }
extern "C" void pm_store_watch_close(pm_store_watch* w) { delete w; }
