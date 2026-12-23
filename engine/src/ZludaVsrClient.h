#pragma once
// pushcore's side of the ZLUDA VSR worker (engine/include/pushmpc/zluda_vsr.h): starts pushcore_zluda_vsr_worker.exe in
// a job object, hands it shared RGBA8 textures and fences, and runs one VSR per source frame with no CPU wait. The fences
// order the frames (the worker answers them one after the other), so the next one is asked before the last is answered.
//
// The worker's start, its judgement (late; it failed, exited or hangs: "lost") and its end run on a thread of its own
// (worker_life.h); no player thread waits for them. A frame that is let go has its word set (Missed) before the done fence is
// signalled from the CPU: the graph's list reads it after that fence and draws its plain resize instead. While the worker starts,
// is late or lost, run() returns false and the graph resizes plainly (never a black or an old frame).
//
// Only D3D12 and Win32: tests\e2e\zluda_vsr_test.cpp drives it with the stub worker on WARP.
#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <array>
#include <atomic>
#include <cmath>
#include <format>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "../../base/clock.h"   // the one monotonic clock
#include "pushmpc/pm_root.h"   // the registry root, ScopedName
#include "pushmpc/worker_life.h"
#include "pushmpc/zluda_vsr.h"

namespace pmz {

// The worker process behind WorkerLife's seam. Everything but Wake, Ask, Kill and NowMs runs on the worker's own thread.
class Win32Worker final : public WorkerPort {
public:
    using End = BOOL (*)(HANDLE, UINT);
    Win32Worker(std::wstring exe, const Init& init, const std::array<HANDLE, 4>& shared, End end) : exe_(std::move(exe)), init_(init), shared_(shared), end_(end) {}
    Win32Worker(const Win32Worker&) = delete;
    Win32Worker& operator=(const Win32Worker&) = delete;
    ~Win32Worker()
    {
        if (reading_) { DWORD k = 0; CancelIoEx(fromWorker_, &ov_); GetOverlappedResult(fromWorker_, &ov_, &k, TRUE); }   // the read writes into this object
        for (HANDLE& h : shared_) Drop(h);
        for (HANDLE* h : { &toWorker_, &fromWorker_, &process_, &job_, &read_, &wake_ }) Drop(*h);   // the job's end ends a worker that still runs
    }
    DWORD Pid() const { return pid_; }
    HANDLE WakeEvent() const { return wake_; }
    double NowMs() override { return pm::MonoMs(); }
    bool Start(std::string& why) override
    {
        auto fail = [&](std::string e) { why = std::move(e); return false; };
        // the pipes: only the child's ends are inherited; the answers' pipe is read overlapped, so that one wait sees an answer, the worker's end and a wake
        HANDLE readChild = nullptr, writeChild = nullptr;
        SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
        static std::atomic<unsigned> count{ 0 };
        const std::wstring name = std::format(L"\\\\.\\pipe\\pmz-{}-{}", GetCurrentProcessId(), ++count);
        fromWorker_ = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_TYPE_BYTE | PIPE_REJECT_REMOTE_CLIENTS, 1, kPipeBytes, kPipeBytes, 0, nullptr);
        if (fromWorker_ != INVALID_HANDLE_VALUE) writeChild = CreateFileW(name.c_str(), GENERIC_WRITE, 0, &sa, OPEN_EXISTING, 0, nullptr);
        struct Child { HANDLE &r, &w; ~Child() { Drop(r); Drop(w); } } child{ readChild, writeChild };
        if (!writeChild || writeChild == INVALID_HANDLE_VALUE || !CreatePipe(&readChild, &toWorker_, &sa, kPipeBytes)) return fail("worker pipes could not be created");
        SetHandleInformation(toWorker_, HANDLE_FLAG_INHERIT, 0);
        // made inside its job: it ends with this process, whenever that ends
        job_ = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim{}; lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!job_ || !SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &lim, sizeof(lim))) return fail("the worker could not be put in its job");
        STARTUPINFOEXW si{}; si.StartupInfo.cb = sizeof(si);
        SIZE_T bytes = 0; InitializeProcThreadAttributeList(nullptr, 2, 0, &bytes);
        std::vector<unsigned char> storage(bytes);
        si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        HANDLE inherit[] = { readChild, writeChild };
        if (!InitializeProcThreadAttributeList(si.lpAttributeList, 2, 0, &bytes) ||
            !UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof(inherit), nullptr, nullptr) ||
            !UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job_, sizeof(job_), nullptr, nullptr)) return fail("worker handle list failed");
        std::wstring cmd = std::format(L"\"{}\" {} {}", exe_, uintptr_t(readChild), uintptr_t(writeChild));
        PROCESS_INFORMATION pi{};
        const bool created = CreateProcessW(exe_.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &si.StartupInfo, &pi) != FALSE;
        const DWORD launchError = GetLastError();
        DeleteProcThreadAttributeList(si.lpAttributeList);
        if (!created) return fail(std::format("the worker did not start (win32 {})", launchError));
        Drop(pi.hThread);
        { std::lock_guard lk(end_lock_); process_ = pi.hProcess; pid_ = pi.dwProcessId; }
        for (size_t i = 0; i < shared_.size(); ++i) {
            HANDLE remote = nullptr;
            if (!DuplicateHandle(GetCurrentProcess(), shared_[i], process_, &remote, 0, FALSE, DUPLICATE_SAME_ACCESS)) return fail(std::format("shared handle {} could not be passed (win32 {})", i, GetLastError()));
            init_.handles[i] = uintptr_t(remote);
            Drop(shared_[i]);
        }
        return WriteAll(&init_, sizeof(init_)) || fail("the worker did not take its initialisation");
    }
    Event Wait(double ms, WorkerAnswer& a) override
    {
        for (const double until = NowMs() + ms;;) {
            if (!broken_ && !reading_) {
                ov_.hEvent = read_;
                reading_ = ReadFile(fromWorker_, reinterpret_cast<char*>(&reply_) + got_, DWORD(sizeof(reply_) - got_), nullptr, &ov_) || GetLastError() == ERROR_IO_PENDING;
                broken_ = !reading_;
            }
            HANDLE h[3]; DWORD n = 0;
            if (!broken_) h[n++] = read_;   // first: an answer written before the worker's end still counts
            h[n++] = process_; h[n++] = wake_;
            const DWORD w = WaitForMultipleObjects(n, h, FALSE, ms < 0 ? INFINITE : DWORD(std::ceil((std::max)(0.0, until - NowMs()))));
            if (w >= WAIT_OBJECT_0 + n) return Event::Time;
            if (h[w] == wake_) return Event::Woken;
            if (h[w] == process_) return Event::Ended;
            DWORD k = 0; reading_ = false;
            broken_ = !GetOverlappedResult(fromWorker_, &ov_, &k, FALSE) || !k;
            got_ += k;
            if (got_ < sizeof(reply_)) continue;
            got_ = 0;
            if (!ValidHeader(reply_.h, Op::Reply, Bytes<Reply>())) return Event::Malformed;
            a = { reply_.h.sequence, reply_.result, reply_.ms, reply_.message.data() };
            return Event::Answer;
        }
    }
    void Wake() override { SetEvent(wake_); }
    bool Ask(uint64_t sequence) override { const Evaluate e = MakeEvaluate(sequence); return WriteAll(&e, sizeof(e)); }
    void Stop(uint64_t sequence) override { const Header stop = MakeStop(sequence); WriteAll(&stop, sizeof(stop)); }
    void Kill() override { std::lock_guard lk(end_lock_); if (process_) end_(process_, 124); }
    std::string ExitNote() override
    {
        DWORD code = STILL_ACTIVE;
        return process_ && GetExitCodeProcess(process_, &code) && code != STILL_ACTIVE ? std::format(" (the worker exited with code {})", code) : std::string();
    }

private:
    static constexpr DWORD kPipeBytes = 65536;   // holds an Init and every message in flight: no write waits for the reader
    static_assert(sizeof(Init) + 256 * sizeof(Evaluate) + sizeof(Header) <= kPipeBytes);   // the frames out: no more than the queue holds lists (core_graph.cpp: 16 and more slots)
    static void Drop(HANDLE& h) { if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); h = nullptr; }
    bool WriteAll(const void* d, DWORD n) { DWORD k = 0; return WriteFile(toWorker_, d, n, &k, nullptr) && k == n; }

    const std::wstring exe_;
    Init init_;
    std::array<HANDLE, 4> shared_;   // in, out, producer, done: handed over at the start
    const End end_;
    std::mutex end_lock_;            // process_: made by the worker's thread, ended from any
    HANDLE toWorker_ = nullptr, fromWorker_ = nullptr, process_ = nullptr, job_ = nullptr;
    HANDLE read_ = CreateEventW(nullptr, TRUE, FALSE, nullptr), wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    DWORD pid_ = 0;
    OVERLAPPED ov_{};
    Reply reply_{};
    size_t got_ = 0;
    bool reading_ = false, broken_ = false;
};

class WorkerClient {
public:
    struct Config {
        std::wstring worker;                    // pushcore_zluda_vsr_worker.exe
        std::wstring zluda, vsr, cache, log;    // the Init paths (log: the worker's log file)
        uint32_t inW = 0, inH = 0, outW = 0, outH = 0, quality = 1, layout = 0;
        DWORD initTimeoutMs = 180000;           // Init includes loading ZLUDA and VSR's first create
        DWORD frameTimeoutMs = 3000;            // a frame's reply later than this = the worker hangs
        Win32Worker::End end = TerminateProcess;   // the one way the worker is ended (a test's seam: a kill that never ends it)
        void (*gone)(bool ended) = nullptr;     // its life is over (on its own thread); false: the kill did not end it in bound
    };
    static constexpr const char* kNotEnded = "the stopped worker had not ended within a frame's timeout: its handles are released";
    WorkerClient() = default;
    WorkerClient(const WorkerClient&) = delete;
    WorkerClient& operator=(const WorkerClient&) = delete;
    ~WorkerClient() { Close(); }

    // the shared textures and fences, and the worker on its way on its own thread: no wait for it
    bool Start(ID3D12Device* device, const Config& cfg)
    {
        Close();
        auto fail = [&](std::string e) { error_ = std::move(e); return false; };
        error_.clear();
        if (!device) return fail("no device");
        if (!ValidExtent(cfg.inW, cfg.inH, cfg.outW, cfg.outH)) return fail(std::format("size {}x{} -> {}x{} is outside RTX VSR's range", cfg.inW, cfg.inH, cfg.outW, cfg.outH));
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        auto tex = [&](UINT w, UINT h, Microsoft::WRL::ComPtr<ID3D12Resource>& r) {
            D3D12_RESOURCE_DESC rd{}; rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; rd.Width = w; rd.Height = h; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
            rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM; rd.SampleDesc.Count = 1; rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            return SUCCEEDED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_SHARED, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(r.ReleaseAndGetAddressOf())));
        };
        if (!tex(cfg.inW, cfg.inH, in_) || !tex(cfg.outW, cfg.outH, out_)) return fail("shared VSR textures could not be created");
        if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(producer_.ReleaseAndGetAddressOf()))) || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(done_.ReleaseAndGetAddressOf()))))
            return fail("shared VSR fences could not be created");
        hp.Type = D3D12_HEAP_TYPE_UPLOAD;   // its one state holds the predication state; mapped as long as it lives
        D3D12_RESOURCE_DESC wd{}; wd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; wd.Width = kWords * sizeof(uint64_t); wd.Height = 1; wd.DepthOrArraySize = 1; wd.MipLevels = 1;
        wd.SampleDesc.Count = 1; wd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        void* words = nullptr;
        if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &wd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(words_.ReleaseAndGetAddressOf()))) ||
            FAILED(words_->Map(0, nullptr, &words))) return fail("the frames' words could not be created");
        word_ = static_cast<uint64_t*>(words);
        Init init = MakeInit();
        const LUID l = device->GetAdapterLuid();
        init.adapterLuid = (uint64_t(uint32_t(l.HighPart)) << 32) | l.LowPart;
        init.inW = cfg.inW; init.inH = cfg.inH; init.outW = cfg.outW; init.outH = cfg.outH; init.quality = cfg.quality; init.layout = cfg.layout;
        PutPath(init.zluda, cfg.zluda); PutPath(init.vsr, cfg.vsr); PutPath(init.cache, cfg.cache); PutPath(init.log, cfg.log);
        std::array<HANDLE, 4> shared{};
        ID3D12DeviceChild* objs[4] = { in_.Get(), out_.Get(), producer_.Get(), done_.Get() };
        HRESULT hr = S_OK;
        for (size_t i = 0; i < 4 && SUCCEEDED(hr); ++i) hr = device->CreateSharedHandle(objs[i], nullptr, GENERIC_ALL, nullptr, &shared[i]);
        worker_ = std::make_shared<Worker>(cfg, init, shared, WorkerLife::Frames{   // it owns the handles from here; these objects are the client's (not called after Release)
            [p = producer_.Get()] { return p->GetCompletedValue(); }, [p = producer_.Get()](uint64_t n) { p->Signal(n); },
            [d = done_.Get(), word = word_](uint64_t first, uint64_t last) {
                for (uint64_t n = first; n <= last; ++n) word[n % kWords] = 1;   // before the signal: the list behind the wait reads it
                if (d->GetCompletedValue() < last) d->Signal(last);
            } });
        if (FAILED(hr)) { worker_.reset(); return fail(std::format("shared handles could not be made (hr 0x{:08X})", unsigned(hr))); }
        // the thread outlives this client by up to three frame bounds, and the player may let this DLL go before: it stays loaded
        HMODULE self = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, reinterpret_cast<LPCWSTR>(kNotEnded), &self);
        std::thread([w = worker_, gone = cfg.gone] { w->life.Run(); if (gone) gone(w->life.AwaitGone()); }).detach();
        return true;
    }
    // the player is done with the worker: no wait, its own thread ends it. The textures and fences stay until the next Start (queued lists may still use them)
    void Release()
    {
        if (!worker_) return;
        worker_->life.Release();
        error_ = worker_->life.Error();
        worker_.reset();
    }
    // ---- for callers that may wait: the worker's answer, the worker's end (false: the kill did not end it in bound)
    bool Open(ID3D12Device* device, const Config& cfg)
    {
        if (!Start(device, cfg)) return false;
        if (AwaitReady()) return true;
        const std::string why = worker_->life.Error();
        error_ = Close() ? why : why + " (" + kNotEnded + ")";
        return false;
    }
    bool AwaitReady() { return worker_ && worker_->life.AwaitReady(); }
    bool Close()
    {
        if (!worker_) return true;
        const auto w = worker_;
        Release();
        return w->life.AwaitGone();
    }
    // src: RGBA8 in COPY_SOURCE, the size of the input
    bool CopyIn(ID3D12GraphicsCommandList* list, ID3D12Resource* src)
    {
        if (!Ready()) return false;
        Transition(list, in_.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        list->CopyResource(in_.Get(), src);
        Transition(list, in_.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
        return true;
    }
    // after the list holding CopyIn() was submitted on this queue: producer signal, the worker's VSR, done wait (GPU). dueMs, intervalMs: worker_life.h Ask
    bool Run(ID3D12CommandQueue* queue, double dueMs, double intervalMs)
    {
        if (!worker_) return false;
        WorkerLife& life = worker_->life;
        const uint64_t n = life.Sent() + 1;
        word_[n % kWords] = 0;
        if (!life.Ask(n, dueMs, intervalMs)) return false;   // before the signal: a frame it does not take leaves no input marked ready
        if (FAILED(queue->Signal(producer_.Get(), n)) || FAILED(producer_->SetEventOnCompletion(n, worker_->port.WakeEvent()))) { life.Lose("producer fence signal failed"); return false; }
        if (FAILED(queue->Wait(done_.Get(), n))) { life.Lose("done fence wait failed"); return false; }
        return true;
    }
    // for the list behind Run(): the last frame's word, 0 = its picture came, 1 = it was let go (SetPredication; only ever 0 -> 1 while the frame is out)
    ID3D12Resource* Missed(uint64_t& offset) const { offset = worker_ ? worker_->life.Sent() % kWords * sizeof(uint64_t) : 0; return words_.Get(); }
    // dst: RGBA8 in COPY_DEST, the size of the output
    bool CopyOut(ID3D12GraphicsCommandList* list, ID3D12Resource* dst)
    {
        if (!worker_) return false;
        Transition(list, out_.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list->CopyResource(dst, out_.Get());
        Transition(list, out_.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
        return true;
    }
    bool Ready() const { return worker_ && worker_->life.Ready(); }
    bool Lost() const { return worker_ && worker_->life.Lost(); }
    bool Late() const { return worker_ && worker_->life.Late(); }
    bool IsOpen() const { return worker_ != nullptr; }
    std::string Error() const { return worker_ ? worker_->life.Error() : error_; }
    double LastMs() const { return worker_ ? worker_->life.LastMs() : -1; }
    uint64_t Frames() const { return worker_ ? worker_->life.Answered() : 0; }
    DWORD Pid() const { return worker_ ? worker_->port.Pid() : 0; }   // once it answered

private:
    struct Worker {   // shared by the client and the worker's own thread; holds no D3D12 object
        Worker(const Config& cfg, const Init& init, const std::array<HANDLE, 4>& shared, WorkerLife::Frames frames)
            : port(cfg.worker, init, shared, cfg.end), life(port, { double(cfg.initTimeoutMs), double(cfg.frameTimeoutMs) }, std::move(frames)) {}
        Win32Worker port;
        WorkerLife life;
    };
    static void Transition(ID3D12GraphicsCommandList* l, ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b)
    {
        D3D12_RESOURCE_BARRIER br{}; br.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; br.Transition.pResource = r;
        br.Transition.StateBefore = a; br.Transition.StateAfter = b; br.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        l->ResourceBarrier(1, &br);
    }
    static constexpr uint64_t kWords = 65536 / sizeof(uint64_t);   // one buffer's smallest size, far more than frames can be out
    Microsoft::WRL::ComPtr<ID3D12Resource> in_, out_, words_;
    volatile uint64_t* word_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D12Fence> producer_, done_;
    std::shared_ptr<Worker> worker_;
    std::string error_;   // of the worker released last
};

// ------------------------------------------------------------------------------------------------ the self-test run
// the one-at-a-time mutex: Local\<data folder>-ZludaVsr-SelfTest (folder from the names table), scoped to the root
inline std::wstring SelfTestMutex() { return pm::ScopedName(L"Local\\" PM_DATA_FOLDER_W L"-ZludaVsr-SelfTest"); }
// Starts the worker's self-test (pushcore_zluda_vsr_worker.exe --self-test ... --record <key>) as a detached, low
// priority process; the worker writes HKCU\<root>\SelfTest\ZludaVsr itself (the root through the env) when it is done. One at a time per
// user session (named mutex held by the worker's process lifetime through the job of this call: the mutex is created
// here and the handle inherited). Returns false with why when it could not start.
inline bool StartSelfTest(const std::wstring& worker, uint64_t luid, const std::wstring& zluda, const std::wstring& vsr, const std::wstring& cache,
                          const std::wstring& log, const std::wstring& recordKey, std::string& why, HANDLE* processOut = nullptr,
                          const std::wstring& extraArgs = L"")
{
    HANDLE probe = OpenMutexW(SYNCHRONIZE, FALSE, SelfTestMutex().c_str());
    if (probe) { CloseHandle(probe); why = "a ZludaVsr self-test is already running"; return false; }
    SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
    HANDLE mtx = CreateMutexW(&sa, FALSE, SelfTestMutex().c_str());
    if (!mtx) { why = "self-test mutex failed"; return false; }
    std::wstring cmd = std::format(L"\"{}\" --self-test --luid {:X} --zluda \"{}\" --vsr \"{}\" --cache \"{}\" --log \"{}\" --record \"{}\"", worker, luid, zluda, vsr, cache, log, recordKey);
    if (!extraArgs.empty()) cmd += L" " + extraArgs;   // --width / --height / --scale of the stream that asked for it
    STARTUPINFOEXW si{}; si.StartupInfo.cb = sizeof(si);
    SIZE_T bytes = 0; InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    std::vector<unsigned char> storage(bytes);
    si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    HANDLE inherit[] = { mtx };
    InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &bytes);
    UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof(inherit), nullptr, nullptr);
    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(worker.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS | EXTENDED_STARTUPINFO_PRESENT,
                                   nullptr, nullptr, &si.StartupInfo, &pi);
    DeleteProcThreadAttributeList(si.lpAttributeList);
    CloseHandle(mtx);   // the worker's inherited handle keeps the mutex alive for its lifetime
    if (!ok) { why = std::format("the self-test did not start (win32 {})", GetLastError()); return false; }
    CloseHandle(pi.hThread);
    if (processOut) *processOut = pi.hProcess; else CloseHandle(pi.hProcess);
    return true;
}

} // namespace pmz
