// logic/json.h - the repo's one JSON reader, writer and escaper (moved verbatim from app/updater/src/common/pm_release.cpp, P1).
// Pure code: no OS, no I/O. Users: the updater/installer (release manifests, GitHub API) and logic/auto/policy.h.
// Lenient by design (duplicate keys and number syntax are the caller's checks); strict callers check those themselves.
#pragma once
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>
#include "number.h"   // a number with a point, in every language

namespace pm {

struct JValue {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<JValue> a;
    std::vector<std::pair<std::string, JValue>> o;
    const JValue* get(const char* key) const;
    std::string str(const char* key, const std::string& def = "") const;
    bool boolean(const char* key, bool def = false) const;
};

inline const JValue* JValue::get(const char* key) const {
    if (type != Object) return nullptr;
    for (auto& kv : o) if (kv.first == key) return &kv.second;
    return nullptr;
}
inline std::string JValue::str(const char* key, const std::string& def) const {
    const JValue* v = get(key);
    if (!v) return def;
    if (v->type == String) return v->s;
    if (v->type == Number) {
        char b[64]; double n = v->n;
        if (n == double((long long)n)) snprintf(b, sizeof(b), "%lld", (long long)n); else snprintf(b, sizeof(b), "%g", n);
        return Pointed(b);
    }
    if (v->type == Bool) return v->b ? "true" : "false";
    return def;
}
inline bool JValue::boolean(const char* key, bool def) const {
    const JValue* v = get(key);
    return v && v->type == Bool ? v->b : def;
}

namespace json_detail {
struct Parser {
    const std::string& t; size_t i = 0; std::string err;
    explicit Parser(const std::string& s) : t(s) {}
    void ws() { while (i < t.size() && (t[i] == ' ' || t[i] == '\t' || t[i] == '\r' || t[i] == '\n')) i++; }
    bool fail(const char* m) { if (err.empty()) err = std::string(m) + " at " + std::to_string(i); return false; }
    bool hex4(unsigned& v) {
        if (i + 4 > t.size()) return false;
        v = 0;
        for (int k = 0; k < 4; k++) {
            char c = t[i++]; v <<= 4;
            if (c >= '0' && c <= '9') v |= unsigned(c - '0'); else if (c >= 'a' && c <= 'f') v |= unsigned(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= unsigned(c - 'A' + 10); else return false;
        }
        return true;
    }
    static void utf8(std::string& o, unsigned cp) {
        if (cp < 0x80) o += char(cp);
        else if (cp < 0x800) { o += char(0xC0 | (cp >> 6)); o += char(0x80 | (cp & 63)); }
        else if (cp < 0x10000) { o += char(0xE0 | (cp >> 12)); o += char(0x80 | ((cp >> 6) & 63)); o += char(0x80 | (cp & 63)); }
        else { o += char(0xF0 | (cp >> 18)); o += char(0x80 | ((cp >> 12) & 63)); o += char(0x80 | ((cp >> 6) & 63)); o += char(0x80 | (cp & 63)); }
    }
    bool string(std::string& out) {
        if (t[i] != '"') return fail("string expected");
        i++;
        while (i < t.size() && t[i] != '"') {
            char c = t[i++];
            if (c != '\\') { out += c; continue; }
            if (i >= t.size()) return fail("bad escape");
            char e = t[i++];
            switch (e) {
            case '"': out += '"'; break; case '\\': out += '\\'; break; case '/': out += '/'; break;
            case 'b': out += '\b'; break; case 'f': out += '\f'; break; case 'n': out += '\n'; break;
            case 'r': out += '\r'; break; case 't': out += '\t'; break;
            case 'u': {
                unsigned cp; if (!hex4(cp)) return fail("bad \\u");
                if (cp >= 0xD800 && cp < 0xDC00 && i + 6 <= t.size() && t[i] == '\\' && t[i + 1] == 'u') {
                    i += 2; unsigned lo; if (!hex4(lo)) return fail("bad surrogate");
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                }
                utf8(out, cp); break;
            }
            default: return fail("bad escape");
            }
        }
        if (i >= t.size()) return fail("unterminated string");
        i++;
        return true;
    }
    bool value(JValue& v, int depth) {
        if (depth > 64) return fail("too deep");
        ws();
        if (i >= t.size()) return fail("value expected");
        char c = t[i];
        if (c == '{') {
            v.type = JValue::Object; i++; ws();
            if (i < t.size() && t[i] == '}') { i++; return true; }
            for (;;) {
                ws(); std::string k; if (!string(k)) return false;
                ws(); if (i >= t.size() || t[i] != ':') return fail("':' expected"); i++;
                JValue child; if (!value(child, depth + 1)) return false;
                v.o.emplace_back(std::move(k), std::move(child));
                ws(); if (i < t.size() && t[i] == ',') { i++; continue; }
                if (i < t.size() && t[i] == '}') { i++; return true; }
                return fail("',' or '}' expected");
            }
        }
        if (c == '[') {
            v.type = JValue::Array; i++; ws();
            if (i < t.size() && t[i] == ']') { i++; return true; }
            for (;;) {
                JValue child; if (!value(child, depth + 1)) return false;
                v.a.push_back(std::move(child));
                ws(); if (i < t.size() && t[i] == ',') { i++; continue; }
                if (i < t.size() && t[i] == ']') { i++; return true; }
                return fail("',' or ']' expected");
            }
        }
        if (c == '"') { v.type = JValue::String; return string(v.s); }
        if (!t.compare(i, 4, "true")) { v.type = JValue::Bool; v.b = true; i += 4; return true; }
        if (!t.compare(i, 5, "false")) { v.type = JValue::Bool; v.b = false; i += 5; return true; }
        if (!t.compare(i, 4, "null")) { v.type = JValue::Null; i += 4; return true; }
        size_t s = i;
        while (i < t.size() && (strchr("+-.eE", t[i]) || (t[i] >= '0' && t[i] <= '9'))) i++;
        if (s == i) return fail("unexpected character");
        v.type = JValue::Number; v.n = ReadNumber(std::string_view(t).substr(s, i - s));
        return true;
    }
};
}

inline bool JsonParse(const std::string& text0, JValue& out, std::string& err) {
    std::string text = text0;
    if (text.size() >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB) text = text.substr(3);
    json_detail::Parser p(text);
    out = JValue();
    if (!p.value(out, 0)) { err = p.err; return false; }
    p.ws();
    if (p.i != text.size()) { err = "trailing data"; return false; }
    return true;
}
inline std::string JsonEscape(const std::string& s) {
    std::string o;
    for (char c : s) {
        switch (c) {
        case '"': o += "\\\""; break; case '\\': o += "\\\\"; break; case '\n': o += "\\n"; break;
        case '\r': o += "\\r"; break; case '\t': o += "\\t"; break;
        default: if ((unsigned char)c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); o += b; } else o += c;
        }
    }
    return o;
}
// a value as JSON text (what a reader does not know is written back with it): a number keeps its value
inline std::string JsonText(const JValue& v) {
    const auto list = [](const auto& items, char open, char close, const auto& one) {
        std::string t(1, open);
        for (const auto& x : items) t += (t.size() > 1 ? ", " : "") + one(x);
        return t + close;
    };
    switch (v.type) {
    case JValue::Bool: return v.b ? "true" : "false";
    case JValue::Number: {
        constexpr double kExact = 9007199254740992.0;   // 2^53: a double holds every whole number up to it
        char b[40];
        if (v.n == double(static_cast<long long>(std::clamp(v.n, -kExact, kExact)))) snprintf(b, sizeof(b), "%lld", static_cast<long long>(v.n)); else snprintf(b, sizeof(b), "%.17g", v.n);
        return Pointed(b);
    }
    case JValue::String: return "\"" + JsonEscape(v.s) + "\"";
    case JValue::Array: return list(v.a, '[', ']', [](const JValue& x) { return JsonText(x); });
    case JValue::Object: return list(v.o, '{', '}', [](const auto& m) { return "\"" + JsonEscape(m.first) + "\": " + JsonText(m.second); });
    default: return "null";
    }
}

}  // namespace pm
