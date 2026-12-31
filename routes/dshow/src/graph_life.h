// The life of pushcore's graph in the DirectShow route: what other files ask about it. The class's own part is in filter.h, the bodies in graph_life.cpp.
#pragma once
#include <cstdint>
#include <mutex>
#include <string>
#include "platform/core/change_over.h"    // pm::Beside
#include "logic/settings/same_graph.h"    // pm::SameGraph

std::wstring GraphKey(const PushCoreSettings& p);

// One pushcore_open, on its own thread (3-16 s); a close while it runs abandons it instead of waiting: the thread holds a
// reference on this DLL and closes the instance it opened when it finishes
struct OpenJob : pm::Beside {
    bool taken = false;   // its graph went to the filter (TakeOpened)
    const PushCoreApi* api = nullptr;
    bool away = false;    // it was not opened because a call of an earlier film is out: to be had once that is back
    bool quick = false;   // fast start: core is the quick-start graph and the full graph follows on the same thread, into full
    const std::shared_ptr<pm::Beside> full = std::make_shared<pm::Beside>();
};
// What the streaming thread finds when it asks for the file's graph (the job's lock and the core lock held). The open's graph is
// handed over once. Asked again (E04-27: only the output pin was connected again; the input, and with it the open, stayed), the answer is
// the graph that runs; one that faulted is none (the source frames), and stays in `core` for the close
enum class Opened { NotYet, Runs, None };
inline Opened TakeOpened(OpenJob& job, const PushCoreApi*& api, PushCore*& core, std::string& err, bool faulted)
{
    if (!job.done) return Opened::NotYet;
    if (!job.taken) { api = job.api; core = job.core; err = job.err; job.core = nullptr; job.taken = true; }
    return core && !faulted ? Opened::Runs : Opened::None;
}
