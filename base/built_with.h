// base/built_with.h - what a shipped module was built with, in words that stand in its file: PM_BUILT_WITH(" vulkan" " image-model"), once in a module.
// An option left at its default or a header that is not there takes an engine out without a word. So the check of the finished parts
// (schema/parts.js check packed=) reads the words and holds them against what schema/ci.json "has" asks of that file.
#pragma once
#if defined(_WIN32)
#define PM_BUILT_WITH_SEEN __declspec(dllexport)
#define PM_BUILT_WITH_KEPT
#else
#define PM_BUILT_WITH_SEEN __attribute__((visibility("default")))
#define PM_BUILT_WITH_KEPT __attribute__((used))   // a program exports nothing: this keeps the words there, unless its linker is told to drop what nobody uses
#endif
#define PM_BUILT_WITH(words) extern "C" PM_BUILT_WITH_SEEN const char pushmpc_built_with[]; PM_BUILT_WITH_KEPT const char pushmpc_built_with[] = "pushmpc built with:" words ";"
