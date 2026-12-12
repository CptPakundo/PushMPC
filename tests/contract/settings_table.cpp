// Module "settings_table": the settings table (schema/settings.json -> logic/settings/settings_table.h) equals today's
// pm::Settings. BindAll compiles only with one row per struct member; from a poisoned struct (every member off its default:
// Diffs == kCount proves each row reaches its member) the table's defaults give back Settings{} exactly. Negative control:
// one changed member is exactly one difference.
#include "logic_test.h"
#include "../../logic/settings/settings.h"
#include "logic/settings/stored.h"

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
    // the stored reader takes its defaults and limits from the table it is given: one changed default and one changed limit are seen
    st::Desc t[st::kCount];
    std::copy(std::begin(st::kTable), std::end(st::kTable), t);
    const auto read = [&](const char* key, const wchar_t* w, const st::Desc* table) { return pm::stored::Read([&](const char* n) { return pm::stored::Value{ std::string_view(n) == key ? w : L"" }; }, table); };
    CHECK(read("", L"", t) == def && read("Smoother", L"16", t).smoother == 16);
    t[1].def = "Off"; t[1].hi = 15;
    CHECK(read("", L"", t).smoother == pm::kOff && read("Smoother", L"16", t).smoother == pm::kOff);
    // 1 is 1x, Off, for frame generation alone: Sharper has a level 1
    CHECK(read("Smoother", L"1", st::kTable).smoother == pm::kOff && read("Sharper", L"1", st::kTable).sharper == 1 && pm::ParseChoice(st::kWords_sharper, L"1", 1, 4, pm::kAuto) == 1);
    // a word only a settings file takes (Upscaler Off) reaches neither the registry's reader nor an option, which looks in the word list
    CHECK(read("Upscaler", L"Off", st::kTable).upscaler == pm::Upscaler::Auto && pm::FromWord(st::kWords_upscaler, L"off", pm::Upscaler::Auto) == pm::Upscaler::Auto);
}
