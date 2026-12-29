// Module "selftest": the check macros themselves. A true check counts and passes; a false one counts as a failure
// (on a private, silent counter, so the run stays green and prints no FAIL line).
#include "logic_test.h"
#include "platform/store/own_root.h"

#ifdef _WIN32
#include "platform/display/hdr_host.h"
// However the suite was started (tests/support/own_world.cpp, scripts/run-tests.py): not the user's settings, and no screen of this PC for the pin to act on
LOGIC_MODULE(own_world) {
    CHECK(pm::Root() != pm::names::kRegRoot && !pm_env_wstr(L"PUSHMPC_DATA_DIR").empty());
    int screens = -1;
    CHECK(!pm::hdr::WinHostSource().tier);   // and no driver
    pm::hdr::WinPinSource().screens([&](std::vector<pm::display::DisplayFacts> facts, const pm::hdr::PinOs& os) { screens = int(facts.size() + os.profiles().size()); });
    CHECK_EQ(screens, 0);
}
#endif

LOGIC_MODULE(selftest) {
    logic_test::Counts probe;
    probe.silent = true;
    logic_test::Report(probe, true, "true", __FILE__, __LINE__);
    CHECK_EQ(probe.checks, 1);
    CHECK_EQ(probe.failed, 0);
    logic_test::Report(probe, 1 + 1 == 3, "1 + 1 == 3", __FILE__, __LINE__);
    CHECK_EQ(probe.checks, 2);
    CHECK_EQ(probe.failed, 1);
    logic_test::Skip(probe, "x", 3);   // checks that cannot run here: counted as skipped, neither run nor failed
    CHECK_EQ(probe.skipped, 3);
    CHECK_EQ(probe.checks + probe.failed, 3);
    // the scratch registry root (own_root.h): a key made inside it is gone after its scope, the old root is back
    const std::wstring was = pm::Root(); std::wstring root; HKEY k = nullptr;
    { pm::test::OwnRoot s(L"self"); root = s.root; if (RegCreateKeyExW(HKEY_CURRENT_USER, (root + L"\\x").c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) == ERROR_SUCCESS) RegCloseKey(k); }
    const bool gone = RegOpenKeyExW(HKEY_CURRENT_USER, root.c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS;
    if (!gone) { RegCloseKey(k); RegDeleteTreeW(HKEY_CURRENT_USER, root.c_str()); }   // a failed cleanup leaves nothing behind
    CHECK(gone && pm::Root() == was);
}
