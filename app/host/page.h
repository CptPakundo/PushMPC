// One page of app/ui as one self-contained text: its own style sheets and scripts put in place of their links, each under
// this start's one-time mark, so the page's content rule lets nothing else run. Nothing is fetched, no port is opened.
#pragma once
#include <random>
#include <string>
#include <string_view>
#include "page_files.h"

namespace pm { namespace app {

inline std::string_view PageText(std::string_view name) { for (const PageFile& f : kPageFiles) if (name == f.name) return f.text; return {}; }
inline std::string OneTimeMark()
{
    constexpr int kWords = 4;   // 128 bits
    std::random_device rd; std::string s;
    for (int i = 0; i < kWords; ++i) s += std::to_string(rd());
    return s;
}
// empty when a linked file is not compiled in (the build's contents and the page disagree)
inline std::string BuildPage(std::string_view name)
{
    const std::string mark = OneTimeMark(), allow = "'nonce-" + mark + "'";
    std::string t(PageText(name));
    constexpr std::string_view self = "'self'";
    for (size_t at = 0; (at = t.find(self, at)) != t.npos; at += allow.size()) t.replace(at, self.size(), allow);
    struct Link { std::string_view open, close, tag; };
    for (const Link& l : { Link{ "<link rel=\"stylesheet\" href=\"", "\">", "style" }, Link{ "<script src=\"", "\"></script>", "script" } })
        for (size_t at = 0; (at = t.find(l.open, at)) != t.npos;) {
            const size_t n = at + l.open.size(), end = t.find(l.close, n);
            const std::string_view file = end == t.npos ? std::string_view{} : PageText(t.substr(n, end - n));
            if (file.empty()) return {};
            const std::string tag(l.tag), put = "<" + tag + " nonce=\"" + mark + "\">" + std::string(file) + "</" + tag + ">";
            t.replace(at, end + l.close.size() - at, put);
            at += put.size();
        }
    return t;
}

} }  // namespace pm::app
