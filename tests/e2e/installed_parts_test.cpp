// Module "installed": the core's look at the install record (engine/src/installed_parts.h) on a made-up install with its own bytes: what the
// record names is taken whatever it holds, anything else is not, and players that ended while they were starting a part count at the next start: one is let go, two in a row refuse what was starting.
#include "engine/src/installed_parts.h"
#include "platform/gpu/adapter.h"
#include "platform/os/file_hash.h"
#include "pushmpc/pm_data_root.h"
#include "veyra/RuntimePaths.h"
#include "logic/components/components.h"   // Save: the one writer
#include "../contract/logic_test.h"
#include <fstream>

LOGIC_MODULE(installed) {
    using namespace pm::components;
    namespace parts = pushmpc::installed;
    const fs::path root = fs::temp_directory_path() / ("pm-installed-" + std::to_string(GetCurrentProcessId())), dll = root / "runtime/runtime_local/intel/experimental/libxess.dll", own = root / "core-part/part.dll";
    const auto put = [](const fs::path& p, const char* bytes) { fs::create_directories(p.parent_path()); std::ofstream(p, std::ios::binary | std::ios::trunc) << bytes; };
    const auto file = [&](const fs::path& p) { return File{ p.lexically_relative(root).generic_string(), uint64_t(fs::file_size(p)), pm::FileHash(p), {} }; };
    put(dll, "a newer release"); put(own, "the core's own part");
    State s;
    s["core"].version = "1.0"; s["xess"].Set(Status::Installed, By::Auto, ""); s["xess"].version = "9.9"; s["xess"].files = { file(dll) };
    s["core-part"].Set(Status::Installed, By::Auto, ""); s["core-part"].files = { file(own) };
    CHECK(Save(root, s));
    const auto look = [&](const char* part, const fs::path& at) { return std::to_string(int(parts::One(part, at, parts::Look::Sizes).use)) + std::to_string(int(parts::One(part, at, parts::Look::Bytes).use)); };   // Use: 0 yes, 1 missing, 3 refused, 4 foreign
    for (const char* end : { "runtime", "runtime\\" }) {   // a host may write its folder either way
        veyra::runtime::setApplicationRootOverride(root / end);
        CHECK_EQ(std::string(end) + ": " + look("xess", veyra::runtime::localDataDirectory() / L"intel" / L"experimental" / L"libxess.dll") + " " + look("xess", {}) + " " + look("core-part", own) + " " + look("xess", own) + " " + parts::Version("xess"),
                 std::string(end) + ": 00 00 00 44 9.9");
        CHECK(fs::equivalent(parts::FileOf("xess", "LIBXESS.DLL"), dll));
    }
    std::string driver = "0"; for (const pm::GpuAdapter& a : pm::GpuAdapters()) driver = pm::DriverText(a.driver);
    struct Said { const char *process, *state, *driver, *method = "XessSr"; };   // pid 4 never has the start time 1 to 3: those players are gone
    const auto notes = [&](std::initializer_list<Said> l) {
        std::vector<fs::path> at; std::string date = "2026-01-01T00:00:00Z";
        for (const Said& n : l) { date[18]++; at.push_back(NotePath(pm::DataRoot(), { "xess", n.process, "", n.method })); CHECK(WriteNote(pm::DataRoot(), { "xess", n.process, n.state, n.method, FilesId(s["xess"]), "1.0", n.driver, date, "" })); }
        std::string r = look("xess", {}); for (const auto& [method, why] : parts::Ask("xess", {}, parts::Look::Sizes).refused) r += " without " + method; for (const fs::path& p : at) fs::remove(p);
        return r;
    };
    const char* here = driver.c_str();
    CHECK_EQ(notes({ { "4-1", kStarted, here } }), std::string("00"));                                                                    // one lost start
    CHECK_EQ(notes({ { "4-1", kStarted, here }, { "4-2", kStarted, here } }), std::string("00 without XessSr"));                          // two: that method, the part stays
    CHECK_EQ(notes({ { "4-1", kStarted, here }, { "4-2", kPassed, here }, { "4-3", kStarted, here } }), std::string("00"));               // a clean one between
    CHECK_EQ(notes({ { "4-1", kFailed, here }, { "4-2", kFailed, here } }), std::string("00"));                                           // it came back and said no
    CHECK_EQ(notes({ { "4-1", kStarted, "0.0.0.1" }, { "4-2", kStarted, "0.0.0.1" } }), std::string("00"));                               // another driver
    CHECK_EQ(notes({ { "4-1", kStarted, here, "" }, { "4-2", kStarted, here, "" } }), std::string("33"));                                 // lost while the part itself was loading
    put(dll, "another release"); CHECK_EQ("same size, other bytes " + look("xess", {}), std::string("same size, other bytes 04"));
    put(dll, "a newer"); CHECK_EQ("half a file " + look("xess", {}), std::string("half a file 44"));
    fs::remove(RecordFile(root)); fs::remove(RecordFile(root, ".bak")); CHECK_EQ("no record " + look("xess", {}), std::string("no record 11"));
    veyra::runtime::setApplicationRootOverride({}); fs::remove_all(root);
}
