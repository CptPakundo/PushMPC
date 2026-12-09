/* updater-sandbox stub of the filter unit: DllGetClassObject hands out a factory (GOOD) or fails (bad build -> self-test 13). */
#define COBJMACROS
#include <windows.h>
#include <objbase.h>
static HRESULT __stdcall QI(IClassFactory* t, REFIID r, void** o) { *o = t; return S_OK; }
static ULONG __stdcall AR(IClassFactory* t) { return 1; }
static HRESULT __stdcall CI(IClassFactory* t, IUnknown* u, REFIID r, void** o) { *o = 0; return E_NOINTERFACE; }
static HRESULT __stdcall LS(IClassFactory* t, BOOL l) { return S_OK; }
static IClassFactoryVtbl vt = { QI, AR, AR, CI, LS };
static IClassFactory cf = { &vt };
STDAPI DllGetClassObject(REFCLSID c, REFIID r, void** o) {
#ifdef GOOD
    *o = &cf; return S_OK;
#else
    *o = 0; return E_FAIL;
#endif
}
