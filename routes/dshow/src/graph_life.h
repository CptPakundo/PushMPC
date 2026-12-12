// The life of pushcore's graph in the DirectShow route: what other files ask about it. The class's own part is in filter.h, the bodies in graph_life.cpp.
#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include "pushmpc/pushcore_abi.h"
#include "logic/settings/same_graph.h"    // pm::SameGraph

extern std::atomic<uint32_t> g_reloadSerial;   // forced rebuild (debug)
std::wstring GraphKey(const PushCoreSettings& p);
