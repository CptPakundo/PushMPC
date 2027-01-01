// Something there is once in a program, however many of its modules ask for it. A static is there once in each module: the core's two that link pmml, the filter's and the players' beside them. T: atomics
// and plain numbers, all 0 until somebody writes. It is never taken down, as a thread may outlive the statics. The name stands for T's shape too: change both together, modules of two versions can meet.
// Elsewhere than on Windows it is a static: there one module of a player makes the sessions on a card (pmml/src/runtime.cpp orders its modules on Windows alone for the same reason)
#pragma once
#ifdef _WIN32
#include <string>
#include "win.h"
#endif

namespace pm {

template <class T> T& PerProcess(const char* name)
{
#ifdef _WIN32
    static T* const it = [name] {
        const HANDLE m = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, DWORD(sizeof(T)), ("Local\\" + std::string(name) + "-" + std::to_string(GetCurrentProcessId())).c_str());   // kept
        void* const p = m ? MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(T)) : nullptr;
        return p ? static_cast<T*>(p) : new T();   // no memory for a page: this module's own
    }();
#else
    (void)name; static T* const it = new T();
#endif
    return *it;
}

}  // namespace pm
