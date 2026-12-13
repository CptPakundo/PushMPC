// Module "components": contract of the component manager's engine (logic/components/components.h) on a temp root: the install-state
// store's one writer (.new -> file, previous kept as .bak), the provisioning plan read back through it, and the plan as Setup reads
// it (PlanJson, the updater's --components plan --json; AdapterFacts its --gpu). No registry, no LOCALAPPDATA, no install folder.
#include "logic_test.h"
#include "../../logic/components/components.h"
#include <chrono>
#include <cstring>
#include <fstream>
#include <sstream>

using namespace pm::components;

namespace {
std::string ReadFile(const fs::path& p) { std::ifstream s(p, std::ios::binary); std::stringstream b; b << s.rdbuf(); return s ? b.str() : "-"; }
Facts Adapter(const wchar_t* g, const char* package, const char* off) {
    Facts f; f.package = package; AdapterFacts(g, f);
    if (*off) f.unlocksOff.emplace_back(off);
    return f;
}
std::string Ids(const std::vector<Action>& v) {
    std::string s;
    for (const Action& a : v) s += (s.empty() ? "" : " ") + std::string(kCatalogue[a.row].id);
    return s;
}
}  // namespace

LOGIC_MODULE(components)
{
    const fs::path root = fs::temp_directory_path() / ("pm-components-contract-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    // the store: two saves -> the file holds the second, .bak the first, no .new left; Load reads back what was saved
    const State one = { { "xess", { Status::Installed, By::Auto, "applies here" } } }, two = { { "xess", { Status::Removed, By::User, "the user's uncheck" } } };
    CHECK(Save(root, one) && Save(root, two));
    bool ok = false; const State back = Load(root, &ok);
    CHECK(ok && ReadFile(root / kStateFile) == StateText(two) && ReadFile(fs::path(root / kStateFile).concat(".bak")) == StateText(one) && !fs::exists(fs::path(root / kStateFile).concat(".new")));
    CHECK(back.size() == 1 && back.at("xess").status == Status::Removed && back.at("xess").by == By::User && back.at("xess").why == "the user's uncheck");

    // the plan, its state read back from the store on the temp root: label, adapter, package, unlock off, removed-by-user id | wanted rows
    struct Case { const char* label; const wchar_t* gpu; const char* package; const char* off; const char* removed; const char* want; };
    const Case cases[] = {
        { "not removed: A770 wants XeSS and HelixSR FG", L"8086:56A0:Intel(R) Arc(TM) A770 Graphics", "AMD", "", "", "runtime core filter xess helixsr-fg fsr-sdk" },
        { "removed by user: A770, xess removed -> no xess", L"8086:56A0:Intel(R) Arc(TM) A770 Graphics", "AMD", "", "xess", "runtime core filter helixsr-fg fsr-sdk" },
        { "off in any case: A770, HELIXFG (PUSHMPC_DISABLE_HELIXFG) -> no HelixSR FG", L"8086:56A0:Intel(R) Arc(TM) A770 Graphics", "AMD", "HELIXFG", "", "runtime core filter xess fsr-sdk" },
    };
    for (const Case& k : cases) {
        State s; if (*k.removed) s[k.removed] = { Status::Removed, By::User, "" };
        CHECK(Save(root, s));
        const std::string got = Ids(PlanProvision(Adapter(k.gpu, k.package, k.off), Load(root)).want);
        CHECK_EQ(got == k.want ? std::string() : std::string(k.label) + " got " + got, std::string());
    }
    std::error_code ec; fs::remove_all(root, ec);

    // the plan Setup reads: a GTX 1660 (TU116) on the NVIDIA package wants the DLSS-G port under its chip's unlock; a malformed --gpu is refused
    const Facts gtx = Adapter(L"10DE:2184:NVIDIA GeForce GTX 1660", "NVIDIA", "");
    const std::string js = PlanJson(gtx, PlanProvision(gtx, {}));
    CHECK(js.find("{\"id\": \"dlssg-port\", \"install\": true, \"source\": \"pin:dlssg-port-pin.json#zip\", \"unlock\": \"TuringDlssg\", \"why\": \"applies here\"}") != std::string::npos);
    pm::JValue v; std::string err;
    CHECK(pm::JsonParse(js, v, err) && v.get("want") && v.get("skipped") && v.get("want")->a.size() + v.get("skipped")->a.size() == std::size(kCatalogue));
    Facts bad;
    CHECK(!AdapterFacts(L"10DE", bad) && !AdapterFacts(L"10DE:zz:x", bad) && AdapterFacts(L"10DE:2184:a:b", bad) && bad.name == L"a:b");
}
