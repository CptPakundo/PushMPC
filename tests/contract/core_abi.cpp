// Module "core_abi": how two separately updated sides share structs and agree on a version (engine/include/pushmpc/abi_rules.h), and what the one
// loader makes of a core's table (platform/core/loader.h TakeTable). The stub suites of every route load real DLLs of the same kinds.
#include "logic_test.h"
#include "platform/core/loader.h"
#include "platform/core/player_core.h"
#include <chrono>

namespace {
PushCoreApi gTable;
uint32_t gAsked = 0;
const PushCoreApi* Give(uint32_t callerNow) { gAsked = callerNow; return callerNow >= gTable.oldest ? &gTable : nullptr; }   // as a core answers: null below its oldest
const PushCoreApi* GiveAlways(uint32_t) { return &gTable; }
// every function of the table set to something that is not null (never called)
void Fill(uint32_t size, uint16_t now, uint16_t oldest)
{
    gTable = {}; gTable.structSize = size; gTable.now = now; gTable.oldest = oldest;
    for (size_t at = offsetof(PushCoreApi, open); at + sizeof(void*) <= sizeof gTable; at += sizeof(void*)) { void* f = reinterpret_cast<void*>(&Give); std::memcpy(reinterpret_cast<char*>(&gTable) + at, &f, sizeof f); }
}
struct Short { uint32_t structSize, a; };
struct Long { uint32_t structSize, a, b, c; };
}  // namespace

LOGIC_MODULE(core_abi)
{
    // two ranges: the lower `now`, when it is not below either `oldest`; the same from both sides
    struct { uint32_t nowA, oldestA, nowB, oldestB, want; const char* what; } const kRanges[] = {
        { 2, 1, 2, 1, 2, "the same" }, { 2, 1, 1, 1, 1, "an older core" }, { 2, 1, 3, 1, 2, "a newer core" }, { 2, 1, 9, 2, 2, "a much newer core that still takes 2" },
        { 2, 1, 4, 3, 0, "a core that takes nothing older than 3" }, { 4, 3, 2, 1, 0, "a module that takes nothing older than 3" }, { 2, 1, 1, 2, 0, "a range upside down" }, { 2, 1, 0, 0, 0, "no numbers" } };
    for (const auto& r : kRanges) CHECK_MSG(pmAgree(r.nowA, r.oldestA, r.nowB, r.oldestB) == r.want && pmAgree(r.nowB, r.oldestB, r.nowA, r.oldestA) == r.want, "%s", r.what);

    // a struct given to a caller: no byte past its size, the size as it was; one taken from a caller: the rest 0
    const Long mine{ sizeof(Long), 11, 12, 13 };
    struct { Short s; uint32_t guard; } shorter{ { sizeof(Short), 0 }, 0xCDCDCDCD };
    pmGive(&shorter, &mine, sizeof mine);
    CHECK_MSG(shorter.guard == 0xCDCDCDCD && shorter.s.structSize == sizeof(Short) && shorter.s.a == 11, "a guard word behind a shorter struct");
    Long longer{ sizeof(Long), 0, 0, 77 }; const Short old{ sizeof(Short), 21 };
    pmGive(&longer, &old, sizeof old);
    CHECK_MSG(longer.structSize == sizeof(Long) && longer.a == 21 && longer.c == 77, "a longer struct keeps what an older core does not know");
    Long in{ 9, 9, 9, 9 }; pmTake(&in, sizeof in, &old);
    CHECK_MSG(in.a == 21 && in.b == 0 && in.c == 0, "a shorter struct taken: the rest is 0");
    Short less{}; pmTake(&less, sizeof less, &mine); CHECK(less.a == 11);
    pmTake(&in, sizeof in, nullptr); CHECK(in.structSize == 0 && in.a == 0);
    Long unsaid{ 0, 5, 5, 5 }; pmGive(&unsaid, &mine, sizeof mine); CHECK_MSG(unsaid.a == 5, "a caller that states no size gets nothing");
    // an array: the caller's element size is the step, and each element says it
    uint32_t words[7]; std::memset(words, 0xCD, sizeof words);
    for (uint32_t i = 0; i < 3; ++i) pmGiveAt(words, sizeof(Short), i, &mine, sizeof mine);
    CHECK_MSG(words[0] == 8 && words[1] == 11 && words[2] == 8 && words[3] == 11 && words[4] == 8 && words[5] == 11 && words[6] == 0xCDCDCDCD, "an array of a shorter element");

    // the table: an older core's optional functions read as null, a newer one's tail is not read, a range that does not meet is refused in words
    constexpr uint32_t kFirst = offsetof(PushCoreApi, prewarm);
    PushCoreApi api;
    const auto says = [&](PushCoreGetApiFn f, const char* words, uint32_t now = PUSHCORE_NOW, uint32_t oldest = PUSHCORE_OLDEST) {
        const std::string why = pm::TakeTable(f, api, now, oldest);
        return *words ? why.find(words) != std::string::npos && !api.open : why.empty() && api.open && api.selfTest;
    };
    Fill(kFirst, 1, 1); CHECK_MSG(says(Give, "") && !api.prewarm && !api.ending && gAsked == PUSHCORE_NOW, "an older core is loaded");
    Fill(sizeof gTable + 64, PUSHCORE_NOW + 1, 1); CHECK_MSG(says(Give, "") && api.ending, "a newer core is loaded");
    Fill(offsetof(PushCoreApi, ending), 2, 1); CHECK_MSG(says(Give, "") && api.testOptions && !api.ending, "a core of 2 is loaded, without `ending`");
    Fill(sizeof gTable, PUSHCORE_NOW + 2, PUSHCORE_NOW + 1);
    CHECK_MSG(says(Give, "this player module is too old") && says(GiveAlways, "this player module is too old"), "a core that takes nothing this old is refused in words");
    Fill(kFirst, 1, 1); CHECK_MSG(says(Give, "core is too old", 4, 3), "a core below the module's oldest is refused in words");
    Fill(sizeof gTable, 1, 2); CHECK_MSG(says(Give, "make no sense"), "a range upside down is refused in words");
    Fill(sizeof gTable, PUSHCORE_NOW, 1); gTable.stats = nullptr; CHECK_MSG(says(Give, "a part of its interface is missing"), "a table with a hole is refused in words");
    Fill(offsetof(PushCoreApi, selfTest), 1, 1); CHECK_MSG(pm::TakeTable(Give, api).empty() && api.hdrCurvePresets && !api.selfTest, "a core without its self-test is loaded: the updater has its own answer for it");
    Fill(offsetof(PushCoreApi, hdrCurvePresets), 1, 1); CHECK_MSG(says(Give, "a part of its interface is missing"), "a table that ends early is refused in words");
    CHECK(says(nullptr, "it has no interface"));

    // the mark `moving`: of the core or of a part it requires, not of any other part; no record = not asked
    namespace pc = pm::components;
    const pc::fs::path root = pc::fs::temp_directory_path() / ("pm-core-moves-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const pc::fs::path core = root / "core" / "pushcore.dll";
    pc::fs::create_directories(root); CHECK(!pm::CoreMoves(core));
    const struct { const char* part; bool moving, refused; } kMoves[] = { { "core", true, true }, { "runtime", true, true }, { "filter", true, false }, { "xess", true, false }, { "runtime", false, false } };
    for (const auto& m : kMoves) {
        pc::State s; s["core"] = s["runtime"] = pc::Record(pc::Status::Installed, pc::By::Auto); s[m.part] = pc::Record(pc::Status::Installed, pc::By::Auto); s[m.part].moving = m.moving;
        std::ofstream(pc::RecordFile(root), std::ios::binary) << pc::StateText(s);
        CHECK_MSG(pm::CoreMoves(core) == m.refused, "%s, its files %s", m.part, m.moving ? "being exchanged" : "in place");
    }
#ifdef _WIN32
    // a player module: files being exchanged start the updater (a stand-in here), also when the cut exchange left no file; a missing core does not
    static int started; const auto end = [] { ++started; };
    for (const bool moving : { true, false }) {
        pc::State s; s["core"] = s["runtime"] = pc::Record(pc::Status::Installed, pc::By::Auto); s["runtime"].moving = moving; started = 0;
        std::ofstream(pc::RecordFile(root), std::ios::binary) << pc::StateText(s);
        const pm::Core c = pm::LoadPlayerCore(core.wstring(), L"", end);
        CHECK_MSG(!c && c.fault == (moving ? pm::Core::Fault::Moving : pm::Core::Fault::Missing) && started == int(moving), "no file, the runtime's files %s", moving ? "being exchanged" : "in place");
    }
#endif
    std::error_code none; pc::fs::remove_all(root, none);
}
