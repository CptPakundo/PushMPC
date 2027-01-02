/* updater-sandbox stub of the core unit: a whole table (platform/core/loader.h TakeTable), its self-test = OK. Two methods need the shader file beside the
   core, which begins with DX as a compiled one does: a part's passes while the first letter is right, one of the core's own while the second is. It says what it was asked for
   alone (PUSHMPC_SELFTEST_PART). PM_E2E_TAKES=<unit.txt's text>|<file>: while this version is tried somebody takes the graphics card: it writes "card" into the file and does not end. */
#include <windows.h>
#include <string.h>
#include <stdint.h>
#include "pushmpc/pushcore_abi.h"
static int dummy(void) { return 0; }
static int selfTest(uint64_t l, const wchar_t* root, uint32_t w, uint32_t f, char* rep, uint32_t n) {
    char takes[600] = "", mine[64] = "", *to; wchar_t unit[MAX_PATH]; HMODULE self = 0; DWORD did = 0; HANDLE h;
    if (GetEnvironmentVariableA("PM_E2E_TAKES", takes, sizeof takes) && (to = strchr(takes, '|')) != 0) {
        *to++ = 0; GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)(void*)&dummy, &self); GetModuleFileNameW(self, unit, MAX_PATH - 40);
        { int i = lstrlenW(unit); while (i && unit[i - 1] != L'\\') --i; lstrcpyW(unit + i, L"unit.txt"); }
        h = CreateFileW(unit, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0); if (h != INVALID_HANDLE_VALUE) { ReadFile(h, mine, sizeof mine - 1, &did, 0); CloseHandle(h); }
        if (!strncmp(mine, takes, strlen(takes))) { h = CreateFileA(to, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, 0, CREATE_ALWAYS, 0, 0); WriteFile(h, "card", 4, &did, 0); CloseHandle(h); Sleep(INFINITE); }
    }
    if (rep && n > 16) lstrcpyA(rep, "{\"stub\": 1}");
    if (rep && n > 256 && (w & PUSHCORE_SELFTEST_METHODS)) {
        wchar_t at[MAX_PATH]; HMODULE me = 0; char first[2] = { 0, 0 }; DWORD got = 0; HANDLE file;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)(void*)&dummy, &me);
        GetModuleFileNameW(me, at, MAX_PATH - 40);
        { int i = lstrlenW(at); while (i && at[i - 1] != L'\\') --i; lstrcpyW(at + i, L"shaders\\VfgShotChange.dxil"); }
        file = CreateFileW(at, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0);
        if (file != INVALID_HANDLE_VALUE) { ReadFile(file, first, 2, &got, 0); CloseHandle(file); }
        { char part[512] = ""; GetEnvironmentVariableA("PUSHMPC_SELFTEST_PART", part, sizeof part);
          lstrcpyA(rep, "{\"methods\": \"pass; stub\"");
          if (strstr(part, "core-nvidia-vfx")) { lstrcatA(rep, ", \"methods.core-nvidia-vfx/nvidia.vsr\": \"pass; stub\", \"methods.core-nvidia-vfx/nvidia.vfg\": \""); lstrcatA(rep, first[0] == 'D' ? "pass; stub\"" : "refused; stub\""); }
          if (strstr(part, "core/nvidia.dlss")) { lstrcatA(rep, ", \"methods.core/nvidia.dlss\": \""); lstrcatA(rep, first[1] == 'X' ? "pass; stub\"" : "refused; stub\""); }
          lstrcatA(rep, "}"); }
    }
    return PUSHCORE_OK;
}
static PushCoreApi api;
PUSHCORE_API const PushCoreApi* pushcore_getApi(uint32_t v) {
    void** f = (void**)&api.open;
    while (f < (void**)&api.prewarm) *f++ = (void*)dummy;   /* every function of the first step */
    api.structSize = sizeof(api); api.now = PUSHCORE_NOW; api.oldest = PUSHCORE_OLDEST; api.selfTest = selfTest;
    return &api;
}
