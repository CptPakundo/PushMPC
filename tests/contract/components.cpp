// Module "components": contract of the component manager's engine (logic/components/components.h) on a temp root: the install-state
// store's one writer (.new -> file, previous kept as .bak) and the provisioning plan read back through it. No registry, no
// LOCALAPPDATA, no install folder. Tool components_plan: the engine's provisioning set per stand-in (CM1 identity against Setup).
#include "logic_test.h"
#include "../../logic/components/components.h"
#include <chrono>
#include <cstring>
#include <fstream>
#include <sstream>

using namespace pm::components;

namespace {
std::string ReadFile(const fs::path& p) { std::ifstream s(p, std::ios::binary); std::stringstream b; b << s.rdbuf(); return s ? b.str() : "-"; }
// "vendor hex:device hex:adapter name" (Setup's PUSHMPC_TEST_GPU form) -> the adapter facts
Facts Adapter(std::string_view g, const std::string& package) {
    Facts f; f.package = package;
    const size_t a = g.find(':'), b = g.find(':', a + 1);
    f.vendor = uint32_t(std::stoul(std::string(g.substr(0, a)), nullptr, 16)); f.device = uint32_t(std::stoul(std::string(g.substr(a + 1, b - a - 1)), nullptr, 16));
    for (char c : g.substr(b + 1)) f.name += wchar_t(c);
    return f;
}
std::string Ids(const std::vector<Action>& v, bool engineOnly = false) {
    std::string s;
    for (const Action& a : v) if (!engineOnly || kCatalogue[a.row].type == Type::Engine) s += (s.empty() ? "" : " ") + std::string(kCatalogue[a.row].id);
    return s;
}
}  // namespace

LOGIC_MODULE(components)
{
    // hlxFg (gpu.json) is the core's helixFgGpu rule (PushCoreGpu.cpp: hardware and not RTX) on every family, while both exist
    std::string tie;
    for (uint32_t fam = 0; fam < std::size(pm::gpu::kFamilies); fam++) if ((FamilyFact(fam, "hlxFg") == "1") == pm::Rtx(fam)) tie += std::to_string(fam) + " ";
    CHECK_EQ(tie, std::string());

    const fs::path root = fs::temp_directory_path() / ("pm-components-contract-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    // the store: two saves -> the file holds the second, .bak the first, no .new left; Load reads back what was saved
    const State one = { { "xess", { Status::Installed, By::Auto, "applies here" } } }, two = { { "xess", { Status::Removed, By::User, "the user's uncheck" } } };
    CHECK(Save(root, one) && Save(root, two));
    bool ok = false; const State back = Load(root, &ok);
    CHECK(ok && ReadFile(root / kStateFile) == StateText(two) && ReadFile(fs::path(root / kStateFile).concat(".bak")) == StateText(one) && !fs::exists(fs::path(root / kStateFile).concat(".new")));
    CHECK(back.size() == 1 && back.at("xess").status == Status::Removed && back.at("xess").by == By::User && back.at("xess").why == "the user's uncheck");

    // the plan, its state read back from the store on the temp root: label, adapter, package, removed-by-user ids | wanted rows
    struct Case { const char* label; const char* gpu; const char* package; const char* removed; const char* want; };
    const Case cases[] = {
        { "not removed: A770 wants XeSS and HelixSR FG", "8086:56A0:Intel(R) Arc(TM) A770 Graphics", "AMD", "", "runtime core filter xess helixsr-fg fsr-sdk" },
        { "removed by user: A770, xess removed -> no xess", "8086:56A0:Intel(R) Arc(TM) A770 Graphics", "AMD", "xess", "runtime core filter helixsr-fg fsr-sdk" },
    };
    for (const Case& k : cases) {
        State s; if (*k.removed) s[k.removed] = { Status::Removed, By::User, "" };
        CHECK(Save(root, s));
        const std::string got = Ids(PlanProvision(Adapter(k.gpu, k.package), Load(root)).want);
        CHECK_EQ(got == k.want ? std::string() : std::string(k.label) + " got " + got, std::string());
    }
    std::error_code ec; fs::remove_all(root, ec);
}

// logic_test --tool components_plan <file>: each line "vendor:device:name|package|unlock,unlock" -> "<line> => <engine rows wanted>"
LOGIC_TOOL(components_plan)
{
    if (argc < 1) { std::printf("usage: logic_test --tool components_plan <stand-ins file>\n"); return 2; }
    std::ifstream in(argv[0]);
    if (!in) { std::printf("components_plan: cannot read %s\n", argv[0]); return 2; }
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        const size_t a = line.find('|'), b = line.find('|', a + 1);
        Facts f = Adapter(line.substr(0, a), line.substr(a + 1, b - a - 1));
        for (std::string_view u : Split(std::string_view(line).substr(b + 1))) {
            for (size_t c; !u.empty(); u.remove_prefix((std::min)(c + 1, u.size()))) { c = (std::min)(u.find(','), u.size()); f.unlocksOff.emplace_back(u.substr(0, c)); }
        }
        std::printf("%s => %s\n", line.c_str(), Ids(PlanProvision(f, {}).want, true).c_str());
    }
    return 0;
}
