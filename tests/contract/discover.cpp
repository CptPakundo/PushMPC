// Module "discover": the newest version of every pinned row from the stored answers of its maker's page (tests/data/upstream.json, which
// scripts/upstream-check.py --check reads too), the row it would be there, and who is trusted (logic/components/discover.h, trust.h). No network.
#include "logic_test.h"
#include "../../logic/components/catalogue.h"
#include "../../logic/components/taken.h"
#include "../../logic/components/trust.h"
#include "../../logic/update/update.h"
#include "../row_table.h"

namespace {
using namespace pm;
using namespace pm::discover;
std::string Text(const std::string& file)
{
    std::ifstream s(rows::Table(file), std::ios::binary); std::stringstream b; b << s.rdbuf(); return b.str();
}
JValue Json(const std::string& file) { JValue v; std::string err; JsonParse(Text(file), v, err); return v; }
std::string Two(const JValue* want) { return want && want->a.size() == 2 ? want->a[0].s + " " + want->a[1].s : "no version to expect in upstream.json"; }
}

LOGIC_MODULE(discover)
{
    const JValue data = Json("upstream.json"), pins = Json("pins.json"), none;
    const JValue& answers = *(data.get("answers") ? data.get("answers") : &none);
    std::map<std::string, JValue> files; std::map<std::string, const JValue*> entry;   // row id -> its upstream entry
    for (const components::Item& it : components::kCatalogue) {
        const std::string src = it.source; if (src.rfind("pin:", 0) != 0 && src.rfind("system:", 0) != 0) continue;
        const size_t at = src.find(':') + 1; const std::string pin = src.substr(at, src.find_first_of("#:", at) - at);
        if (!files.count(pin)) files[pin] = Json(pin);
        if (const JValue* ups = files[pin].get("upstream")) for (const JValue& u : ups->a) if (const JValue* rows = u.get("rows")) for (const JValue& r : rows->a) if (r.s == it.id) entry[it.id] = &u;
        CHECK_EQ(std::string(it.id) + (entry.count(it.id) ? "" : " has no upstream entry"), std::string(it.id));
    }
    std::map<std::string, int> asked;
    const Get get = [&](const std::string& url) { ++asked[url]; const JValue* a = answers.get(url.c_str()); return a ? Answer{ int(a->get("status")->n), a->str("body") } : Answer{}; };
    const auto look = [&](const JValue& e, const std::string& have, const Takes& takes) { return Look({ { &e, have } }, get, takes)[0]; };

    // every row: the newest version; and the offer for the version it is pinned at is the pin itself, with a published digest that is our SHA-256
    int compared = 0, digests = 0;
    for (const auto& [id, e] : entry) {
        const Found f = look(*e, "", [](const JValue&, const Version&) { return std::string(); });
        CHECK_EQ(id + ": " + f.newest.v + " " + f.pre, id + ": " + Two(data.get("rows") ? data.get("rows")->get(id.c_str()) : nullptr));
        if (e->get("none")) { CHECK_EQ(id + " " + kEndSay[int(f.end)], id + " has no page to look at"); continue; }
        for (const std::string& arch : { std::string(), std::string("@arm64") }) {
            const JValue* pinned = pins.get((id + arch).c_str()); if (!pinned) continue;
            const JValue maker = AtMaker(*e, *pinned), * row = &maker;   // where its maker has it
            const std::string have = Have(*e, *row);
            const Found at = look(*e, "", [&](const JValue&, const Version& v) { return v.v == have ? "" : "not that one"; });
            CHECK_MSG(components::InRange(pinned->str("accepts"), have), "%s: the range leaves out the pinned version %s", id.c_str(), have.c_str());
            JValue o; std::string got = at.end != End::Read ? kEndSay[int(at.end)] : at.take.v.empty() ? "its pinned version " + have + " is not on the page" : Offer(*e, *row, at.take, o);
            const auto same = [&](const JValue& a, const JValue& b) {   // one object of the row: the pinned one, the offered one
                for (const char* k : { "version", "url", "from", "text", "rel" }) if (got.empty() && a.str(k) != b.str(k)) got = std::string(k) + " " + b.str(k) + ", pinned " + a.str(k);
                const std::string d = b.str("digest"), sha = "sha256:";
                if (d.rfind(sha, 0) == 0 && ++digests && got.empty() && !update::EqI(d.substr(sha.size()), a.str("sha256"))) got = "the source publishes " + d + ", our pin is " + a.str("sha256");
                if (b.get("sha256")) got = "an offer says a SHA-256 nobody measured";
                if (got.empty() && !a.str("url").empty() && e->str("trust") != "vendor" && d.empty()) got = "no digest of " + a.str("url");   // refused by Trust: the row could never move
            };
            if (got.empty()) { same(*row, o); for (size_t i = 0; i < row->get("files")->a.size(); ++i) same(row->get("files")->a[i], o.get("files")->a[i]); }
            CHECK_EQ(id + arch + ": " + got, id + arch + ": "); ++compared;
        }
    }
    CHECK_MSG(compared > 20 && digests > 20, "%d rows and %d published SHA-256 compared", compared, digests);
    for (const auto& [url, n] : asked) CHECK_MSG(answers.get(url.c_str()), "no stored answer of %s", url.c_str());

    // one odd answer each (upstream-check.py reads the same ones)
    const auto find = [&](const std::string& label) -> const JValue& { for (const JValue& c : data.get("cases")->a) if (c.str("label") == label) return c; return none; };
    const auto answer = [](const JValue& c) { return Answer{ int(c.get("status") ? c.get("status")->n : 0), c.str("body") }; };
    for (const JValue& c : data.get("cases")->a) {
        const Found f = Look({ { c.get("entry"), "" } }, [&](const std::string&) { return answer(c); })[0];
        CHECK_EQ(c.str("label") + ": " + f.newest.v + " | " + f.pre + " | " + kEndSay[int(f.end)], c.str("label") + ": " + c.str("newest") + " | " + c.str("pre") + " | " + c.str("end"));
    }

    // what is taken: never older, never twice asked, never past the one gate
    const JValue& odd = find("odd words behind the version"); const JValue e = *odd.get("entry"); JValue other = e;
    for (auto& [k, v] : other.o) if (k == "feed") v.s = "https://other.example/list";
    int gets = 0; int status = 200;
    const Get one = [&](const std::string&) { ++gets; Answer a = answer(odd); a.status = status; return a; };
    const auto line = [&](const std::vector<Found>& fs) { std::string s; for (const Found& f : fs) s += (f.take.v.empty() ? std::string("-") : f.take.v) + (f.waits.empty() ? "" : " (" + f.waits + ")") + " "; return s + "in " + std::to_string(gets); };
    const auto hold = [](const JValue&, const Version& v) { return v.v == "0.4.3-bugfix2" ? std::string("waits") : std::string(); };
    JValue held = e; { JValue h; h.type = JValue::String; h.s = "our own"; held.o.push_back({ "hold", h }); }
    const struct { const char* label; std::vector<Ask> asks; Takes takes; int status; std::string want; } runs[] = {
        { "two rows of one page are one request", { { &e, "0.4.2" }, { &e, "0.4.3" } }, Held, 200, "0.4.3-bugfix2 0.4.3-bugfix2 in 1" },
        { "what is there is the newest", { { &e, "0.4.3-bugfix2" } }, Held, 200, "- in 1" },
        { "what is there is newer: nothing goes back", { { &e, "0.5" } }, Held, 200, "- in 1" },
        { "a version held back: the next newer one", { { &e, "0.4.2" } }, hold, 200, "0.4.3-bugfix (waits) in 1" },
        { "held back, and nothing newer beside it", { { &e, "0.4.3-bugfix" } }, hold, 200, "- (waits) in 1" },
        { "the entry's own hold", { { &held, "0.4.2" } }, Held, 200, "- (our own) in 1" },
        { "a host that says too often: asks that host nothing more", { { &e, "0.4.2" }, { find("a package index").get("entry"), "" }, { &other, "" } }, Held, 429, "- - - in 2" },
    };
    for (const auto& r : runs) { gets = 0; status = r.status; CHECK_EQ(std::string(r.label) + ": " + line(Look(r.asks, one, r.takes)), std::string(r.label) + ": " + r.want); }
    // the second page, with the hashes: without it the version is not taken this time
    JValue sums = e; { JValue d; std::string bad; JsonParse("{\"feed\": \"https://makers.example/{v}.sums\", \"form\": \"text\", \"pattern\": \"(?P<sha256>[0-9a-f]{64})\"}", d, bad); sums.o.push_back({ "digests", d }); }
    const struct { const char* label; Answer second; std::string want; } pages[] = {
        { "its hash is there", { 200, std::string(64, 'a') + "  part.zip" }, "0.4.3-bugfix2 " + std::string(64, 'a') + " " },
        { "its page has a fault", { 503, "" }, std::string("-  ") + kEndSay[int(End::Fault)] },
        { "its page says no hash", { 200, "soon" }, std::string("-  ") + kEndSay[int(End::WrongForm)] },
    };
    for (const auto& r : pages) {
        const Found f = Look({ { &sums, "0.4.2" } }, [&](const std::string& url) { return url.ends_with("/0.4.3-bugfix2.sums") ? r.second : answer(odd); })[0];
        CHECK_EQ(std::string(r.label) + ": " + (f.take.v.empty() ? "- " : f.take.v + " " + f.take.files.back().digest.hex) + " " + kEndSay[int(f.end)], std::string(r.label) + ": " + r.want);
    }

    // the row at a newer version
    JValue row; std::string err;
    const auto offer = [&](const char* text, const Version& to) { JValue o; row = {}; JsonParse(text, row, err); const std::string why = Offer(e, row, to, o); return why.empty() ? o.str("version") + " " + o.str("url") + " " + o.str("digest") : why; };
    const std::string at = "https://x.example/get/0.4.2/part-0.4.2.zip", moved = "https://renamed.example/get/0.4.3/part-0.4.3.zip", sha(64, 'a');
    const Digest pub{ "sha256", sha };
    const std::string good = "{\"version\": \"0.4.2\", \"url\": \"" + at + "\", \"sha256\": \"1\", \"files\": []}";
    const struct { const char* label; std::string row; Version to; std::string want; } offers[] = {
        { "the source's own address and digest", good, { "0.4.3", "0.4.3", false, { { "part-0.4.3.zip", moved, { "sha256", sha } } } }, "0.4.3 " + moved + " sha256:" + sha },
        { "a number of its own at another version of its package is not known", "{\"version\": \"1.6.0\"" + good.substr(19), { "0.4.3", "0.4.3", false, { { "part-0.4.3.zip", moved, { "sha256", sha } } } }, " " + moved + " sha256:" + sha },
        { "and stands while the package does", "{\"version\": \"1.6.0\"" + good.substr(19), { "0.4.2", "0.4.2", false, {} }, "1.6.0 " + at + " " },
        { "a whole address the source does not list has no digest", good, { "0.4.3", "0.4.3", false, { { "other.zip", moved, pub } } }, "0.4.3 https://x.example/get/0.4.3/part-0.4.3.zip " },
        { "a piece of an address whose file is not there any more", "{\"version\": \"0.4.2\", \"url\": \"https://x.example/ab12/old-0.4.2.whl\", \"files\": []}", { "0.4.3", "0.4.3", false, { { "other.whl", "", {} } } }, "version 0.4.3 has no file old-0.4.3.whl" },
        { "an address without a version", "{\"version\": \"0.4.2\", \"url\": \"https://x.example/part.zip\", \"files\": []}", { "0.4.3", "0.4.3", false, {} }, "its addresses say no version" },
        { "addresses of two versions", good.substr(0, good.size() - 2) + "{\"url\": \"https://x.example/get/0.4.1/part-0.4.1.zip\"}]}", { "0.4.3", "0.4.3", false, { { "part-0.4.3.zip", moved, {} } } }, "its addresses say two versions: 0.4.2 and 0.4.1" },
    };
    for (const auto& r : offers) CHECK_EQ(std::string(r.label) + ": " + offer(r.row.c_str(), r.to), std::string(r.label) + ": " + r.want);

    // who is trusted: made-up signatures
    const std::string ab(64, 'A');
    const Download bare{ "a.zip", {}, "" }, fit{ "a.zip", pub, ab }, unfit{ "a.zip", pub, std::string(64, 'B') };
    const Member maker{ "x/A.DLL", Sign::Valid, "Maker Corporation" }, text{ "LICENSE" }, plain{ "a.dll" }, lib{ "a.so" };
    const struct { const char* label; std::string rule, signer; std::vector<Download> from; std::vector<Member> files; std::string want; } trust[] = {
        { "a maker's signed file, its text beside it", "vendor", "Maker Corporation", { bare }, { maker, text }, "" },
        { "a signer that only contains the name", "vendor", "Maker", { bare }, { maker }, "x/A.DLL is not validly signed by Maker" },
        { "another signer", "vendor", "Other", { fit }, { maker }, "x/A.DLL is not validly signed by Other" },
        { "one unsigned program among signed ones, its archive as published", "vendor", "Maker Corporation", { fit }, { maker, plain }, "a.dll is not validly signed by Maker Corporation" },
        { "nothing signed at all", "vendor", "Maker Corporation", { fit }, { text }, "nothing in it is signed by Maker Corporation" },
        { "nobody could say whether the signature still holds", "vendor", "Maker Corporation", { bare }, { { "a.dll", Sign::Unknown, "Maker Corporation" } }, "whether the signature of a.dll still holds could not be asked" },
        { "a signed file, but not what the source published", "vendor", "Maker Corporation", { unfit }, { maker }, "a.zip is not what its source published" },
        { "a row that names no signer", "vendor", " ", { fit }, { maker }, "no rule says whom to trust for it" },
        { "a Linux program with the published digest", "vendor", "Maker Corporation", { fit }, { lib }, "" },
        { "a Linux program without one", "vendor", "Maker Corporation", { bare }, { lib }, "its source publishes no digest of a.so" },
        { "a community archive as published", "community", "", { fit }, { plain }, "" },
        { "a community archive that is another", "community", "", { unfit }, { plain }, "a.zip is not what its source published" },
        { "a community archive without a digest", "community", "", { bare }, { plain }, "its source publishes no digest of a.zip" },
        { "one of two downloads without a digest", "hash", "", { fit, { "b.bin", {}, "" } }, { text }, "its source publishes no digest of b.bin" },
        { "a digest of an unknown kind", "hash", "", { { "a.zip", { "md5", sha }, ab } }, { text }, "a.zip is not what its source published" },
        { "a digest cut short", "hash", "", { { "a.zip", { "sha256", "aa" }, "AA" } }, { text }, "a.zip is not what its source published" },
        { "an unknown rule", "", "", { fit }, { maker }, "no rule says whom to trust for it" },
        { "nothing downloaded", "hash", "", {}, { text }, "nothing was downloaded" },
    };
    for (const auto& r : trust) CHECK_EQ(std::string(r.label) + ": " + Trust(r.rule, r.signer, r.from, r.files), std::string(r.label) + ": " + r.want);
}
