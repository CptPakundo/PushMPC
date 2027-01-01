// platform/gpu/shader_kept.h: a Direct3D shader compiled from its text once in a process. The same text comes again whenever a player's output is made anew (another film, a setting), and
// compiling is the slow part of that, on the thread that shows the film. What is kept is the byte code: it belongs to no device
#pragma once
#include <windows.h>
#include <d3dcommon.h>
#include <algorithm>
#include <iterator>
#include <list>
#include <mutex>
#include <string>
#include <utility>

namespace pm {

class ShadersKept {
public:
    enum class Text { Fixed, Made };   // Fixed: a text of this build's own, which has few of them: it stays. Made: a film or a setting may bring another one each time; the newest are kept
    // name: what the byte code depends on, whole: the text, its macros, its profile. make(code): compiles it. A failure is not kept. code: the caller's own reference
    template <class Make> static HRESULT Get(std::string name, Text kind, ID3DBlob** code, Make&& make)
    {
        ShadersKept* const all = &All();
        { const std::lock_guard<std::mutex> lk(all->m_lock); if (ID3DBlob* const b = all->Find(name)) { *code = b; return S_OK; }
          if (!all->m_failing.empty() && name.find(all->m_failing) != std::string::npos) { ++all->m_failed; return E_FAIL; } }
        const HRESULT hr = make(code);   // outside the lock: another text is compiled meanwhile
        if (FAILED(hr) || !*code) return hr;
        const std::lock_guard<std::mutex> lk(all->m_lock); all->Keep(std::move(name), kind, *code);
        return hr;
    }
    static bool Has(const std::string& name) { ShadersKept& k = All(); const std::lock_guard<std::mutex> lk(k.m_lock); ID3DBlob* const b = k.Find(name); if (b) b->Release(); return b != nullptr; }
    // for a test: from here on the texts with this in their name cannot be compiled ("": all can); how many tries that ended since the last call
    static int Fail(std::string what) { ShadersKept& k = All(); const std::lock_guard<std::mutex> lk(k.m_lock); k.m_failing = std::move(what); return std::exchange(k.m_failed, 0); }
    static void Forget() { ShadersKept& k = All(); const std::lock_guard<std::mutex> lk(k.m_lock); for (auto& x : k.m_all) x.code->Release(); k.m_all.clear(); }   // for a test: a process that has compiled nothing
private:
    static ShadersKept& All() { static ShadersKept* const all = new ShadersKept(); return *all; }   // never destroyed: an output may close after the statics
    struct One { std::string name; Text kind; ID3DBlob* code; };
    static constexpr int kMost = 48;   // an output has about ten; one whose curve carries its numbers in the text makes new ones with each film
    ID3DBlob* Find(const std::string& name)
    {
        for (auto i = m_all.begin(); i != m_all.end(); ++i) if (i->name == name) { m_all.splice(m_all.begin(), m_all, i); i->code->AddRef(); return i->code; }
        return nullptr;
    }
    void Keep(std::string name, Text kind, ID3DBlob* code)
    {
        if (ID3DBlob* const there = Find(name)) { there->Release(); return; }   // another thread was first
        code->AddRef(); m_all.push_front({ std::move(name), kind, code });
        const auto made = [](const One& x) { return x.kind == Text::Made; };
        if (std::count_if(m_all.begin(), m_all.end(), made) <= kMost) return;
        const auto oldest = std::prev(std::find_if(m_all.rbegin(), m_all.rend(), made).base());   // the one not asked for the longest
        oldest->code->Release(); m_all.erase(oldest);
    }
    std::mutex m_lock; std::list<One> m_all;   // the newest first
    std::string m_failing; int m_failed = 0;
};

}  // namespace pm
