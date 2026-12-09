#pragma once
// Fast start (PushMPC 1.0): work every connection needs runs on its own thread from the input connection on.
#include <windows.h>
#include <functional>
#include <memory>
#include <utility>

namespace fs {

// runs fn on its own thread with a reference on this DLL (a filter may be released while the thread still runs)
inline void Detach(std::function<void()> fn)
{
    struct C { std::function<void()> f; HMODULE self; };
    auto* c = new C{ std::move(fn), nullptr };
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&Detach), &c->self);
    HANDLE t = CreateThread(nullptr, 0, [](LPVOID p) -> DWORD {
        HMODULE self = nullptr;
        { std::unique_ptr<C> c(static_cast<C*>(p)); self = c->self; c->f(); }
        if (self) FreeLibraryAndExitThread(self, 0);
        return 0;
    }, c, 0, nullptr);
    if (t) CloseHandle(t);
    else { if (c->self) FreeLibrary(c->self); delete c; }
}

}  // namespace fs
