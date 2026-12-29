// Module "settings_table": the settings table (schema/settings.json -> logic/settings/settings_table.h) equals today's
// pm::Settings. BindAll compiles only with one row per struct member (the rows only Kodi's add-on keeps have none); from a poisoned struct (every member off its default:
// Diffs == kMemberCount proves each row reaches its member) the table's defaults give back Settings{} exactly. Negative control:
// one changed member is exactly one difference.
#include "logic_test.h"
#include "../../logic/settings/settings.h"
#include "logic/settings/stored.h"
#include "logic/settings/unlocks.h"
#include "../../routes/dshow/src/PushMpcShows.h"   // ShowKeyFor
#include "../../logic/auto/policy.h"   // its own number writer
#include "../../logic/auto/caps.h"   // kFgFacts: the plan's method table
#include <cctype>
#include <clocale>
#include <vector>

LOGIC_MODULE(settings_table) {
    namespace st = pm::settings;
    const pm::Settings def{};
    pm::Settings s{};
    st::BindAll(s);
    CHECK_EQ(int(sizeof st::kTable / sizeof st::kTable[0]), st::kCount);
    st::Poison(s);
    CHECK_EQ(st::Diffs(s, def), st::kMemberCount);
    st::ApplyDefaults(s);
    CHECK_EQ(st::Diffs(s, def), 0);
    {   // S36 in play: the create read, then a change: every reader (an open's plan, the OSD) gets the change, never the create-time copy;
        // S37: the open's snapshot is the value Take stored (the owner and the store differed at the open)
        pm::Settings created{}, changed{}; changed.osd = pm::OsdMode::Always;
        pm::InPlay p; p.Take(created); const pm::Settings u = p.Take(changed);
        CHECK(u == changed && p.Now() == changed && p.Read([](const pm::Settings& x) { return x.osd; }) == pm::OsdMode::Always && "S37 open snapshot");
    }
    CHECK(s == def);
    // a setting's number (the readers themselves: json.cpp) reads and writes the same in a program that took a language with a decimal comma (GTK and Qt players do); plain strtod shows that the language took
    for (const char* language : { "C", "de-DE", "de_DE.UTF-8", "fr_FR.UTF-8", "ru_RU.UTF-8" }) {
        if (!std::setlocale(LC_NUMERIC, language)) continue;   // each system knows some of them
        const bool comma = *language != 'C'; float f = 0;
        CHECK_EQ(std::strtod("0.85", nullptr) == 0.85, !comma);
        pm::stored::ReadValue(st::kTable[st::kRow_nrTone], pm::stored::Value{ L"0.85" }, f);
        CHECK(f == 0.85f && pm::DecimalStr(0.85f) == L"0.85" && pm::DecimalStr(0.123f) == L"0.123" && pm::ParseNrUnit(L"0.85") == 0.85f && pm::stored::PlainNumber("-1.5e-3") == -0.0015 && !pm::stored::PlainNumber("0,85"));
        CHECK(pm::policy::detail::num(0.85) == "0.85");
        std::setlocale(LC_NUMERIC, "C");
    }
    // the Auto preset: a stored word replaces the other preset, an empty value keeps it (each word over the default: settings_corpus.ref.txt; an unknown id: policy.cpp S19)
    const auto preset = [](const wchar_t* w, std::string was) { pm::stored::ReadValue(st::kTable[st::kRow_preset], pm::stored::Value{ w }, was, pm::stored::kIni); return was; };
    CHECK(preset(L"Visuals", "smoothness") == "visuals" && preset(L"balanced", "smoothness") == "visuals" && preset(L"", "smoothness") == "smoothness");
    // the animation mode's memory per show: one key per series folder (season folders folded, any case), 16 hex digits
    const std::wstring show = pm::ShowKeyFor(L"media/Show/Season 1/e01.mkv");
    CHECK(show.size() == 16 && show == pm::ShowKeyFor(L"Media/show/season 2/e05.mkv") && show == pm::ShowKeyFor(L"media/Show/S01/e01.mkv") && show == pm::ShowKeyFor(L"media/Show/e09.mkv") && show != pm::ShowKeyFor(L"media/Other/e01.mkv"));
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
    CHECK(pmu::EnvOn(L"1") && pmu::EnvOn(L"Yes") && pmu::EnvOn(L"TRUE") && !pmu::EnvOn(L"0") && !pmu::EnvOn(L"") && !pmu::EnvOn(L"off"));
    CHECK(pmu::ModeOf(true, "") == pmu::UnlockMode::Off && pmu::ModeOf(false, "0") == pmu::UnlockMode::Off && pmu::ModeOf(false, "1") == pmu::UnlockMode::On && pmu::ModeOf(false, "off") == pmu::UnlockMode::Auto && pmu::ModeOf(false, "") == pmu::UnlockMode::Auto);
    CHECK(pm::ParseChoice(st::kWords_sharper, L"1", 1, 4, pm::kAuto) == 1);   // Sharper has a level 1 (the rows' 1 = Off of Smoother: settings_rows)
    // F27: a word only a store typed by hand takes (each row's typed list: FG method VFG-EMA = -1 for the pmml engines, Upscaler Off) reaches
    // neither the plan's registry reader (a value of the row's own words) nor an option (FromWord looks in the word list); FG method words index kFgFacts
    for (int i = 0; i < st::kCount; ++i) {
        const st::Desc& d = st::kTable[i];
        for (int k = 0; d.nTyped && pm::stored::Stored(d) && k < d.nTyped; ++k) {
            const std::string w = d.typed[k].word; double v = -99;
            pm::Settings got = read(d.key, std::wstring(w.begin(), w.end()).c_str(), st::kTable);
            st::Visit(got, i, [&](const auto& m) { if constexpr (!pm::stored::kText<std::remove_cvref_t<decltype(m)>>) v = double(m); });
            const bool own = std::any_of(d.words, d.words + d.nWords, [&](const st::Word& o) { return !o.means && o.v == v; });
            logic_test::Report(lt_counts_, own && !pm::wire::FindWord(d.words, d.nWords, std::string_view(w)), "typed-only word reaches the plan", __FILE__, __LINE__, std::string(d.field) + " " + w + " -> " + std::to_string(int(v)));
        }
    }
    for (const st::Word& o : st::kWords_fgMethod) CHECK(o.v >= 0 && o.v < double(std::size(pm::kFgFacts)));
    // user card 12-13 "yes/no everywhere": on every row with an Off, yes / TRUE and no / False are the row's own On / Off by name (cleanUp:
    // On = Custom), through the wire (VLC, options) and the registry read; a row without an On keeps yes / TRUE unknown (Parse refuses, the
    // default stays). The default is the other meaning, else a word that is not Off, so a dropped or a wrong word is seen; a text row (its Off
    // = the empty name) keeps its default and is compared as it is stored: the wanted meaning, else the typed word itself
    std::copy(std::begin(st::kTable), std::end(st::kTable), t);
    for (int i = 0; i < st::kCount; ++i) {
        const st::Desc& d = st::kTable[i];
        const st::Word *on = pm::wire::FindWord(d.words, d.nWords, std::string_view("On")), *off = pm::wire::FindWord(d.words, d.nWords, std::string_view("Off"));
        const st::Word* notOff = std::find_if(d.words, d.words + d.nWords, [&](const st::Word& w) { return off && !w.means && w.v != off->v; });
        const bool text = std::string_view(d.ctype) == "string";
        if (!off || (!text && notOff == d.words + d.nWords)) continue;
        for (const auto& [word, yes] : {std::pair{std::string_view("yes"), true}, {"TRUE", true}, {"no", false}, {"False", false}}) {
            const auto row = [&](bool ok, const char* reader) { logic_test::Report(lt_counts_, ok, "yes / no = the row's On / Off", __FILE__, __LINE__, std::string(d.field) + " " + reader + " " + std::string(word)); };
            const st::Word *want = yes ? on : off, *other = want && on ? (yes ? off : on) : notOff;
            int wire = -99;
            row(want ? pm::wire::Parse(d, word, wire) && wire == want->v : !pm::wire::Parse(d, word, wire), "wire");
            if (!pm::stored::Stored(d)) continue;
            if (!text) t[i].def = other->word;
            pm::Settings got = pm::stored::Read([&](const char* n) { return pm::stored::Value{ std::string_view(n) == d.key ? std::wstring(word.begin(), word.end()) : L"" }; }, t);
            double v = -99;
            std::string got_text;
            st::Visit(got, i, [&](const auto& m) { if constexpr (pm::stored::kText<std::remove_cvref_t<decltype(m)>>) for (const wchar_t ch : pm::stored::TextOf(d, m)) got_text += char(ch); else v = double(m); });
            row(text ? got_text == (want ? std::string(want->means ? want->means : want->word) : std::string(word)) : v == (want ? want : other)->v, "registry");
            t[i].def = d.def;
        }
    }
    // every row as an option gives it (Over), else as a store typed by hand (Read, settings.ini): nothing = the default; each word, also in upper
    // case (an alias = the word it means), and each typed spelling; a word the row does not take and a number outside its range keep the value below (the last word
    // that moves it), a number inside it is taken. One line per row against settings_rows.ref.txt: a row's data (its default, a word's value) is held with the reader's rules
    const auto shown = [](const pm::Settings& s, int i) { std::string a; st::Visit(s, i, [&](const auto& m) {   // as stored, and a number as its value
        for (const wchar_t ch : pm::stored::TextOf(st::kTable[i], m)) a += char(ch);
        if constexpr (!pm::stored::kText<std::remove_cvref_t<decltype(m)>>) { char b[32]; std::snprintf(b, sizeof b, "=%g", double(m)); a += b; } }); return a; };
    std::string rows;
    for (int i = 0; i < st::kCount; ++i) {
        const st::Desc& d = st::kTable[i];
        if (!*d.option && !pm::stored::Stored(d) && !pm::stored::Typed(d)) continue;
        const auto give = [&](const pm::Settings& base, std::string t) {
            pm::Settings s = base;
            if (*d.option) pm::stored::Over(s, [&](const char* o) { return std::string_view(o) == d.option ? t : std::string(); });
            else s = pm::stored::Read([&](const char* n) { return pm::stored::Value{ std::string_view(n) == d.key ? std::wstring(t.begin(), t.end()) : L"" }; }, st::kTable, pm::stored::kIni);
            return shown(s, i);
        };
        const std::string none = give(def, "");
        std::string line = std::string(d.field) + (*d.option ? " (option): " : " (store): ") + none, last;
        for (int k = 0; k < d.nWords; ++k) {
            std::string w = d.words[k].word, up = w;
            for (char& ch : up) ch = char(std::toupper(static_cast<unsigned char>(ch)));
            const std::string got = give(def, w);
            line += " | " + w + ">" + got;
            CHECK_EQ(give(def, up), got);
            if (got != none) last = w;
        }
        for (const st::Spelling& t : st::kTyped)   // the spellings of a store typed by hand, on every row that has the word they stand for (its own `reads` too)
            if (pm::wire::FindWord(d.words, d.nWords, std::string_view(t.means)) || pm::wire::FindWord(d.typed, d.nTyped, std::string_view(t.means))) { line += std::string(" | ") + t.word + ">" + give(def, t.word); CHECK_EQ(give(def, t.word), give(def, t.means)); }
        for (int k = 0; k < d.nTyped; ++k) line += std::string(" | ") + d.typed[k].word + ">" + give(def, d.typed[k].word);   // the row's own
        pm::Settings base = def;
        if (*d.option && !last.empty()) { const std::string t = last; pm::stored::Over(base, [&](const char* o) { return std::string_view(o) == d.option ? t : std::string(); }); }
        const std::string kept = shown(base, i);
        std::vector<std::string> junk = { "~junk~" };
        if (d.ranged && !d.pin) for (const double x : { d.lo - 1, d.hi + 1, 2 * d.hi + 1 }) { char b[32]; std::snprintf(b, sizeof b, "%g", x); junk.push_back(b); }
        if (d.ranged && !d.pin) { char b[32]; std::snprintf(b, sizeof b, "%g", (d.lo + d.hi) / 2); line += std::string(" | ") + b + ">" + give(base, b); }   // inside the range: taken
        for (const std::string& j : junk) {
            const std::string got = give(base, j);
            line += " | " + j + ">" + got;
            if (std::string_view(d.ctype) != "string") CHECK_EQ(got, *d.option ? kept : none);
        }
        rows += line + "\n";
    }
    for (const st::KodiRow* k : st::kKodi) {   // Kodi's own add-on settings (Kodi keeps them): id, row, saved default, each saved integer > its word = the row's value
        const st::Desc& d = st::kTable[k->row];
        std::string line = std::string(d.field) + " (kodi " + k->id + "): " + std::to_string(k->def) + " | row " + d.def + " |";   // the row's default, range, words=values
        for (int w = -1; w < d.nWords; ++w) { char b[64]; if (w < 0) std::snprintf(b, sizeof b, d.ranged ? " [%g, %g]" : "", d.lo, d.hi); else std::snprintf(b, sizeof b, " %s=%g", d.words[w].word, d.words[w].v); line += b; }
        for (int c = 0; c < k->nCodes; ++c) { const st::Word* w = pm::wire::FindWord(d.words, d.nWords, std::string_view(k->codes[c].word)); char b[32];
            std::snprintf(b, sizeof b, "%g", w ? w->v : std::atof(k->codes[c].word)); line += " | " + std::to_string(k->codes[c].saved) + ">" + k->codes[c].word + "=" + b; }
        rows += line + "\n";
    }
    logic_test::Golden(lt_counts_, rows, __FILE__, "settings_rows", "PM_SETTINGS_ROWS_REF", __LINE__);
}
