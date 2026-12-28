// abi_rules.h: how two separately updated sides share structs and agree on a version. Plain C, the same for the host-to-core interface
// (pushcore_abi.h) and the core-to-part interface (method_abi.h). Every struct starts with its size in the first 4 bytes.
#pragma once
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

// the number both sides speak: the lower `now`, when it is not below either `oldest`; 0 = none (a range upside down fits nothing)
static inline uint32_t pmAgree(uint32_t nowA, uint32_t oldestA, uint32_t nowB, uint32_t oldestB) {
    const uint32_t low = nowA < nowB ? nowA : nowB;
    return oldestA <= nowA && oldestB <= nowB && low >= oldestA && low >= oldestB ? low : 0;
}
// `from` into a zeroed struct of mine: only what both hold
static inline void pmTake(void* mine, uint32_t mySize, const void* from) {
    uint32_t theirs = 0;
    memset(mine, 0, mySize);
    if (from) memcpy(&theirs, from, sizeof theirs);
    if (theirs) memcpy(mine, from, theirs < mySize ? theirs : mySize);
}
// mine into the caller's struct, no byte past the size it states, which stays as it is
static inline void pmGive(void* theirs, const void* mine, uint32_t mySize) {
    uint32_t size = 0;
    memcpy(&size, theirs, sizeof size);
    if (size > sizeof size) memcpy((char*)theirs + sizeof size, (const char*)mine + sizeof size, (size < mySize ? size : mySize) - sizeof size);
}
// ... into element i of the caller's array, whose element size the caller stated in the call
static inline void pmGiveAt(void* array, uint32_t elementSize, uint32_t i, const void* mine, uint32_t mySize) {
    char* at = (char*)array + (size_t)i * elementSize;
    if (elementSize < sizeof elementSize) return;
    memcpy(at, &elementSize, sizeof elementSize);
    pmGive(at, mine, mySize);
}

#ifdef __cplusplus
}
// a zeroed struct that states its size, as every call above wants it
template <class T> inline T pmSized() { T t{}; t.structSize = sizeof t; return t; }
#endif
