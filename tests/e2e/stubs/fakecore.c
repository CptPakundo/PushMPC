/* updater-sandbox stub of the core unit: pushcore_getApi (ABI 3 struct, the members the updater checks non-null), pushcore_selfTest = OK. */
#include <windows.h>
#include <stdint.h>
#include "pushmpc/pushcore_abi.h"
static int dummy(void) { return 0; }
static PushCoreApi api;
PUSHCORE_API const PushCoreApi* pushcore_getApi(uint32_t v) {
    api.structSize = sizeof(api); api.abiVersion = PUSHCORE_ABI_VERSION;
    api.submit2 = (void*)dummy; api.setSettings = (void*)dummy; api.importChainSession = (void*)dummy;
    return &api;
}
PUSHCORE_API int pushcore_selfTest(uint64_t l, const wchar_t* root, uint32_t w, uint32_t f, char* rep, uint32_t n) {
    if (rep && n > 16) lstrcpyA(rep, "{\"stub\": 1}");
    return PUSHCORE_OK;
}
