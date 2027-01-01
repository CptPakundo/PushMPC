// player_context.h: the player's immediate context. The player uses it too, from a decoder's or an output's thread, so nobody in the core reaches it but through held(),
// which takes the player's lock (PushCoreConfig.lockPlayer; none given: Direct3D's own, call by call) and gives it back at the end of the holder's life.
//   A hold is one whole recording: it binds all it draws with and leaves the player's state as it found it, and nothing is waited for, built or computed in it: what does that
// says so (waits). It is the last lock taken: no other one is asked for inside it. Holds of one core lie in each other on the one thread that calls the core.
#pragma once
#include "veyra/Log.h"
#include <d3d11_4.h>
#include <format>
#include <wrl/client.h>

namespace pushmpc::core {

class PlayerContext {
public:
    class Held {
    public:
        ~Held() { c_.leave(); }
        Held(const Held&) = delete; Held& operator=(const Held&) = delete;
        ID3D11DeviceContext4* operator->() const { return c_.context_.Get(); }
        operator ID3D11DeviceContext*() const { return c_.context_.Get(); }
    private:
        friend class PlayerContext;
        explicit Held(PlayerContext& c) : c_(c) { c_.enter(); }
        PlayerContext& c_;
    };
    using Fn = void (*)(void*);
    void lockedBy(Fn lock, Fn unlock, void* its) { if (lock && unlock) { lock_ = lock; unlock_ = unlock; its_ = its; } }
    bool open(ID3D11Device* d) { Microsoft::WRL::ComPtr<ID3D11DeviceContext> c; d->GetImmediateContext(&c); return SUCCEEDED(c.As(&context_)); }
    void close() { context_.Reset(); }
    [[nodiscard]] Held held() { return Held(*this); }
    // a fault ran no holder's end: this thread's holds go back by hand, and nothing of the context is touched
    void raised() { while (deep_) leave(); }
    // a place that waits, builds or computes; false: the player's lock is held there, which is a fault of ours (said once, tests read the line)
    bool waits(const char* where) {
        if (!deep_ || !lock_) return true;
        if (!said_) { said_ = true; veyra::log::error("pushcore", std::format("the player's context is held where the core waits: {}", where)); }
        return false;
    }
private:
    void enter() { if (!deep_++ && lock_) lock_(its_); }
    void leave() { if (!--deep_ && lock_) unlock_(its_); }
    Microsoft::WRL::ComPtr<ID3D11DeviceContext4> context_;
    Fn lock_ = nullptr, unlock_ = nullptr; void* its_ = nullptr;
    int deep_ = 0; bool said_ = false;
};

}  // namespace pushmpc::core
