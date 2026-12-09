// Module "settings_table": the settings table (schema/settings.json -> logic/settings/settings_table.h) equals today's
// pm::Settings. BindAll compiles only with one row per struct member; from a poisoned struct (every member off its default:
// Diffs == kCount proves each row reaches its member) the table's defaults give back Settings{} exactly. Negative control:
// one changed member is exactly one difference.
#include "logic_test.h"
#include "../../filter/src/PushMpcSettings.h"
#include "logic/settings/settings_table.h"

LOGIC_MODULE(settings_table) {
    namespace st = pm::settings;
    const pm::Settings def{};
    pm::Settings s{};
    st::BindAll(s);
    CHECK_EQ(int(sizeof st::kTable / sizeof st::kTable[0]), st::kCount);
    st::Poison(s);
    CHECK_EQ(st::Diffs(s, def), st::kCount);
    st::ApplyDefaults(s);
    CHECK_EQ(st::Diffs(s, def), 0);
    CHECK(s == def);
    pm::Settings one{};
    one.osd = pm::OsdMode::Off;
    CHECK_EQ(st::Diffs(one, def), 1);
}
