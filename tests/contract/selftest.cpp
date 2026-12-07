// Module "selftest": the check macros themselves. A true check counts and passes; a false one counts as a failure
// (on a private, silent counter, so the run stays green and prints no FAIL line).
#include "logic_test.h"

LOGIC_MODULE(selftest) {
    logic_test::Counts probe;
    probe.silent = true;
    logic_test::Report(probe, true, "true", __FILE__, __LINE__);
    CHECK_EQ(probe.checks, 1);
    CHECK_EQ(probe.failed, 0);
    logic_test::Report(probe, 1 + 1 == 3, "1 + 1 == 3", __FILE__, __LINE__);
    CHECK_EQ(probe.checks, 2);
    CHECK_EQ(probe.failed, 1);
}
