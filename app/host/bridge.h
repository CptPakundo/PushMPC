// The companion app's one message bridge (design v4 s1, s2.7): page -> host requests by name, one reply each. Portable and
// pure: the host hands the page's message in, the page gets one JSON text back. A new page adds a row to a table, no code path.
//   request  {"v":1,"name":"settings.read","args":{...}}      reply  {"v":1,"ok":true,"data":...}
//                                                             or     {"v":1,"ok":false,"error":"<word of the list below>"}
// Anything that is not a whole, known request of this version gets an error reply and reaches no handler.
#pragma once
#include <span>
#include <string>
#include <string_view>
#include "../../logic/json.h"

namespace pm { namespace app {

inline constexpr int kBridgeVersion = 1;
// the bridge's own error words; a handler adds its own (settings_requests.h)
inline constexpr const char* kBadMessage = "badMessage";       // not JSON, not one object, no name
inline constexpr const char* kBadVersion = "badVersion";       // a page of another bridge version
inline constexpr const char* kUnknownRequest = "unknownRequest";
inline constexpr const char* kBadArgs = "badArgs";
inline constexpr const char* kHostFailed = "hostFailed";       // the handler threw
inline constexpr std::string_view kRequestList = "requests.list";   // the names of the table: what this system serves

struct Reply { std::string data = "null"; const char* error = nullptr; };   // data = JSON text; error wins
struct Request { const char* name; Reply (*serve)(const JValue& args); };

inline std::string Text(const std::string& s) { return "\"" + JsonEscape(s) + "\""; }

// message = the JSON array of the page's call arguments, as the web view library hands it over
inline Reply Answer(std::span<const Request> table, const std::string& message)
{
    JValue all; std::string err;
    if (!JsonParse(message, all, err) || all.type != JValue::Array || all.a.size() != 1 || all.a[0].type != JValue::Object) return { {}, kBadMessage };
    const JValue &m = all.a[0], *v = m.get("v"), *name = m.get("name"), *args = m.get("args");
    if (!v || v->type != JValue::Number || v->n != kBridgeVersion) return { {}, kBadVersion };
    if (!name || name->type != JValue::String) return { {}, kBadMessage };
    if (name->s == kRequestList) {
        std::string all;
        for (const Request& r : table) all += (all.empty() ? "" : ",") + Text(r.name);
        return { "[" + all + "]" };
    }
    static const JValue none;
    for (const Request& r : table) if (name->s == r.name) {
        try { return r.serve(args ? *args : none); } catch (...) { return { {}, kHostFailed }; }
    }
    return { {}, kUnknownRequest };
}
inline std::string Serve(std::span<const Request> table, const std::string& message)
{
    const Reply r = Answer(table, message);
    const std::string head = "{\"v\":" + std::to_string(kBridgeVersion) + ",\"ok\":";
    return r.error ? head + "false,\"error\":" + Text(r.error) + "}" : head + "true,\"data\":" + r.data + "}";
}

} }  // namespace pm::app
