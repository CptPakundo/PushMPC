// Module "json": the one JSON reader and writer (logic/json.h) and its numbers (logic/number.h) give the same in a program that took a language
// with a decimal comma (GTK and Qt players do). Plain strtod shows that the language took: with it in the reader, "0.85" was 0.
#include "logic_test.h"
#include "../../base/decimal.h"
#include "../../logic/json.h"
#include <clocale>

LOGIC_MODULE(json) {
    int commas = 0;
    for (const char* language : { "C", "de-DE", "de_DE.UTF-8", "fr_FR.UTF-8", "ru_RU.UTF-8" }) {
        if (!std::setlocale(LC_NUMERIC, language)) continue;   // each system knows some of them
        const bool comma = *language != 'C'; commas += comma; pm::JValue v; std::string err; size_t used = 0;
        CHECK_EQ(std::strtod("0.85", nullptr) == 0.85, !comma);
        CHECK(pm::JsonParse("[0.85, -2.5e3, 7]", v, err) && v.a.size() == 3 && v.a[0].n == 0.85 && v.a[1].n == -2500 && v.a[2].n == 7);
        CHECK_EQ(pm::JsonText(v), std::string("[0.84999999999999998, -2500, 7]"));
        CHECK(pm::ReadNumber(std::string_view(" +2em"), &used) == 2 && used == 3 && pm::ReadNumber(std::string_view("em"), &used) == 0 && used == 0 && pm::ReadNumber(std::string_view("5."), &used) == 5 && used == 2 && pm::ReadNumber(std::wstring_view(L"0,85"), &used) == 0 && used == 1);
        char line[40], all[40]; std::snprintf(line, sizeof line, "%d,%.2f,%s", 3, 0.5, "a,b");
        CHECK_EQ(std::string(line) == "3,0.50,a,b", !comma);
        CHECK(pm::Print(all, sizeof all, "%d,%.2f,%s,%5.1f%%\n", 3, 0.5, "a,b", 2.5) == 18 && all == std::string("3,0.50,a,b,  2.5%\n"));
        CHECK(pm::Print(line, 5, "%.2f,%d", 0.5, 3) == 6 && line == std::string("0.50"));
        CHECK(pm::NumberAfter(std::wstring_view(L"pass; ms4k=2.31"), L"ms4k=") == 2.31 && pm::NumberAfter(std::string_view("pass"), "ms=") == -1);
        // the C files' form of it (base/decimal.h)
        for (const auto& [text, want] : { std::pair{ "59.94", 59.94 }, { "143.998", 143.998 }, { " 23.976023976 x", 23.976023976 }, { "60", 60.0 }, { "-0.5", -0.5 }, { ".5", 0.5 }, { "59,94", 59.0 }, { "", 0.0 }, { "off", 0.0 }, { "-", 0.0 } })
            CHECK_MSG(pm_decimal(text) == want, "pm_decimal(\"%s\") in %s: %g", text, language, pm_decimal(text));
        struct Text { double v; int digits; const char* want; };
        for (const Text& x : { Text{ 60000.0 / 1001, 6, "59.940060" }, { -0.5, 3, "-0.500" }, { 1000.26, 1, "1000.3" }, { 60.0, 0, "60" } }) {
            CHECK_EQ(pm_decimal_text(all, sizeof all, x.digits, x.v), int(strlen(x.want))); CHECK_EQ(std::string(all), std::string(x.want));
        }
        CHECK(pm_decimal_text(line, 4, 2, 0.5) == 4 && line == std::string("0.5"));
        std::setlocale(LC_NUMERIC, "C");
    }
#ifdef _WIN32
    CHECK(commas > 0);   // a Linux runner may have no such language: nothing is shown there
#endif
}
