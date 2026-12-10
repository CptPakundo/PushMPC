// PushFlow's speed test as the Auto loop sees it. The class's own part is in filter.h, the bodies in learned.cpp.
#pragma once
#include <atomic>
#include <cstdint>

extern std::atomic<bool> g_benchRunning;   // P836: the status box's "testing PushFlow's speed"
extern std::atomic<uint32_t> g_benchSerial;
