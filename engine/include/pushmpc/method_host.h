// method_host.h: the base's side of method_abi.h. Finds a part (whereOf), asks the install record about it, loads it once per process, judges the version
// ranges and hands out its methods. A part that is missing, too old, too new or broken is a normal state
// with a reason in plain words: the method is not there and Auto takes the next one. The engine itself never sees a part: each
// backend class it calls is a forwarder (engine/modules/<name>/forward.cpp) on a pushmpc::parts::Open.
// The host also writes the note of every start (logic/components/installed.h Note), see Open.
#pragma once
#include "pushmpc/method_abi.h"
#include "../../src/installed_parts.h"   // the card a method runs on, and what the record bars there
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace pushmpc::parts {

struct Range { uint16_t now = PM_METHOD_NOW, oldest = PM_METHOD_OLDEST; };   // what this host speaks; another one only in tests
struct Method {
    std::string id, why;      // why: empty = it can be used
    PmMethod call{};          // the part's table as this host knows it: what the part does not have is null
};
using installed::On;
struct Part {
    std::string id, version, why;   // why: empty = its methods can be asked
    std::filesystem::path folder;
    std::string files, core;                         // for its notes, as the install's record said when it was loaded (ask)
    std::vector<pm::components::Refusal> refused;    // what the record bars of it, each on its card (barred)
    pm::components::Passed passed;                   // and its methods that ran here
    uint32_t speaks = 0;
    std::vector<Method> methods;
};
// the folder a part's own folder lies in. installed = an install: its record (engine/src/installed_parts.h) is asked before the part is loaded and once more with its DLL in hand, and a part
// that is being exchanged, refused, foreign or not recorded is not loaded. false = the build tree: no record, no question
struct Where { std::filesystem::path root; bool installed = false; };
// what the install's record below `root` says of p.id, into p; false = it may not be loaded, and p.why says why. For a part without a DLL of its own too. bytes: every file is hashed,
// which one that is loaded already does not need
bool ask(Part& p, const std::filesystem::path& root, bool bytes = true);
// the part in <root>\<id>, judged against `range`; loads its DLL, which then stays loaded. Never throws
Part load(const Where& at, const char* id, Range range = {});
// where this binary's part lies: beside its folder (an install: <install>\core and <install>\<id>) when <id>.dll is there, else in its
// modules folder (the build tree). One of the two, whole
Where whereOf(const std::filesystem::path& binaryFolder, const char* id);
const Part& itself();   // the core of this install as a part: its record alone, for the methods it opens itself (part_methods.h Files::Core)
On onOf(ID3D12Device* device);                 // the card behind it, as a note and a refusal name it
bool gone(ID3D12Device* device);               // a GPU reset or a driver change took it: what fails on it is no method's fault
// the same from this binary's own whereOf, once per process
const Part& part(const char* id);
// one method of a part as find() answers it: never null, `why` set when it cannot be used
// on: the card it is asked for; null = none is named (installed_parts.h)
const Method& method(const char* part, const char* method);
Method method(const char* part, const char* method, const On& on);
Method find(const Part& part, const char* method, const On* on = nullptr);
std::string barred(const Part& part, std::string_view method, const On* on = nullptr);   // why the record keeps it from running there, "" = it does not
// the method's own answer about files, driver and card; a part that is not there answers with no flag and its reason. Opens nothing
PmProbe probed(const Method& method, const PmOpen& what);
// why the method cannot be used with the maker's files in `folder`, whatever the card: the part first, then its files; empty = it can
std::string whyNot(const Method& method, const std::filesystem::path& folder);

// One start of a method and its note: "started" before open, "passed" after kSteady pictures or a clean close, "failed" when open says no. A failed one bars
// nothing, it is for the updater, which may have a new version on trial. A player that closes meanwhile takes a "started" with it, unless that start crashed
// or hangs (installed.h WentWrong). One that still says "started" when its process is gone = a lost start: the second in a row refuses the method
// (installed.h Fold). A pass this process had before stays in the note, and such a note is no lost start.
// load() leaves the same note, with no method in it, while an installed part's DLL is being loaded.
// closing takes them: it runs by itself at exit and ExitProcess; a program that ends in order by TerminateProcess, or gives up an open that still runs,
// calls it itself (PushCoreApi.ending)
void closing();
inline constexpr uint32_t kSteady = 120;   // pictures: about 2 s at 2X from 30 FPS (PushFlow's own rule, PushFlowBackend.cpp)
class Start {
public:
    Start() = default;
    Start(const Part& part, std::string method, On on) : part_(&part), method_(std::move(method)), on_(std::move(on)) {}
    int32_t watch(const std::function<int32_t()>& open);   // "started", then the code that may not come back
    bool waits() const { return waits_; }                  // no word yet
    const std::string& method() const { return method_; }
    bool steady() { return waits_ && ++pictures_ == kSteady; }   // one more picture: it is enough now
    void passed(const std::string& on) { tell("passed", on); }   // on: what the method says it runs on (PmState.version)
    void failed(const std::string& why) { tell("failed", why); }
    void none() { tell(nullptr, {}); }                     // nothing is known of it
private:
    void tell(const char* state, const std::string& why);
    const Part* part_ = nullptr;
    std::string method_;
    On on_;
    uint32_t pictures_ = 0;
    bool waits_ = false;
};
class Open {
public:
    Open(const char* part, const char* method) : id_(part), method_(method) {}
    Open(const Part& part, const char* method) : given_(&part), method_(method) {}   // a part of the caller's own (tests)
    ~Open() { close(); }
    Open(const Open&) = delete;
    Open& operator=(const Open&) = delete;

    int32_t open(const PmOpen& what);   // PM_FAILED with why() set when the part is not there either
    void close(bool abandon = false);
    explicit operator bool() const { return handle_ != nullptr; }
    const std::string& why() const { return why_; }

    // the calls of method_abi.h on the open handle; a step the method lacks, or nothing open, answers PM_FAILED (reports: 0, {})
    int32_t poll(uint32_t waitMs) { return ask(&PmMethod::poll, waitMs); }
    int32_t admits(uint32_t w, uint32_t h) { return ask(&PmMethod::admits, w, h); }
    int32_t set(uint32_t what, double value) { return ask(&PmMethod::set, what, value); }
    int32_t recordIn(const PmStep& s) { return ask(&PmMethod::recordIn, &s); }
    int32_t recordBox(const PmStep& s) { return ask(&PmMethod::recordBox, &s); }
    int32_t run(const PmStep& s, uint64_t* ticket = nullptr) { return ask(&PmMethod::run, &s, ticket); }
    int32_t join(uint64_t ticket) { return ask(&PmMethod::join, ticket); }
    int32_t slotState(uint32_t slot) { return ask(&PmMethod::slotState, slot); }
    int32_t recordOut(const PmStep& s);
    int32_t submitted() { return ask(&PmMethod::submitted); }
    int32_t reset() { return ask(&PmMethod::reset); }
    PmState state() const;
    std::vector<PmItem> report() const;

private:
    template <class... P, class... A> int32_t ask(int32_t (*PmMethod::*step)(void*, P...), A... a) const {
        return handle_ && call_.*step ? (call_.*step)(handle_, a...) : PM_FAILED;
    }
    const char* id_ = nullptr;
    const Part* given_ = nullptr;
    const char* method_;
    PmMethod call_{};
    void* handle_ = nullptr;
    Start start_;
    std::string why_;
};

// a PmOpen / PmStep with its size filled in
inline PmOpen openOf(ID3D12Device* device, ID3D12CommandQueue* queue) { PmOpen o{}; o.size = sizeof o; o.device = device; o.queue = queue; return o; }
inline PmStep stepOf(ID3D12GraphicsCommandList* list = nullptr) { PmStep s{}; s.size = sizeof s; s.list = list; return s; }
inline PmStep boxOf(ID3D12GraphicsCommandList* list, ID3D12Resource* picture, uint32_t parity, const D3D12_BOX& box) { PmStep s = stepOf(list); s.in[PM_IN_CURRENT] = picture; s.parity = parity; s.box = box; return s; }

}  // namespace pushmpc::parts
