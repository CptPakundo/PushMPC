// platform/gpu/shader_kept.h: a Direct3D shader compiled from its text once in a process. The same text comes again whenever a player's output is made anew (another film, a setting), and
// compiling is the slow part of that, on the thread that shows the film. What is kept is the byte code: it belongs to no device
#pragma once
#include <windows.h>
#include <d3dcommon.h>
#include <list>
#include <mutex>
#include <string>
#include <utility>

namespace pm {

class ShadersKept {
public:
    // name: what the byte code depends on, whole: the text, its macros, its profile. make(code): compiles it. A failure is not kept. code: the caller's own reference
    template <class Make> static HRESULT Get(std::string name, ID3DBlob** code, Make&& make)
    {
        ShadersKept* const all = &All();
        { const std::lock_guard<std::mutex> lk(all->m_lock); if (ID3DBlob* const b = all->Find(name)) { *code = b; return S_OK; } }
        const HRESULT hr = make(code);   // outside the lock: another text is compiled meanwhile
        if (FAILED(hr) || !*code) return hr;
        const std::lock_guard<std::mutex> lk(all->m_lock); all->Keep(std::move(name), *code);
        return hr;
    }
    static bool Has(const std::string& name) { ShadersKept& k = All(); const std::lock_guard<std::mutex> lk(k.m_lock); ID3DBlob* const b = k.Find(name); if (b) b->Release(); return b != nullptr; }
    static void Forget() { ShadersKept& k = All(); const std::lock_guard<std::mutex> lk(k.m_lock); for (auto& x : k.m_all) x.second->Release(); k.m_all.clear(); }   // for a test: a process that has compiled nothing
private:
    static ShadersKept& All() { static ShadersKept* const all = new ShadersKept(); return *all; }   // never destroyed: an output may close after the statics
    static constexpr size_t kMost = 48;   // an output has about ten; one whose curve carries its numbers in the text makes new ones with each film
    ID3DBlob* Find(const std::string& name)
    {
        for (auto i = m_all.begin(); i != m_all.end(); ++i) if (i->first == name) { m_all.splice(m_all.begin(), m_all, i); i->second->AddRef(); return i->second; }
        return nullptr;
    }
    void Keep(std::string name, ID3DBlob* code)
    {
        if (ID3DBlob* const there = Find(name)) { there->Release(); return; }   // another thread was first
        code->AddRef(); m_all.emplace_front(std::move(name), code);
        if (m_all.size() > kMost) { m_all.back().second->Release(); m_all.pop_back(); }   // the one not asked for the longest
    }
    std::mutex m_lock; std::list<std::pair<std::string, ID3DBlob*>> m_all;   // the newest first
};

}  // namespace pm
