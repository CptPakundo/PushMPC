// A library that asks for the program's end (base/program_end.h) and may be let go of before it (tests/contract/calls.cpp)
#include "base/program_end.h"
#include "platform/os/exit_first.h"
#ifdef _WIN32
extern "C" __declspec(dllexport) void asks() { const pm::ProgramEnd::Work w; }
#else
extern "C" __attribute__((visibility("default"))) void asks() { const pm::ProgramEnd::Work w; }
#endif
