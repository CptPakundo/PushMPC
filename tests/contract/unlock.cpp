// Module "unlock" (engine/include/pushmpc/unlocks.h, rules logic/unlock/selftest_guard.h): the unlock decision and the hardware rules (pure), then
// the self-test store and its crash guard on a scratch registry root (never the user's settings): the guard's owner record, the 12-08 migration
// of the old crash reason, and the community DLSS-G port's self-test keyed by port version (P340).
#include <cstring>
#include <format>
#include "logic_test.h"
#include "platform/store/own_root.h"
#include "../../engine/include/pushmpc/unlocks.h"

LOGIC_MODULE(unlock) {
    using namespace pmu; namespace pu = pm::unlock;
    // the guard's owner record and its rules: none / another key starts, a live owner waits, a gone owner or none = crash
    const pu::GuardOwner gMe{ L"k", 42, 7 }, gBack = pu::ParseOwner(pu::FormatOwner(gMe)), gOld = pu::ParseOwner(L"k");
    CHECK(gBack.key == L"k" && gBack.pid == 42 && gBack.start == 7 && gOld.pid == 0 && pu::DecideGuard({}, L"k", false) == pu::GuardStep::Start
          && pu::DecideGuard({ L"x", 1, 1 }, L"k", true) == pu::GuardStep::Start && pu::DecideGuard(gMe, L"k", true) == pu::GuardStep::Wait
          && pu::DecideGuard(gMe, L"k", false) == pu::GuardStep::Crash && pu::DecideGuard(gOld, L"k", true) == pu::GuardStep::Crash);
    // the decision (pure): eligibility, the switch and the self-test's result -> use it, test it, and words its reason holds
    SelfTest none, pass, fail; pass.known = fail.known = pass.passed = true; fail.reason = L"output black";
    const struct { const char* id; Unlock u; UnlockMode mode; const wchar_t* notFor; const SelfTest& t; const wchar_t* source; bool on, test; const wchar_t* says; } kDecide[] = {
        { "auto, no result", Unlock::Gtx16Vsr, UnlockMode::Auto, L"", none, L"", false, true, L"" },   // notFor "": eligible
        { "auto, passed", Unlock::Gtx16Vsr, UnlockMode::Auto, L"", pass, L"", true, false, L"" },
        { "auto, failed", Unlock::Gtx16Vsr, UnlockMode::Auto, L"", fail, L"", false, false, L"output black" },
        { "switched off after a pass", Unlock::Gtx16Vsr, UnlockMode::Off, L"", pass, L"PUSHMPC_DISABLE_GTX16VSR=1", false, false, L"PUSHMPC_DISABLE_GTX16VSR" },
        { "forced on after a failed test", Unlock::Gtx16Vsr, UnlockMode::On, L"", fail, L"", true, false, L"FAILED" },
        { "not for this GPU", Unlock::ZludaVsr, UnlockMode::Auto, L"needs an RX 7000 or RX 9000", pass, L"", false, false, L"needs an RX 7000" } };
    for (const auto& r : kDecide) {
        const UnlockDecision d = DecideUnlock(r.u, r.mode, !*r.notFor, r.notFor, r.t, false, r.source);
        const std::string got = std::format("{}: on {} test {} says {}", r.id, d.on, d.runSelfTest, d.why.find(r.says) != std::wstring::npos),
                          want = std::format("{}: on {} test {} says true", r.id, r.on, r.test);
        CHECK_EQ(got, want);
    }
    // HLX FSR 4 follows its self-test, not the card's name (C6a): the family says which network is tried (2 Full, 1 Lite, 0 never)
    const auto wide = [](const char* s) { return std::wstring(s, s + std::strlen(s)); };
    const struct { uint32_t vendor; const char* name; uint32_t family; int passed; } kHlx[] = {
        { 0x1002, "AMD Radeon RX 580", pm::kAmdOther, 2 }, { 0x1002, "AMD Radeon RX 640", pm::kAmdOther, 2 }, { 0x1002, "AMD Radeon RX 5700 XT", pm::kRdna1, 2 },
        { 0x10DE, "NVIDIA GeForce GTX 1060", pm::kGtx, 1 }, { 0x1002, "AMD Radeon RX 7900 XTX", pm::kRdna3, 0 }, { 0x10DE, "NVIDIA GeForce RTX 5090", pm::kRtx50, 0 },
        { 0x8086, "Intel(R) Arc(TM) B580 Graphics", pm::kIntel, 0 } };
    for (const auto& r : kHlx) {
        const uint32_t family = pm::FamilyOf(r.vendor, wide(r.name));
        const auto level = [&](const SelfTest& t) { return pm::HlxFsr4Of(family) * int(DecideUnlock(Unlock::HlxFsr4, UnlockMode::Auto, true, L"", t).on); };
        const std::string got = std::format("{}: family {} passed {} failed {}", r.name, family, level(pass), level(fail)),
                          want = std::format("{}: family {} passed {} failed 0", r.name, r.family, r.passed);
        CHECK_EQ(got, want);
    }
    // GTX 16 by device id and by name, and NVIDIA's optical-flow unit (every RTX, TU116, not TU117 or Pascal)
    const struct { uint32_t vendor, device; const char* name; bool rtx, tu116, tu117, gtx16, nvofa; } kChipRows[] = {
        { 0x10DE, 0x2182, "", false, true, false, true, true },                              // GTX 1660 Ti
        { 0x10DE, 0x1F82, "", false, false, true, true, false },                             // GTX 1650
        { 0x10DE, 0x2684, "", true, false, false, false, true },                             // RTX 4090
        { 0x10DE, 0x0000, "NVIDIA GeForce GTX 1660 Ti", false, false, false, true, true },   // a device id the table lacks
        { 0x10DE, 0x1B80, "GTX 1080", false, false, false, false, false },
        { 0x1002, 0x2182, "GTX 1660 Ti", false, false, false, false, false } };              // another vendor
    for (const auto& r : kChipRows) {
        const std::wstring n = wide(r.name);
        const std::string got = std::format("{:04X}:{:04X} {}: {} {} {} {}", r.vendor, r.device, r.name, IsTu116(r.vendor, r.device), IsTu117(r.vendor, r.device), IsGtx16(r.vendor, r.device, n), HasNvofa(r.vendor, r.device, r.rtx, n)),
                          want = std::format("{:04X}:{:04X} {}: {} {} {} {}", r.vendor, r.device, r.name, r.tu116, r.tu117, r.gtx16, r.nvofa);
        CHECK_EQ(got, want);
    }
    CHECK(EnvName(Unlock::Gtx16Vsr) == L"PUSHMPC_DISABLE_GTX16VSR" && EnvName(Unlock::SubtitleHoldAuto) == L"PUSHMPC_DISABLE_SUBTITLEHOLDAUTO");
    CHECK(ZludaEligibleFamily(pm::kRdna4) && ZludaEligibleFamily(pm::kRdna3) && !ZludaEligibleFamily(pm::kRdna2) && !ZludaEligibleFamily(pm::kRtx50));
    // the core's reader of the DLSS-G port column (Setup's: tests/setup_family_test.ps1): GTX 1650, 1660, RTX 2070, 3090, 4090, GTX 1080
    const struct { uint32_t device, family; Unlock port; } kPorts[] = { { 0x1F82, pm::kGtx, Unlock::TuringDlssg }, { 0x2184, pm::kGtx, Unlock::TuringDlssg }, { 0x1E84, pm::kRtx20, Unlock::TuringDlssg }, { 0x2204, pm::kRtx30, Unlock::AmpereDlssg }, { 0x2684, pm::kRtx40, Unlock::Count }, { 0x1B80, pm::kGtx, Unlock::Count } };
    for (const auto& r : kPorts) CHECK_MSG(DlssgPortUnlock(0x10DE, r.device, r.family) == r.port, "DLSS-G port of %04X", r.device);
    const pm::test::OwnRoot scratch(L"unlock");
    // P340: a pass stored by port 0.4.2 (key without a version, as 0.4.2 wrote it) is not reused under 0.4.3, and the decision says why
    const std::wstring ak = SelfTestKey(0x10DE, 0x1E07, L"32.0.15.6094"), k043 = PortSelfTestKey(ak, L"0.4.3");
    WriteSelfTest(Unlock::TuringDlssg, ak, true, L"logic_test 0.4.2");
    const SelfTest old42 = ReadSelfTest(Unlock::TuringDlssg, ak), new43 = ReadSelfTest(Unlock::TuringDlssg, k043);
    const std::wstring drop42 = PortSelfTestDropWhy(new43, ak, L"0.4.3");
    const UnlockDecision p43 = DecideUnlock(Unlock::TuringDlssg, UnlockMode::Auto, true, L"", new43);
    CHECK(old42.known && old42.passed && !new43.known && p43.runSelfTest && !p43.on);
    CHECK(drop42.find(L"older port version") != std::wstring::npos && drop42.find(L"0.4.3") != std::wstring::npos && drop42.find(L"runs again") != std::wstring::npos);
    // the same port version reuses its result, the next version tests again and names both
    WriteSelfTest(Unlock::TuringDlssg, k043, true, L"logic_test 0.4.3");
    const SelfTest same43 = ReadSelfTest(Unlock::TuringDlssg, k043), next44 = ReadSelfTest(Unlock::TuringDlssg, PortSelfTestKey(ak, L"0.4.4"));
    const std::wstring drop43 = PortSelfTestDropWhy(next44, ak, L"0.4.4");
    CHECK(same43.known && same43.passed && PortSelfTestDropWhy(same43, ak, L"0.4.3").empty() && !next44.known
          && drop43.find(L"port version 0.4.3") != std::wstring::npos && drop43.find(L"0.4.4") != std::wstring::npos);
    // another driver whose key starts with the old one is just stale (no port-version note)
    const std::wstring akDrv = SelfTestKey(0x10DE, 0x1E07, L"32.0.15.60941");
    const SelfTest otherDrv = ReadSelfTest(Unlock::TuringDlssg, PortSelfTestKey(akDrv, L"0.4.3"));
    CHECK(!otherDrv.known && PortSelfTestDropWhy(otherDrv, akDrv, L"0.4.3").empty());
    // 12-08: the old crash reason (also two graphs of one process) is cleared once on read and tested again; the new crash reason stands
    WriteSelfTest(Unlock::DmlVfg, ak, false, pu::kOldCrashReason);
    const SelfTest mig1 = ReadSelfTest(Unlock::DmlVfg, ak), mig2 = ReadSelfTest(Unlock::DmlVfg, ak);
    WriteSelfTest(Unlock::DmlVfg, ak, false, pu::kCrashReason);
    const SelfTest mig3 = ReadSelfTest(Unlock::DmlVfg, ak);
    CHECK(!mig1.known && mig1.retest && !mig2.known && !mig2.retest && mig3.known && !mig3.passed);
    // the guard on the store: owner, joined, a close keeps Running, the record clears it once; a gone owner (pid reused) = crash, a live
    // other owner = wait, no record
    const uint32_t me = GetCurrentProcessId(); const uint64_t meS = ProcessStart(me);
    const std::wstring g1 = ak + L":g1", g2 = ak + L":g2", g3 = ak + L":g3", seed3 = pu::FormatOwner({ g3, me, meS });
    const GuardOpened o1 = GuardOpen(Unlock::HelixFg, g1), o1b = GuardOpen(Unlock::HelixFg, g1);
    GuardClose(Unlock::HelixFg, g1);
    const std::wstring run1 = ReadRunning(Unlock::HelixFg); const bool r1 = GuardRecord(Unlock::HelixFg, g1, true, L"logic_test");
    const std::wstring run1b = ReadRunning(Unlock::HelixFg); const GuardOpened o1c = GuardOpen(Unlock::HelixFg, g1);
    const bool r1b = GuardRecord(Unlock::HelixFg, g1, false, L"x");
    WriteRunning(Unlock::HelixFg, pu::FormatOwner({ g2, me, 1 }));
    const GuardOpened o2 = GuardOpen(Unlock::HelixFg, g2); const SelfTest t2 = ReadSelfTest(Unlock::HelixFg, g2); const std::wstring run2 = ReadRunning(Unlock::HelixFg);
    WriteRunning(Unlock::HelixFg, seed3);
    const GuardOpened o3 = GuardOpen(Unlock::HelixFg, g3); const bool r3 = GuardRecord(Unlock::HelixFg, g3, true, L"x");
    GuardClose(Unlock::HelixFg, g3);
    CHECK(o1 == GuardOpened::Owner && o1b == GuardOpened::Joined && run1 == pu::FormatOwner({ g1, me, meS }) && r1 && run1b.empty() && o1c == GuardOpened::Known
          && !r1b && o2 == GuardOpened::Crashed && t2.known && !t2.passed && t2.reason == pu::kCrashReason && run2.empty() && o3 == GuardOpened::Waits && !r3
          && ReadRunning(Unlock::HelixFg) == seed3);
}
