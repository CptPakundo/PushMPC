// stored_c.h: the C seam onto this system's store. A route id no route has reads the store without a route (Enable has no route
// default: the same value).
#include "stored_c.h"
#include <cstring>
#include "system_store.h"

extern "C" int pm_store_enabled(const char* route)
{
    int r = 0;
    while (r < pm::kRouteCount && std::strcmp(pm::kRoutes[r].id, route ? route : "") != 0) ++r;
    return pm::store::Enabled(pm::RouteId(r)) ? 1 : 0;
}
