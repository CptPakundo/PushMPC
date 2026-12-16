/* updater-sandbox stub of the core unit: a whole table (platform/core/loader.h TakeTable), its self-test = OK. Of the methods one needs the shader file
   beside the core: it passes while the file begins with D, as a compiled one does. */
#include <windows.h>
#include <stdint.h>
#include "pushmpc/pushcore_abi.h"
static int dummy(void) { return 0; }
static int selfTest(uint64_t l, const wchar_t* root, uint32_t w, uint32_t f, char* rep, uint32_t n) {
    if (rep && n > 16) lstrcpyA(rep, "{\"stub\": 1}");
    if (rep && n > 256 && (w & PUSHCORE_SELFTEST_METHODS)) {
        wchar_t at[MAX_PATH]; HMODULE me = 0; char first = 0; DWORD got = 0; HANDLE file;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)(void*)&dummy, &me);
        GetModuleFileNameW(me, at, MAX_PATH - 40);
        { int i = lstrlenW(at); while (i && at[i - 1] != L'\\') --i; lstrcpyW(at + i, L"shaders\\VfgShotChange.dxil"); }
        file = CreateFileW(at, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0);
        if (file != INVALID_HANDLE_VALUE) { ReadFile(file, &first, 1, &got, 0); CloseHandle(file); }
        lstrcpyA(rep, "{\"methods\": \"pass; stub\", \"methods.core-nvidia-vfx/nvidia.vsr\": \"pass; stub\", \"methods.core-nvidia-vfx/nvidia.vfg\": \"");
        lstrcatA(rep, first == 'D' ? "pass; stub\"}" : "refused; stub\"}");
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
