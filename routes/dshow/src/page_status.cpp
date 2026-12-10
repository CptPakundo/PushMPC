#include "routes/dshow/src/page_status.h"
#include "routes/dshow/src/log.h"

std::mutex g_statusLock;
PageStatus g_page;
std::atomic<uint32_t> g_settingsSerial = 0;
pm::Gpu g_gpu;
bool g_gpuKnown = false;
void SetStatus(const std::wstring& s) { { std::lock_guard<std::mutex> lk(g_statusLock); g_page.state = s; } LogW(L"status: " + s); }
void SetLive(const std::wstring& s) { std::lock_guard<std::mutex> lk(g_statusLock); g_page.live = s; }
void SetNotes(const std::wstring& a, const std::wstring& b, const std::wstring& c, const std::wstring& d, const std::wstring& e)
{
    std::lock_guard<std::mutex> lk(g_statusLock);
    g_page.smoother = a; g_page.sharper = b; g_page.cleanUp = c; g_page.sdrToHdr = d; g_page.deband = e;
}
PageStatus PageSnapshot() { std::lock_guard<std::mutex> lk(g_statusLock); return g_page; }
