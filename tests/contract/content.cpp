// Module "content": ContentDetect's classifier + tracker (logic/content/content_detect.h) replayed on measured feature traces,
// the table tests/data/content_trace.txt (window features measured on a labelled library, anonymised; grammar in its head),
// read through tests/row_table.h strictly: a row is exactly id, class, time, cut, the features and the reference tracker's
// decision (a missing column, a bad cell or one too many: a bad row).
#include "logic_test.h"
#include "../row_table.h"
#include <vector>
#include "../../logic/content/content_detect.h"

using namespace pushmpc::content;

namespace {
struct TraceRow { int id, cls; double t; int cut; double f[kFeatureCount]; int expect; };
// bad = the rows that are not a full row of numbers (firstBad: the first one's file:line and why)
std::vector<TraceRow> ReadTrace(int& bad, std::string& firstBad) {
    std::vector<TraceRow> rows; bad = 0;
    const std::string table = rows::Table("content_trace.txt");
    const int n = rows::Lines(table, [&](const std::string& line, int at) {
        rows::Cells in(line); TraceRow r{}; double id = 0, cls = 0, cut = 0, expect = 0; std::string more;
        in >> id >> cls >> r.t >> cut;
        for (double& x : r.f) in >> x;
        in >> expect;
        if (in.Next(more)) in.Mark("one column too many");
        if (!in.bad.empty()) { if (!bad++) firstBad = table + ":" + std::to_string(at) + " " + in.bad; return; }
        r.id = int(id); r.cls = int(cls); r.cut = int(cut); r.expect = int(expect);
        rows.push_back(r);
    });
    if (n < 0) { bad = 1; firstBad = table + ": no table"; }
    return rows;
}
}  // namespace

LOGIC_MODULE(content) {
    int rows = 0, same = 0, traces = 0, right = 0, decided = 0, bad = 0; std::string firstBad;
    ContentDetector d; int cur = -1;
    for (const TraceRow& r : ReadTrace(bad, firstBad)) {
        if (r.id != cur) { d.Reset(); cur = r.id; ++traces; }
        float x[kFeatureCount]; for (int i = 0; i < kFeatureCount; ++i) x[i] = float(r.f[i]);
        d.Classify(x, r.t, r.cut);
        ++rows; same += d.Current().cls == r.expect;
        if (d.Current().cls != kUnknown) { ++decided; right += d.Current().cls == r.cls; }
    }
    char buf[200];
    std::snprintf(buf, sizeof buf, "%d traces, %d rows: %d same decisions; decided rows right %d of %d", traces, rows, same, right, decided);
    std::printf("  content replay: %s\n", buf);
    const std::string detail = bad ? std::string(buf) + "; " + std::to_string(bad) + " bad row(s), the first at " + firstBad : std::string(buf);
    logic_test::Report(lt_counts_, rows > 0 && bad == 0 && same >= rows * 97 / 100, "replay: C++ classifier + tracker = reference decisions on measured traces (>= 97 % of rows)", __FILE__, __LINE__, detail);
    logic_test::Report(lt_counts_, decided > 0 && right >= decided * 80 / 100, "replay: decided class right on >= 80 % of rows (a consistency check: the shipped model was trained on these titles; held-out accuracy is measured offline)", __FILE__, __LINE__, detail);
}
