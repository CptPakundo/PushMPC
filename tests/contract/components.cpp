// Module "components": contract of the component manager's engine (logic/components/components.h) on a temp root: the install-state
// store's one writer (.new -> file, previous kept as .bak), the provisioning plan read back through it, and the plan as Setup reads
// it (PlanJson, the updater's --components plan --json; AdapterFacts its --gpu), and the operations' executor (operations.h) with a
// file:// fixture. No registry, no LOCALAPPDATA, no install folder, no network.
#include "../../base/sha256.h"
#include "logic_test.h"
#include "../row_table.h"
#include "../../logic/components/commands.h"
#include "../../logic/components/own_parts.h"
#include <array>
#include <chrono>
#include <cstring>
#include <fstream>
#include <sstream>
#include <thread>

using namespace pm::components;

namespace {
std::string ReadFile(const fs::path& p) { std::ifstream s(p, std::ios::binary); std::stringstream b; b << s.rdbuf(); return s ? b.str() : "-"; }
Facts Adapter(const wchar_t* g, const char* off) {
    Facts f; AdapterFacts(g, f);
    if (*off) f.unlocksOff.emplace_back(off);
    return f;
}
std::string Ids(const std::vector<Action>& v) {
    std::string s;
    for (const Action& a : v) s += (s.empty() ? "" : " ") + std::string(kCatalogue[a.row].id);
    return s;
}
}  // namespace

LOGIC_MODULE(components)
{
    const fs::path root = fs::temp_directory_path() / ("pm-components-contract-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    // the store: two saves -> the file holds the second, .bak the first, no .new left; Load reads back what was saved
    const State one = { { "xess", Record(Status::Installed, By::Auto, "applies here") } }, two = { { "xess", Record(Status::Removed, By::User, "the user's uncheck") } };
    CHECK(Save(root, one) && Save(root, two));
    bool ok = false; const State back = Load(root, &ok);
    CHECK(ok && ReadFile(root / kStateFile) == StateText(two) && ReadFile(fs::path(root / kStateFile).concat(".bak")) == StateText(one) && !fs::exists(fs::path(root / kStateFile).concat(".new")));
    CHECK(back.size() == 1 && back.at("xess").status == Status::Removed && back.at("xess").by == By::User && back.at("xess").why == "the user's uncheck");
    {   // the list a set-up script writes into its part's folder (scripts/pm_files.sh; integrations/linux/tests/files.tests.sh writes this very text) is a record: read and written again it is the same
        State s; const std::string text = ReadFile(rows::Table("shell_record.json"));
        CHECK(StateFrom(text, s) == Reads::Yes && s.size() == 1 && Judge(&s["kodi-addon"]) && s["kodi-addon"].files.size() == 4);
        CHECK_EQ(StateText(s), text);
    }

    // a damaged file: Load falls back to .bak's user records, and the next Save keeps that .bak (a damaged file never replaces it)
    const auto damage = [&] { std::ofstream(root / kStateFile, std::ios::binary | std::ios::trunc) << "{\"version\": 1, \"rec"; };
    CHECK(Save(root, two));   // .bak = two (the user's removal)
    damage(); ok = true; const State fell = Load(root, &ok);
    CHECK_EQ(!ok && fell.count("xess") && fell.at("xess").status == Status::Removed ? std::string() : std::string("damaged file keeps removed"), std::string());
    damage(); CHECK(Save(root, {}));
    CHECK_EQ(ReadFile(fs::path(root / kStateFile).concat(".bak")) == StateText(two) ? std::string() : std::string("save after damage keeps .bak"), std::string());
    fs::remove(root / kStateFile); ok = false; const State lost = Load(root, &ok);
    CHECK_EQ(ok && lost.count("xess") && lost.at("xess").status == Status::Removed ? std::string() : std::string("lost file keeps removed"), std::string());
    const fs::path first = root / "first";   // one save only, then the file is lost: its .bak still holds the user's removal
    CHECK(Save(first, two)); fs::remove(first / kStateFile);
    CHECK_EQ(Load(first).count("xess") ? std::string() : std::string("first save keeps a backup"), std::string());

    // the record every reader shares (installed.h), on a made-up install
    {
        const fs::path in = root / "made-up"; const std::string dir = "runtime/runtime_local/intel/experimental/";
        const auto put = [&](const std::string& rel, const std::string& bytes) { fs::create_directories((in / rel).parent_path()); std::ofstream(in / rel, std::ios::binary | std::ios::trunc) << bytes; };
        const auto sha = [](const std::string& bytes) { pm::Sha256 h; h.Update(bytes.data(), bytes.size()); return h.HexUpper(); };
        const HashOf hash = [&](const fs::path& f) { return sha(ReadFile(f)); };
        constexpr const char* kUse[] = { "yes", "missing", "moving", "refused", "foreign" };
        const std::string newer = "a build of the maker that none of ours has seen", sr = dir + "libxess.dll", fg = dir + "libxess_fg.dll";
        Record good(Status::Installed, By::Auto, "installed by Auto"); good.files = { { sr, newer.size(), sha(newer), {} }, { fg, 3, sha("new"), {} } };
        put(sr, newer); put(fg, "new");
        // what | how the record differs | the bytes there | by the whole part, by the one file, sizes only
        struct Row { const char* label; std::function<void(Record&)> how; std::string bytes; const char* want; };
        const Row rows[] = {
            { "other bytes with a matching record are taken", [](Record&) {}, newer, "yes yes yes" },
            { "half and foreign files: half", [](Record&) {}, newer.substr(0, newer.size() / 2), "foreign foreign foreign" },
            { "half and foreign files: the same size, other bytes", [](Record&) {}, std::string(newer.size(), 'x'), "foreign foreign yes" },
            { "a record without files", [](Record& r) { r.files.clear(); }, newer, "missing missing missing" },
            { "a failed repair, the files from before are whole", [](Record& r) { r.Set(Status::Failed, By::Auto, "no network"); }, newer, "yes yes yes" },
            { "removed", [](Record& r) { r.Set(Status::Removed, By::User, ""); }, newer, "missing missing missing" },
            { "its files are being exchanged", [](Record& r) { r.moving = true; }, newer, "moving moving moving" },
            { "new files, not proven yet", [](Record& r) { r.trying = true; }, newer, "yes yes yes" },
            { "refused here", [](Record& r) { r.refused = { { FilesId(r), "", "1.0", "32.1", "", "crashed", {} } }; }, newer, "refused refused refused" },
            { "refused with another driver", [](Record& r) { r.refused = { { FilesId(r), "", "1.0", "31.0", "", "crashed", {} } }; }, newer, "yes yes yes" },
            { "other files were refused", [](Record& r) { r.refused = { { "00", "", "1.0", "32.1", "", "crashed", {} } }; }, newer, "yes yes yes" },
        };
        for (const Row& k : rows) {
            State s; s["xess"] = good; k.how(s["xess"]); put(sr, k.bytes);
            CHECK(Save(in, s));
            const Installed have = ReadInstalled(in); const On on{ "1.0", "32.1" };
            const auto use = [&](const fs::path& at, const HashOf& h) { return std::string(kUse[int(Judge(have, "xess", at, h, on).use)]); };
            CHECK_EQ(std::string(k.label) + ": " + use({}, hash) + " " + use(in / sr, hash) + " " + use({}, nullptr), std::string(k.label) + ": " + k.want);
        }
        put(sr, newer); State s; s["xess"] = good; CHECK(Save(in, s)); const Installed have = ReadInstalled(in);
        CHECK(Judge(have, "xess", in / dir / "libxell.dll", hash).use == Use::Foreign && Judge(have, "xess", root / "elsewhere" / sr, hash).use == Use::Foreign && Judge(have, "nobody", {}, hash).use == Use::Missing);
        CHECK(FileOf(have, "xess", "LIBXESS.dll") == (in / sr).make_preferred() && FileOf(have, "xess", "libxell.dll").empty());

        // a record from the future: read, never taken for installed, and written back with every word and member it had
        const std::string future = "{\"now\": 7, \"oldest\": 1, \"records\": {\n"
            "  \"xess\": {\"status\": \"asleep\", \"by\": \"admin\", \"why\": \"w\", \"files\": [{\"path\": \"" + sr + "\", \"size\": " + std::to_string(newer.size()) + ", \"sha256\": \"" + sha(newer) + "\", \"blake3\": \"77\"}], "
            "\"passed\": {\"core\": \"9\", \"frames\": 4503599627370497}, \"moving\": false, \"refused\": [{\"files\": \"aa\", \"by\": [1, 2.5, {\"x\": null}]}], \"ring\": {\"name\": \"early\", \"on\": true}}\n"
            "}, \"channel\": [\"a\", \"b\"]}\n";
        const auto onDisk = [&](const std::string& text) { std::ofstream(in / kStateFile, std::ios::binary | std::ios::trunc) << text; };
        onDisk(future);
        const Installed later = ReadInstalled(in);
        CHECK_EQ(std::string("a record from the future: ") + kUse[int(Judge(later, "xess", in / sr, hash).use)], std::string("a record from the future: missing"));
        State keep = Load(in); CHECK(Save(in, keep));
        std::string want = future; want.replace(want.find("\"moving\": false, "), 17, "");
        CHECK_EQ("kept on write: " + ReadFile(in / kStateFile), "kept on write: " + want);
        CHECK(Ids(PlanProvision(Adapter(L"8086:56A0:Intel(R) Arc(TM) A770 Graphics", ""), keep).want).find("xess") == std::string::npos);   // Auto leaves it alone
        keep["xess"].Set(Status::Installed, By::User, "installed by the user");   // an operation changes what it is about
        CHECK(StateText(keep).find("\"ring\": {\"name\": \"early\", \"on\": true}") != std::string::npos && StateText(keep).find("asleep") == std::string::npos);
        // too new to be read at all: nothing counts as installed, and neither file is written over
        std::string closed = future; closed.replace(closed.find("\"oldest\": 1"), 11, "\"oldest\": " + std::to_string(kRecordNow + 1));
        const std::string bak = ReadFile(RecordFile(in, ".bak"));
        onDisk(closed); ok = true; const State none = Load(in, &ok);
        CHECK(!ok && none.empty() && ReadInstalled(in).records.empty());
        CHECK_EQ(std::string("a record too new is left alone: ") + (!Save(in, two) && ReadFile(in / kStateFile) == closed && ReadFile(RecordFile(in, ".bak")) == bak ? "yes" : "no"), std::string("a record too new is left alone: yes"));

        // a closing: which starts without a word it leaves as lost
        struct Closes { const char* label; bool crashed, inside; uint64_t ms; bool lost; };
        for (const Closes& c : { Closes{ "a film closed early", false, false, 4000, false }, { "the open had come back", false, false, 0, false }, { "at the bound", false, false, kStuckMs, false }, { "it hangs", false, false, kStuckMs + 1, true },
                                 { "it crashed and the player went on", true, false, 300, true }, { "it ends the player itself", false, true, 300, true } })
            CHECK_MSG(WentWrong(c.crashed, c.inside, c.ms) == c.lost, "a closing: %s", c.label);

        // the players' notes: process 1 runs, the others are gone
        const auto alive = [](const std::string& p) { return p == "1-5"; };
        struct Say { const char* label; std::vector<std::array<const char*, 6>> notes; const char* want; };   // process, state, date, driver ("!": about other files), a pass before it, the method
        const Say says[] = {
            { "passed", { { "2-5", "passed", "T1", "32.1" } }, "passed 32.1 T1, refused 0, once , done 1" },
            { "still starting", { { "1-5", "started", "T1", "32.1" } }, "passed  , refused 0, once , done 0" },
            { "a lost start", { { "2-5", "started", "T1", "32.1" } }, "passed  , refused 0, once 2-5, done 1" },
            { "two in a row", { { "2-5", "started", "T1", "32.1" }, { "3-5", "started", "T2", "32.1" } }, "passed  , refused 1, once , done 2" },
            { "two of two methods", { { "2-5", "started", "T1", "32.1", "", "XessSr" }, { "3-5", "started", "T2", "32.1", "", "XessFg" } }, "passed  , refused 0, once 2-5 3-5, done 2" },
            { "two that came back and said no", { { "2-5", "failed", "T1", "32.1" }, { "3-5", "failed", "T2", "32.1" } }, "passed  , refused 0, once , done 2" },
            { "passed between them", { { "2-5", "started", "T1", "32.1" }, { "3-5", "passed", "T2", "32.1" }, { "4-5", "started", "T3", "32.1" } }, "passed 32.1 T2, refused 0, once 4-5, done 3" },
            { "a pass in the player that then ended", { { "2-5", "started", "T1", "32.1" }, { "3-5", "started", "T3", "32.1", "T2" } }, "passed 32.1 T2, refused 0, once , done 2" },
            { "a pass, its end, then a lost start", { { "2-5", "started", "T1", "32.1" }, { "3-5", "started", "T3", "32.1", "T2" }, { "4-5", "started", "T4", "32.1" } }, "passed 32.1 T2, refused 0, once 4-5, done 3" },
            { "two, each with its driver", { { "2-5", "started", "T1", "31.0" }, { "3-5", "started", "T2", "32.1" } }, "passed  , refused 0, once 3-5, done 2" },
            { "refused, then passed", { { "2-5", "started", "T1", "32.1" }, { "3-5", "started", "T2", "32.1" }, { "4-5", "passed", "T3", "32.1" } }, "passed 32.1 T3, refused 0, once , done 3" },
            { "failed, then passed", { { "3-5", "passed", "T2", "32.1" }, { "2-5", "failed", "T1", "32.1" } }, "passed 32.1 T2, refused 0, once , done 2" },
            { "passed, then gone", { { "2-5", "started", "T2", "32.1" }, { "3-5", "passed", "T1", "32.1" } }, "passed 32.1 T1, refused 0, once 2-5, done 2" },
            { "failed with another driver", { { "3-5", "passed", "T1", "32.1" }, { "2-5", "failed", "T2", "31.0" } }, "passed 32.1 T1, refused 0, once , done 2" },
            { "about other files", { { "2-5", "failed", "T1", "!" } }, "passed  , refused 0, once , done 1" },
            { "a word of the future", { { "2-5", "dreaming", "T1", "32.1" } }, "passed  , refused 0, once , done 1" },
        };
        for (const Say& k : says) {
            const fs::path data = root / "notes"; fs::remove_all(data); State st; st["xess"] = good;
            for (const auto& n : k.notes) CHECK(WriteNote(data, { "xess", n[0], n[1], n[5] ? n[5] : "XessSr", *n[3] == '!' ? "00" : FilesId(good), "1.0", n[3], n[2], "why", n[4] ? n[4] : "" }));
            const auto done = Fold(st, ReadNotes(data), alive); const Record& r = st["xess"];
            std::string once; for (const Refusal& l : r.lost) once += (once.empty() ? "" : " ") + l.process;
            CHECK_EQ(std::string("notes, ") + k.label + ": passed " + r.passed.driver + " " + r.passed.date + ", refused " + std::to_string(r.refused.size()) + ", once " + once + ", done " + std::to_string(done.size()), std::string("notes, ") + k.label + ": " + k.want);
            CHECK(r.files.size() == 2 && !r.moving && !r.trying && r.status == Status::Installed && (r.refused.empty() || r.refused[0].why.rfind("XessSr: the player ended twice", 0) == 0));
            const std::string folded = StateText(st); Fold(st, ReadNotes(data), alive);
            CHECK_EQ(std::string("the same notes again, ") + k.label + ": " + StateText(st), std::string("the same notes again, ") + k.label + ": " + folded);
        }
        // a lost start as the record on disk keeps it, then one more: about the same files with the same core it refuses the method, else it counts anew
        const Note bad{ "xess", "3-5", kStarted, "XessSr", FilesId(good), "1.0", "32.1", "T2", "", "" };
        for (const auto& [files, core, refused] : { std::tuple{ bad.files, "1.0", 1 }, { std::string("00"), "1.0", 0 }, { bad.files, "0.9", 0 } }) {
            State was, st; was["xess"] = good; was["xess"].lost = { { files, "", core, "32.1", "T1", "why", "2-5", "XessSr", {} } };
            was["xess"].was = Before{ "0.9", "here", { { "xess/old.dll", 3, "AA", {} } }, { "1.0", "32.1", "T0", {} }, {} };
            CHECK(StateFrom(StateText(was), st) == Reads::Yes);
            CHECK_EQ("the set before and a lost start, read and written: " + StateText(st), "the set before and a lost start, read and written: " + StateText(was));
            CHECK(st["xess"].was && st["xess"].lost.size() == 1 && st["xess"].rest.empty());
            Fold(st, { { {}, bad } }, alive);
            CHECK_EQ("after one on record, files " + files + ", core " + core + ": " + std::to_string(st["xess"].refused.size()), "after one on record, files " + files + ", core " + core + ": " + std::to_string(refused));
            CHECK(Judge(&st["xess"], { "1.0", "32.1" }, "XessSr").use == (refused ? Use::Refused : Use::Yes) && Judge(&st["xess"], { "1.0", "32.1" }, "XessFg") && Judge(&st["xess"], { "1.0", "32.1" }));
        }
    }

    // the plan, its state read back from the store on the temp root: label, adapter, unlock off, the user's choices | the rows wanted after those every install has
    struct Case { const char* label; const wchar_t* gpu; const char* off; const char* user; const char* want; };
    const Case cases[] = {
        { "not removed: A770 wants XeSS and HelixSR FG", L"8086:56A0:Intel(R) Arc(TM) A770 Graphics", "", "", "directml onnxruntime-directml nvidia-vfg-model amd-fidelityfx pushflow rife xess helixsr-common helixsr-fg onnxruntime pmml-openvino artcnn cunny animesr content-model" },
        { "removed by user: A770, xess removed -> no xess", L"8086:56A0:Intel(R) Arc(TM) A770 Graphics", "", "xess=removed", "directml onnxruntime-directml nvidia-vfg-model amd-fidelityfx pushflow rife helixsr-common helixsr-fg onnxruntime pmml-openvino artcnn cunny animesr content-model" },
        { "added by user: RTX 4090 wants xess", L"10DE:2684:NVIDIA GeForce RTX 4090", "", "xess=wanted", "directml onnxruntime-directml nvidia-dlss nvidia-dlssg nvidia-dlssg-extra nvidia-vfx nvidia-rtx-video amd-fidelityfx pushflow rife nr-nvidia xess onnxruntime pmml-trt-rtx artcnn cunny animesr content-model" },
        { "off in any case: A770, HELIXFG (PUSHMPC_DISABLE_HELIXFG) -> no HelixSR FG", L"8086:56A0:Intel(R) Arc(TM) A770 Graphics", "HELIXFG", "", "directml onnxruntime-directml nvidia-vfg-model amd-fidelityfx pushflow rife xess onnxruntime pmml-openvino artcnn cunny animesr content-model" },
        { "a removed EP: the plain runtime stays for the image model", L"10DE:2684:NVIDIA GeForce RTX 4090", "", "pmml-trt-rtx=removed", "directml onnxruntime-directml nvidia-dlss nvidia-dlssg nvidia-dlssg-extra nvidia-vfx nvidia-rtx-video amd-fidelityfx pushflow rife nr-nvidia onnxruntime artcnn cunny animesr content-model" },
        { "a removed EP and image model: the anime upscalers get the DirectML build", L"10DE:2684:NVIDIA GeForce RTX 4090", "", "pmml-trt-rtx=removed,content-model=removed", "directml onnxruntime-directml nvidia-dlss nvidia-dlssg nvidia-dlssg-extra nvidia-vfx nvidia-rtx-video amd-fidelityfx pushflow rife nr-nvidia artcnn cunny animesr" },
        { "EP, image model and anime upscalers removed: only the DirectML build that the runtime parts need", L"10DE:2684:NVIDIA GeForce RTX 4090", "", "pmml-trt-rtx=removed,artcnn=removed,cunny=removed,animesr=removed,content-model=removed", "directml onnxruntime-directml nvidia-dlss nvidia-dlssg nvidia-dlssg-extra nvidia-vfx nvidia-rtx-video amd-fidelityfx pushflow rife nr-nvidia" },
        { "every other part that runs models removed: the image model brings its own runtime", L"10DE:2684:NVIDIA GeForce RTX 4090", "", "pmml-trt-rtx=removed,nvidia-vfx=removed,pushflow=removed,rife=removed,artcnn=removed,cunny=removed,animesr=removed", "nvidia-dlss nvidia-dlssg nvidia-dlssg-extra nvidia-rtx-video amd-fidelityfx nr-nvidia onnxruntime content-model" },
        { "frame generation removed: nothing that needs it stays", L"10DE:2684:NVIDIA GeForce RTX 4090", "", "nvidia-dlssg=removed,artcnn=removed,cunny=removed,animesr=removed", "directml onnxruntime-directml nvidia-dlss nvidia-vfx nvidia-rtx-video amd-fidelityfx pushflow rife nr-nvidia onnxruntime pmml-trt-rtx content-model" },
        { "auto after removed: Auto decides again", L"10DE:2684:NVIDIA GeForce RTX 4090", "", "pmml-trt-rtx=removed,pmml-trt-rtx=auto", "directml onnxruntime-directml nvidia-dlss nvidia-dlssg nvidia-dlssg-extra nvidia-vfx nvidia-rtx-video amd-fidelityfx pushflow rife nr-nvidia onnxruntime pmml-trt-rtx artcnn cunny animesr content-model" },
        { "an adapter fact without a PCI vendor id", L"0000:0000:Qualcomm(R) Adreno(TM) 8cx Gen 3", "", "", "directml onnxruntime-directml amd-fidelityfx pushflow rife onnxruntime pmml-qnn artcnn cunny animesr content-model" },
        { "RX 9070: RTX VSR brings ZLUDA without the RX 7000 Neural Rendering", L"1002:7550:AMD Radeon RX 9070 XT", "", "", "directml onnxruntime-directml nvidia-vfg-model amd-fidelityfx pushflow rife nr-rx9000 zluda zluda-vsr helixsr-common helixsr-fg winml onnxruntime pmml-amdgpu artcnn cunny animesr content-model" },
        { "RX 7900: its own Neural Rendering", L"1002:744C:AMD Radeon RX 7900 XTX", "", "", "directml onnxruntime-directml nvidia-vfg-model amd-fidelityfx pushflow rife zluda nr-rx7000 zluda-vsr helixsr-common helixsr-fg winml onnxruntime pmml-amdgpu artcnn cunny animesr content-model" },
        { "GTX 1660: the RTX files it can run, not the RTX cards' own", L"10DE:2184:NVIDIA GeForce GTX 1660", "", "", "directml onnxruntime-directml nvidia-dlssg nvidia-dlssg-extra nvidia-vfg-model nvidia-rtx-video amd-fidelityfx pushflow rife xess dlssg-port helixsr-common helixsr-fg helixsr-fsr4lite onnxruntime pmml-trt-rtx artcnn cunny animesr content-model" },
        { "no graphics card: none of the cards' parts", L"1414:008C:Microsoft Basic Render Driver", "", "", "directml onnxruntime-directml amd-fidelityfx pushflow rife onnxruntime artcnn cunny animesr content-model" },
    };
    std::string always; for (const Item& it : kCatalogue) if (it.provision == Provision::Required && Here(kCatalogue, int(&it - kCatalogue), Facts{})) always += std::string(it.id) + " ";
    for (const Case& k : cases) {
        State s; CHECK(UserChoices(k.user, s));
        CHECK(Save(root, s));
        const Plan pl = PlanProvision(Adapter(k.gpu, k.off), Load(root));
        const std::string got = Ids(pl.want);
        CHECK_EQ(got == always + k.want ? std::string() : std::string(k.label) + " got " + got, std::string());
        for (const Action& a : pl.want)   // a wanted row's requires are wanted (the pull, transitive)
            for (std::string_view q : pm::ListArg(kCatalogue[a.row].needs, '|'))
                CHECK_EQ([&] { for (std::string_view x : pm::ListArg(q, '/')) if ((" " + got + " ").find(" " + std::string(x) + " ") != std::string::npos) return true; return false; }() ? std::string() : std::string(k.label) + ": " + kCatalogue[a.row].id + " wanted without " + std::string(q), std::string());
    }
    // the image model and its runtime, the plain ONNX Runtime: on every PC whatever its card; the runtime stays and goes with the model, and an install that has the model without it gets it
    {
        const auto plan = [](const wchar_t* gpu, const char* arch, const State& s) {
            Facts f = Adapter(gpu, ""); f.arch = arch; std::string t; const Plan p = PlanProvision(f, s);
            const auto say = [&](const Action& a, const char* what) { const std::string_view id = kCatalogue[a.row].id; if (id == "onnxruntime" || id == "content-model") t += (t.empty() ? "" : ", ") + std::string(id) + what; };
            for (const Action& a : p.want) say(a, a.act ? " set up" : " stays");
            for (const Action& a : p.skipped) if (a.act) say(a, " taken out");
            return t; };
        const wchar_t* const none = L"1414:008C:Microsoft Basic Render Driver", * const rtx = L"10DE:2684:NVIDIA GeForce RTX 4090";
        for (const wchar_t* gpu : { none, rtx, L"10DE:1C03:NVIDIA GeForce GTX 1060", L"1002:67DF:AMD Radeon RX 580", L"1002:7550:AMD Radeon RX 9070 XT", L"8086:3E92:Intel(R) UHD Graphics 630", L"8086:56A0:Intel(R) Arc(TM) A770 Graphics" })
            for (const char* arch : { "x64", "arm64" }) CHECK_EQ(plan(gpu, arch, {}), std::string("onnxruntime set up, content-model set up"));
        const Record in = Record(Status::Installed, By::Auto, ""), no = Record(Status::Removed, By::User, "");
        CHECK_EQ("TensorRT-RTX removed: " + plan(rtx, "x64", { { "onnxruntime", in }, { "onnxruntime-directml", in }, { "pmml-trt-rtx", no }, { "content-model", in } }), std::string("TensorRT-RTX removed: onnxruntime stays, content-model stays"));
        CHECK_EQ("the model removed: " + plan(none, "x64", { { "onnxruntime", in }, { "onnxruntime-directml", in }, { "content-model", no } }), std::string("the model removed: onnxruntime taken out"));
        CHECK_EQ("the model removed, TensorRT-RTX there: " + plan(rtx, "x64", { { "onnxruntime", in }, { "pmml-trt-rtx", in }, { "content-model", no } }), std::string("the model removed, TensorRT-RTX there: onnxruntime stays"));
        CHECK_EQ("an install from before: " + plan(none, "x64", { { "onnxruntime-directml", in }, { "content-model", in } }), std::string("an install from before: onnxruntime set up, content-model stays"));
    }
    const auto offer = [](const char* arch) { Facts f = Adapter(L"10DE:2684:NVIDIA GeForce RTX 4090", ""); f.arch = arch; std::string w; for (const Action& a : PlanProvision(f, {}).skipped) if (std::string_view(kCatalogue[a.row].id) == "nvidia-vfx") w += a.why; return w; };
    CHECK_EQ("a processor's row: " + offer("arm64") + " / " + offer("x64"), std::string("a processor's row: offered / "));
    const auto of = [](const char* id, const char* os, const char* arch) { const int i = CatalogueIndex(id, os, arch); return i < 0 ? std::string("none") : std::string(kCatalogue[i].source).substr(0, 10) + kCatalogue[i].arch; };
    CHECK_EQ("one product, its row here: " + of("nvidia-vfx", "windows", "arm64") + " " + of("nvidia-vfx@x64", "windows", "arm64") + " " + of("nvidia-vfx", "linux", "x64") + " " + of("nvidia-vfx", "macos", "arm64"), std::string("one product, its row here: pin:nvidiaarm64 pin:nvidiax64 script:ins none"));
    // ruling CM13-1 on a fixture span: "own" applies on its own AND "need" requires it; "dep" is a dependency row. Own stays wanted on
    // its own (no requiredBy: Setup's Get-WantedParts keeps it); the user's removal of own wins over the pull and takes need (and so
    // dep's pull) with it
    const Item pf[] = { { "base", Type::Core, Provision::Required, "", "", "", "release", false, "base", "Base" },
                        { "own", Type::Engine, Provision::Auto, "base", "", "", "pin:x", false, "base/own", "Own" },
                        { "dep", Type::Engine, Provision::Dependency, "base", "", "", "pin:x", false, "base/dep", "Dep" },
                        { "need", Type::Engine, Provision::Auto, "base|own|dep", "", "", "pin:x", false, "base/need", "Need" } };
    const auto plan = [&](const char* user) { State s; if (*user) s[user] = Record(Status::Removed, By::User, ""); std::string t;
        for (const Action& a : PlanProvision({}, s, pf).want) t += (t.empty() ? "" : " ") + std::string(pf[a.row].id) + (a.requiredBy.empty() ? "" : "<" + a.requiredBy);
        return t; };
    CHECK_EQ(plan("") == "base own dep<need need" ? std::string() : "own-wanted row keeps requiredBy: got " + plan(""), std::string());
    CHECK_EQ(plan("own") == "base" ? std::string() : "user removal beats the pull: got " + plan("own"), std::string());
    std::string whyNeed; for (const Action& a : PlanProvision({}, { { "own", Record(Status::Removed, By::User, "") } }, pf).skipped) if (a.row == 3) whyNeed = a.why;
    CHECK_EQ(whyNeed == "needs Own, which the user removed" ? std::string() : "plain-words why for a blocked row: got " + whyNeed, std::string());
    // AUDIT-27 F6: a skipped row installed by Auto is uninstalled by Auto (need, and dep it no longer pulls); one the user installed stays
    const auto drop = [&](By depBy) { std::string t;
        for (const Action& a : PlanProvision({}, { { "own", Record(Status::Removed, By::User, "") }, { "need", Record(Status::Installed, By::Auto, "") }, { "dep", Record(Status::Installed, depBy, "") } }, pf).skipped)
            if (a.act) t += (t.empty() ? "" : " ") + std::string(pf[a.row].id);
        return t; };
    CHECK_EQ(drop(By::Auto) == "dep need" && drop(By::User) == "need" ? std::string() : "skipped + installed by Auto -> uninstall: got " + drop(By::Auto) + " / " + drop(By::User), std::string());

    // the operations (operations.h) on the temp root, files from a file:// fixture; Hash = the file's text (the fixture's "sha256")
    struct TestFs : DiskFs {
        std::string Hash(const fs::path& p) override { return fs::exists(p) ? ReadFile(p) : std::string(); }
        int left = -1;   // changes until the power goes (a throw: nothing after it reaches the disk)
        void Step() { if (left >= 0 && left-- == 0) throw left; }
        bool Move(const fs::path& a, const fs::path& b) override { Step(); return !fs::exists(b) && DiskFs::Move(a, b); }
        void Remove(const fs::path& p) override { if (fs::exists(p)) { Step(); DiskFs::Remove(p); } }
        bool RemoveFile(const fs::path& p) override { if (!fs::exists(p)) return true; Step(); return DiskFs::RemoveFile(p); }
        bool Write(const fs::path& p, const std::string& text) override { Step(); return DiskFs::Write(p, text); }
        fs::path held;   // a stand-in player's module: it holds every folder the module lies in or below
        bool mute = false;   // held, and nobody can say by whom
        pm::update::Users Holders(const std::vector<fs::path>& at) override { pm::update::Users u{ std::any_of(at.begin(), at.end(), [&](const fs::path& d) { return !held.empty() && (held.generic_string() + "/").rfind(d.generic_string() + "/", 0) == 0; }) ? "player (pid 7)" : "" }; if (mute && u) u.who.clear(), u.unsaid = pm::update::kNotInTime; return u; }
    } disk;
    struct FileUrl : Fetch {
        bool Get(const Pinned& p, const fs::path& to) override {
            std::error_code e; fs::create_directories(to.parent_path(), e);
            gets++; return p.url.rfind("file:///", 0) == 0 && fs::copy_file(fs::path(p.url.substr(8)), to, fs::copy_options::overwrite_existing, e);
        }
        int gets = 0; std::string members, signer = "Vendor";   // an "archive" holds, for each member, its own name
        bool lacks = false;
        bool Unpack(const fs::path& arc, const std::vector<std::string>& m, const fs::path& to) override {   // "*x": the archive keeps x below a folder of its own name
            std::error_code e;
            for (const auto& x : m) { members += x + " "; const fs::path at = to / (x[0] == '*' ? "Package 1/" + x.substr(1) : x); fs::create_directories(at.parent_path(), e); std::ofstream(at, std::ios::binary) << "pinned:" << x; }
            return fs::exists(arc) && !lacks;
        }
        bool Signed(const fs::path&, const std::string& name) override { return name == signer; }
        fs::path other;   // another program's folder that may have the same file
        bool Near(const Pinned&, const fs::path& to) override { std::error_code e; return fs::copy_file(other, to, fs::copy_options::overwrite_existing, e); }
    } net;
    {   // what the last line of an update says of the makers' files: what waits, did not come, or failed in this run, by its reason; not what was refused earlier, waits for another part or is in
        const auto is = [](const char* state, const char* why, bool ok = true) { return Heard{ { "2", state, why }, ok }; };
        CHECK_EQ(Undone({ { "artcnn", is("ready", "in use by kodi (pid 7)") }, { "content-model", is("click", "it could not be downloaded") }, { "cunny", is("ready", "in use by kodi (pid 7)") }, { "animesr", is("failed", "no picture", false) } }, "windows"),
            std::string("newer files are not in yet: ArtCNN, CuNNy (in use by kodi (pid 7)); CLIP ViT-B/32 (it could not be downloaded); AnimeSR (no picture)"));
        CHECK_EQ(Undone({ { "artcnn", is("in", "") }, { "cunny", is("failed", "an old word") }, { "animesr", is("waits", "the core does not take it") }, { "content-model", is("click", "") } }, "windows"), std::string());
    }
    {   // in use by a program is one thing to be told, that nobody could say it another: each as the page and Setup read it
        const auto line = [](const pm::update::Users& u) { Result r; r.inUse = true; r.nameless = u.Nameless(); r.why = u.Why(); return ResultJson({ Op::Repair, "xess" }, r); };
        pm::update::Users some("mpv.exe (pid 7)"), none; none.unsaid = pm::update::kNotAsked; some.unsaid = pm::update::kNotInTime;   // one was named before the rest came too late: it can be closed
        CHECK_MSG(line(some).find("unsaid") == std::string::npos && line(some).find("in use by mpv.exe") != std::string::npos && line(none).find("\"unsaid\": true, \"inUse\": true, \"why\": \"this system does not say") != std::string::npos, "%s %s", line(some).c_str(), line(none).c_str());
        CHECK_EQ(RunJson("provision", {}, {}, { "a" }), std::string("{\"op\": \"provision\", \"ok\": false, \"done\": [], \"failed\": [], \"inUse\": [\"a\"]}")); CHECK_EQ(RunJson("provision", {}, {}, {}, { "b" }), std::string("{\"op\": \"provision\", \"ok\": false, \"done\": [], \"failed\": [], \"inUse\": [], \"unsaid\": [\"b\"]}"));
        for (const auto& [os, has, lacks] : { std::tuple{ "windows", "core filter vsplugin", "app auto-data" }, { "linux", "parts/mpvnative parts/vsplugin parts/kodi parts/vlc parts/capture", "parts/app parts/setup" }, { "macos", "parts/kodi parts/vlc", "parts/app parts/setup parts/capture" } }) {   // whose programs are a player's
            Facts on; on.os = os; on.arch = "x64"; const auto all = PlayersFolders(on); const auto in = [&](std::string_view f) { return std::find(all.begin(), all.end(), f) != all.end(); }; std::string wrong;
            for (std::string_view f : pm::ListArg(has, ' ')) if (!in(f)) wrong += " lacks " + std::string(f); for (std::string_view f : pm::ListArg(lacks, ' ')) if (in(f)) wrong += " has " + std::string(f); CHECK_EQ(os + wrong, std::string(os)); }
    }
    {   // no network: one server has used up its tries without an answer; nobody else answered either
        struct Mute : Fetch {
            std::string asked;
            bool Get(const Pinned& p, const fs::path&) override { asked += "file " + p.rel + " "; Answered(p.url, false); return false; }
            bool Range(const std::string& url, uint64_t, uint64_t, const fs::path&, std::string&) override { asked += "part " + url + " "; return true; }
        } mute;
        mute.Answered("https://a.example/x.zip", false);
        const auto bring = [&](const std::string& rel, const std::string& url) {
            std::vector<Pinned> one(1); one[0].rel = rel; one[0].url = url; one[0].sha256 = std::string(64, 'a'); one[0].from = "m"; one[0].archive = std::string(64, 'b'); one[0].size = 1; std::vector<Loose> got;
            return Bring(root, root / "tmp", { root }, one, disk, mute, [](const char*, const std::string&) {}, got);
        };
        const std::string none = "could not be downloaded: there is no internet connection";
        CHECK_EQ("a server that never answered: " + bring("1", "https://a.example/x.zip") + " " + mute.asked, "a server that never answered: " + none + " ");
        CHECK_EQ("another one: " + bring("2", "https://b.example/y.zip") + " " + mute.asked, "another one: " + none + " part https://b.example/y.zip ");
        mute.Answered("https://c.example/z", true);
        CHECK_MSG(!mute.NoNetwork() && mute.Dead("https://b.example/w") && !mute.Dead("https://d.example/w"), "one server answers: the dead one stays out, the others get their tries");
    }
    {   // SHA-256, FIPS 180-4 test vectors (base/sha256.h)
    pm::Sha256 a; CHECK_EQ(a.HexUpper(), std::string("E3B0C44298FC1C149AFBF4C8996FB92427AE41E4649B934CA495991B7852B855"));
    pm::Sha256 b; b.Update("abc", 3); CHECK_EQ(b.HexUpper(), std::string("BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD"));
    pm::Sha256 c; const char* m = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"; c.Update(m, std::strlen(m));
    CHECK_EQ(c.HexUpper(), std::string("248D6A61D20638B8E5C026930C3E6039A33CE45964FF2167F6ECEDD419DB06C1"));
    pm::Sha256 d; std::string mil(1000000, 'a'); d.Update(mil.data(), 1000); d.Update(mil.data() + 1000, mil.size() - 1000);
    CHECK_EQ(d.HexUpper(), std::string("CDC76E5C9914FB9281A1C7E284D73E67F1809A48A497200E046D39CCC7112CD0"));
    }
    const fs::path inst = root / "install", fix = root / "fixture";
    fs::create_directories(fix);
    // a fixture catalogue span: one release row and one pin row whose folder lies outside every release folder (the real engine rows all
    // lie inside runtime's and meet the gap rule, last row); the pin data in the generated shape, written from rels
    const Item fx[] = { { "runtime", Type::Core, Provision::Required, "", "", "", "release", false, "runtime", "Runtime" },
                        { "xess", Type::Engine, Provision::Auto, "runtime", "", "", "pin:fixture", false, "addons/xess", "XeSS" } };
    std::vector<std::string> rels = { "addons/xess/../../outside.dll" };
    const auto pin = [&](const std::string& rel) { const std::string body = "pinned " + rel; std::ofstream(fix / fs::path(rel).filename(), std::ios::binary) << body; return Pinned{ rel, "file:///" + (fix / fs::path(rel).filename()).generic_string(), body, body.size() }; };
    const auto data = [&](const char* id, bool url) { std::string t = std::string("{\"") + id + "\": {\"files\": [";   // !url: archive members
        for (const auto& r : rels) { const Pinned p = pin(r); t += (t.back() == '[' ? "" : ", ") + std::string("{\"rel\": \"") + p.rel + (url ? "\", \"url\": \"" + p.url : std::string("\", \"from\": \"a.dll")) + "\", \"sha256\": \"" + p.sha256 + "\", \"size\": " + std::to_string(p.size) + "}"; }
        return t + "]}}"; };
    const auto run = [&](Op o, const char* id, By by = By::User, bool url = true) { return Execute(inst, { o, id, by }, fx, data("xess", url), disk, net, [](const char*, const std::string&, const std::string&) {}); };
    const auto rec = [&](const char* id) { const State s = Load(inst); const auto f = s.find(id); return f == s.end() ? std::string("none") : Word(f->second) + "/" + ByWord(f->second); };
    const Result dd = run(Op::Install, "xess");
    CHECK_EQ(!dd.ok && dd.why.rfind("a pinned file outside", 0) == 0 && !fs::exists(inst / "outside.dll") ? std::string() : "dotdot pin refused: got " + dd.why, std::string());
    rels = { "addons/xess2/a.dll" };
    const Result sib = run(Op::Install, "xess");
    CHECK_EQ(!sib.ok && sib.why.rfind("a pinned file outside", 0) == 0 && !fs::exists(inst / "addons/xess2") ? std::string() : "sibling folder refused: got " + sib.why, std::string());
    const Result relrow = Execute(inst, { Op::Install, "runtime", By::User }, fx, data("runtime", true), disk, net, [](const char*, const std::string&, const std::string&) {});
    CHECK_EQ(!relrow.ok && relrow.why == "release rows come through the update loop" && relrow.fetched.empty() ? std::string() : "release row refused: got " + relrow.why, std::string());
    rels = { "addons/xess/a.dll", "addons/xess/b.dll" };
    CHECK(run(Op::Install, "xess").fetched.size() == 2);
    std::ofstream(inst / "addons/xess/b.dll", std::ios::binary | std::ios::trunc) << "corrupted";
    const Result rep = run(Op::Repair, "xess");
    CHECK_EQ(rep.ok && rep.fetched == std::vector<std::string>{ "addons/xess/b.dll" } && ReadFile(inst / "addons/xess/b.dll") == "pinned addons/xess/b.dll" ? std::string() : std::string("repair re-fetches only the corrupted file"), std::string());
    {   // another program has the record open when an exchange writes it: for a moment, and the part goes in; for good (on Windows a reader stands in the way of it), and it stays out for that reason, not for a file of its own
        struct Reader : decltype(disk) {
            fs::path record; int ms = 0; bool once = false; std::ifstream open; std::thread lets;
            bool Write(const fs::path& p, const std::string& t) override { const bool ok = DiskFs::Write(p, t); if (!std::exchange(once, true)) { open.open(record); if (ms) lets = std::thread([this] { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); open.close(); }); } return ok; }
            ~Reader() { if (lets.joinable()) lets.join(); }
            bool RemoveFile(const fs::path& p) override { if (lets.joinable()) lets.join(); open.close(); return DiskFs::RemoveFile(p); }
        };
        const fs::path file = inst / "addons/xess/b.dll"; const auto put = [&](int ms) { std::ofstream(file, std::ios::binary | std::ios::trunc) << "corrupted"; Reader r; r.record = inst / kStateFile; r.ms = ms;
            const Result is = Execute(inst, { Op::Repair, "xess", By::User }, fx, data("xess", true), r, net, [](const char*, const std::string&, const std::string&) {}); return (is.ok ? "in " : "not in: " + is.why + ", ") + ReadFile(file); };
        CHECK_EQ("held for a moment: " + put(300), std::string("held for a moment: in pinned addons/xess/b.dll"));
#ifdef _WIN32
        CHECK_EQ("held for good: " + put(0), std::string("held for good: not in: xess: ") + kNotKept + ", corrupted");
        CHECK(run(Op::Repair, "xess").ok);
#endif
    }
    const Result core = run(Op::Uninstall, "runtime");   // a core row: refused, its installed dependants listed
    CHECK_EQ(!core.ok && core.why == "required: repair only" && core.dependants == std::vector<std::string>{ "xess" } && rec("runtime") == "none" ? std::string() : "core row refuses uninstall: got " + core.why, std::string());
    // the way back from a removal: uninstall then an explicit install of XeSS on an Intel stand-in (its plan skips, then wants it)
    const Facts a770 = Adapter(L"8086:56A0:Intel(R) Arc(TM) A770 Graphics", "");
    const bool un = run(Op::Uninstall, "xess").ok && !fs::exists(inst / "addons/xess/a.dll") && Ids(PlanProvision(a770, Load(inst)).want).find("xess") == std::string::npos;
    const std::string removed = rec("xess");
    const bool in = run(Op::Install, "xess").ok && Ids(PlanProvision(a770, Load(inst)).want).find("xess") != std::string::npos;
    CHECK_EQ(un && in && removed + " -> " + rec("xess") == "removed/user -> installed/user" ? std::string() : "uninstall then install flips removed -> installed: got " + removed + " -> " + rec("xess"), std::string());
    {   // what the operation wrote: every file that lies there, whole before it or fetched by it (Setup puts some in place first); out: none is named, what a newer version wrote stays
        const auto names = [&] { const State s = Load(inst); const Record& r = s.at("xess"); std::string t = std::to_string(r.files.size()) + (pm::components::Judge({ inst, s }, "xess", {}, [&](const fs::path& f) { return disk.Hash(f); }) ? " whole" : " not whole") + (r.rest.empty() ? "" : " kept"); return t + (r.passed.core.empty() ? "" : " passed"); };
        const std::string first = names();
        State s = Load(inst); s["xess"].files.clear(); s["xess"].rest = { { "ring", {} } }; CHECK(Save(inst, s));
        const std::string before = names(), gets = std::to_string(net.gets); const bool mended = run(Op::Repair, "xess").ok; const std::string after = names();
        s = Load(inst); s["xess"].passed = { "1.0", "32.1", "T1", {} }; CHECK(Save(inst, s)); const bool again = run(Op::Repair, "xess").ok; const std::string same = names();
        CHECK_EQ("the record after an operation: " + first + ", " + before + ", " + after + (mended && again && gets == std::to_string(net.gets) ? "" : " (not mended)") + ", " + same, std::string("the record after an operation: 2 whole, 0 not whole kept, 2 whole kept, 2 whole kept passed"));
        CHECK(run(Op::Uninstall, "xess").ok); const std::string out = names(); CHECK(run(Op::Install, "xess").ok);
        CHECK_EQ("out and in: " + out + ", " + names(), std::string("out and in: 0 not whole kept, 2 whole kept"));
        std::vector<Pinned> like(1); like[0].rel = "addons/like/a.dll"; like[0].copy = "addons/xess/a.dll"; Record c(Status::Installed, By::Auto, ""); c.lost.emplace_back();   // its pin knows no hash; a lost start of the files before
        std::vector<Loose> loose; const std::string why = Bring(inst, inst / "tmp", { inst }, like, disk, net, [](const char*, const std::string&) {}, loose); Describe(c, Pins(inst, like, {}), false);
        CHECK_EQ("a copied file: " + why + (c.lost.empty() ? "" : "still lost ") + c.files[0].sha256, "a copied file: " + ReadFile(inst / "addons/xess/a.dll"));
        std::vector<Pinned> near1(1); near1[0].rel = "addons/near/a.bin"; near1[0].url = "file:///none"; std::string said;   // another program's file is taken when it is the pinned one, and only then
        for (const char* text : { "pinned:near", "another" }) {
            std::ofstream(net.other = inst / "other.bin", std::ios::binary) << text; if (near1[0].sha256.empty()) { near1[0].sha256 = disk.Hash(net.other); near1[0].size = fs::file_size(net.other); }
            loose.clear(); said += Bring(inst, inst / "tmp", { inst }, near1, disk, net, [](const char*, const std::string&) {}, loose).empty() ? "taken " : "not taken ";
        }
        net.other.clear(); CHECK_EQ(said, std::string("taken not taken "));
    }
    {   // a file the code knows by its hash stands in the core's `knows` (schema/components.json), so an update keeps it on the cards that need it; and no line outlives its hash
        std::map<std::string, std::map<std::string, std::string>> at;   // kind -> hash -> where (built_in_hashes.cmake)
        std::ifstream in(rows::Table("built_in_hashes.txt")); for (std::string kind, sha, where; in >> kind >> sha >> where;) at[kind][sha] += " " + where;
        std::string lacks, stale; int ties = 0;
        for (const auto& [sha, where] : at["source"]) if (at["pin"].count(sha)) { ties++; if (!at["knows"].count(sha)) lacks += where; }
        for (const auto& [sha, where] : at["knows"]) if (!at["source"].count(sha)) stale += " " + sha;
        CHECK_EQ("a hash without a knows line:" + lacks + ", a knows line without its hash:" + stale + (ties ? "" : ", nothing was read"), std::string("a hash without a knows line:, a knows line without its hash:"));
        CHECK_MSG(at["weights"].size() == 1 && at["weights"].begin()->second.find("nvidia-vfx-pin.json") != std::string::npos, "NVIDIA's weights of quality Medium: the engine and the pin name %zu", at["weights"].size());
    }
    {   // a unit that lies here without a record gets the one its manifest gives, and a reader says yes; what the user removed, what is moved and an equal record stay
        const fs::path d = root / "lying"; fs::create_directories(d / "runtime"); std::ofstream(d / "runtime/a.dll", std::ios::binary) << "body";
        std::ofstream(d / "runtime" / kManifestFile, std::ios::binary) << "version=7\r\nfile 00 4 a.dll\r\n"; const Facts here; std::string t;
        for (const char* was : { "", "installed", "removed", "moving" }) {
            State s; if (*was) s["runtime"] = Record(*was == 'r' ? Status::Removed : Status::Installed, By::User, was); if (*was == 'm') s["runtime"].moving = true;
            Lying(s, { d, fx, nullptr, here }); Lying(s, { d, fx, nullptr, here });
            const Record& r = s["runtime"]; t += Word(r) + "/" + ByWord(r) + " " + r.version + " " + std::to_string(r.files.size()) + (Judge(Installed{ d, s }, "runtime", {}, HashOf()) ? " yes, " : " no, ");
        }
        CHECK_EQ(t, std::string("installed/auto 7 1 yes, installed/user 7 1 yes, removed/user  0 no, installed/user  0 no, "));
    }
    {   // the file that is gone is the part's mark too: the record says it was set up, so a repair brings it
        const fs::path d = root / "marked", from = root / "marked.new"; std::ofstream(from, std::ios::binary) << "body"; std::string t;
        const Item one[] = { { "part", Type::Tool, Provision::Auto, "", "", "", "pin:fixture", false, "part", "Part", "windows", "", "", "part/a.dll" } };
        const std::string pin = "{\"part\": {\"files\": [{\"rel\": \"part/a.dll\", \"url\": \"file:///" + from.generic_string() + "\", \"sha256\": \"" + disk.Hash(from) + "\", \"size\": 4}]}}";
        for (Op op : { Op::Install, Op::Repair }) {
            fs::remove(d / "part/a.dll"); const Result r = Execute(d, { op, "part", By::User }, one, pin, disk, net, [](const char*, const std::string&, const std::string&) {});
            t += (r.ok ? "ok" : r.why) + (ReadFile(d / "part/a.dll") == "body" ? " there, " : " not there, ");
        }
        CHECK_EQ(t, std::string("ok there, ok there, "));
    }
    {   // no card is seen: what a card needs stays; another card: it goes
        State s; s["nvidia-dlss"] = Record(Status::Installed, By::Auto, ""); std::string goes;
        for (const wchar_t* card : { L"1414:008C:Microsoft Basic Display Adapter", L"1002:7550:AMD Radeon RX 9070 XT" }) goes += (" " + Ids(PlanProvision(Adapter(card, ""), s).want) + " ").find(" nvidia-dlss ") == std::string::npos ? "goes " : "stays ";
        CHECK_EQ(goes, std::string("stays goes "));
    }
    // an Auto install over the user's `wanted` keeps by:user (the RTX 4090 plan still wants it)
    State w; CHECK(UserChoices("xess=wanted", w) && Save(inst, w));
    const bool autoIn = run(Op::Install, "xess", By::Auto).ok && Ids(PlanProvision(Adapter(L"10DE:2684:NVIDIA GeForce RTX 4090", ""), Load(inst)).want).find("xess") != std::string::npos;
    CHECK_EQ(autoIn && rec("xess") == "installed/user" ? std::string() : "an Auto install keeps a user's wanted: got " + rec("xess"), std::string());
    {   // a file that failed here is tried again once a person repairs the part, not by Auto
        State s = Load(inst); Record& r = s["xess"]; r.refused = { { FilesId(r), "", "", "", "", "crashed", {} } }; CHECK(Save(inst, s)); std::string t;
        for (By by : { By::Auto, By::User }) { CHECK(run(Op::Repair, "xess", by).ok); t += Judge(Find(Load(inst), "xess")) ? "yes " : "no "; }
        CHECK_EQ("refused, repaired: " + t, std::string("refused, repaired: no yes "));
    }
    // Reinstall (over the user's removal) and Fresh: every file removed, then fetched
    CHECK(run(Op::Uninstall, "xess").ok);
    const Result re = run(Op::Reinstall, "xess"), fr = run(Op::Fresh, "xess");
    CHECK_EQ(re.removed.size() == 2 && re.fetched.size() == 2 && fr.removed.size() == 2 && fr.fetched.size() == 2 && rec("xess") == "installed/user" ? std::string() : "reinstall and fresh remove then fetch: got " + rec("xess"), std::string());
    // a pin can only name a file: a "." pin is refused, a folder pin removes nothing and the record stays installed
    rels = { "." };
    const Result dot = run(Op::Uninstall, "xess");
    CHECK_EQ(!dot.ok && dot.why.rfind("a pinned file outside", 0) == 0 && fs::exists(inst / "addons/xess/a.dll") ? std::string() : "a dot pin is refused: got " + dot.why, std::string());
    rels = { "addons/xess/sub" }; fs::create_directories(inst / "addons/xess/sub");
    const Result dir = run(Op::Uninstall, "xess");
    CHECK_EQ(!dir.ok && fs::exists(inst / "addons/xess/a.dll") && rec("xess") == "installed/user" ? std::string() : "a folder pin is not removed: got " + rec("xess"), std::string());
    // Repair never installs a row with no record; an Auto uninstall of a row the user wants is refused
    rels = { "addons/xess/a.dll", "addons/xess/b.dll" };
    CHECK(Save(inst, {}));
    const Result norec = run(Op::Repair, "xess");
    CHECK_EQ(!norec.ok && rec("xess") == "none" ? std::string() : "repair without a record: got " + rec("xess"), std::string());
    CHECK(Save(inst, w));
    const Result autoUn = run(Op::Uninstall, "xess", By::Auto);
    CHECK_EQ(!autoUn.ok && rec("xess") == "wanted/user" && fs::exists(inst / "addons/xess/a.dll") ? std::string() : "auto uninstall of a user's row: got " + rec("xess"), std::string());
    // a member (from) of a row that pins no archive is refused
    const Result arcUn = run(Op::Uninstall, "xess"), arcIn = run(Op::Install, "xess", By::User, false);
    CHECK_EQ(arcUn.ok && arcUn.removed.size() == 2 && !fs::exists(inst / "addons/xess/a.dll") ? std::string() : "removal passes: got " + arcUn.why, std::string());
    CHECK_EQ(!arcIn.ok && arcIn.why.rfind("a pinned file outside its folder or without its sha256", 0) == 0 && arcIn.fetched.empty() ? std::string() : "a member without its archive is refused: got " + arcIn.why, std::string());
    // in use per acted row's folder: a module held in another row's folder does not block this row; one in its own folder refuses it
    disk.held = inst / "runtime" / "core.dll";
    const Result other = run(Op::Install, "xess");
    CHECK_EQ(other.ok && !other.inUse ? std::string() : "a held file in another row's folder does not block: got " + other.why, std::string());
    disk.held = inst / "addons" / "xess" / "a.dll";
    const Result own = run(Op::Reinstall, "xess");
    CHECK_EQ(!own.ok && own.inUse && own.why == "in use by player (pid 7)" && own.removed.empty() && own.fetched.empty() ? std::string() : "a held file in this row's folder refuses it in use: got " + own.why, std::string());
    disk.held.clear();
    {   // a release row one of Setup's steps sets up, from the installed release's own package (its signed list: the test key's signature is the list itself)
        const fs::path o = root / "own"; const std::string sha(64, 'A');
        const auto b64 = [](const std::string& t) { return pm::B64({ t.begin(), t.end() }); };
        net.rsa = [](const auto&, const auto&, const std::string& data, const auto& sig) { return std::string(sig.begin(), sig.end()) == data ? "" : pm::kNotSigned; };
        const auto put = [](const fs::path& f, const std::string& t) { fs::create_directories(f.parent_path()); std::ofstream(f, std::ios::binary) << t; };
        const auto release = [&](const char* tag) { return std::string("{\"schema\": 3, \"release\": \"1\", \"repository\": \"file:///") + fix.generic_string() + "\", \"tag\": \"" + tag + "\", \"components\": [{\"name\": \"vsplugin\", \"version\": \"1\", \"url\": \"p.zip\", \"sha256\": \"" + sha + "\"}]}"; };
        put(o / "app" / kKeyFile, "<Modulus>" + b64("m") + "</Modulus><Exponent>" + b64("e") + "</Exponent>");
        const auto web = [&](const std::string& list, const std::string& sig, const std::string& zip, bool keeps = true) {   // the list the install keeps, and the packages of its release
            fs::remove_all(o / kTemp);
            for (const char* f : { pm::install_root::kReleaseJsonA, pm::install_root::kReleaseJsonSigA }) fs::remove(o / f);
            if (keeps) { put(o / pm::install_root::kReleaseJsonA, list); put(o / pm::install_root::kReleaseJsonSigA, b64(sig)); }
            put(fix / "releases/download/v1/p.zip", zip); };
        // what is wrong with the list or the package: nothing is unpacked
        const struct { const char* label; std::string sig, zip; bool keeps, lacks; std::string want; } rows[] = {
            { "a copy that does not say its release", release("v1"), sha, false, false, "this copy does not say which release it came from; set it up again from a download" },
            { "a wrong signature", "another", sha, true, false, "the kept list of the installed release is refused: the signature does not match the release key" },
            { "a changed package", release("v1"), "changed", true, false, "its archive is not the expected one" },
            { "a package that cannot be unpacked", release("v1"), sha, true, true, "its archive could not be unpacked" },
        };
        for (const auto& k : rows) { web(release("v1"), k.sig, k.zip, k.keeps); net.lacks = k.lacks; fs::path stage;
            CHECK_EQ(std::string(k.label) + ": " + BringUnit(o, kCatalogue, kCatalogue[CatalogueIndex("vsplugin")], o / kTemp, disk, net, stage), std::string(k.label) + ": " + k.want); net.lacks = false; }
        pm::JValue pd; std::string pe; CHECK(pm::JsonParse("{}", pd, pe)); Facts amd; amd.vendor = 0x1002;
        // a release row one of Setup's steps sets up: the host asks Setup for that step alone; its mark says whether the part is there (Setup leaves
        // no record), and a new one is brought from the installed release's own package before the old one goes. The rows follow on each other
        struct Steps : Verb {
            fs::path o; TestFs& disk; FileUrl& net; std::string calls; bool stays = false, nothing = false;
            Steps(const fs::path& r, TestFs& d, FileUrl& n) : o(r), disk(d), net(n) {}
            fs::path mark() const { return o / "vsplugin/manifest.txt"; }
            std::string Ready(const Item& it) override { fs::path stage; const std::string why = BringUnit(o, kCatalogue, it, o / kTemp, disk, net, stage); calls += why.empty() && fs::is_directory(stage / it.folder) ? "package " : "none "; return why; }
            int Run(const char* v, const Item& it, bool) override {
                calls += std::string(v) + ":" + it.step + " "; std::error_code e;
                if (*v == 'i' && !nothing) { fs::create_directories(mark().parent_path(), e); std::ofstream(mark()) << "version=1"; }
                if (*v == 'u' && !stays) fs::remove(mark(), e);
                return *v == 'i' ? (nothing ? kNothingHere : 0) : *v == 'u' && stays;
            }
        } steps(o, disk, net);
        const std::string ours = release("v1"), theirs = release("v2");
        struct StepRow { const char* label; Op op; bool there, stays, nothing, other; const char* want; };
        for (const StepRow& k : { StepRow{ "Setup's part, no record of it: out", Op::Uninstall, true, false, false, false, "ok | uninstall:mpv | removed/user 0" },
                                  StepRow{ "once more: nothing to ask", Op::Uninstall, false, false, false, false, "ok |  | removed/user 0" },
                                  StepRow{ "the way back", Op::Install, false, false, false, false, "ok | package install:mpv | installed/user 1" },
                                  StepRow{ "anew", Op::Reinstall, true, false, false, false, "ok | package ask:mpv uninstall:mpv install:mpv | installed/user 1" },
                                  StepRow{ "its package cannot be had: it stays", Op::Reinstall, true, false, false, true, "VapourSynth plugin: its archive could not be fetched | none | installed/user 1" },
                                  StepRow{ "Setup could not take it out", Op::Uninstall, true, true, false, false, "VapourSynth plugin could not be removed (exit 1) | uninstall:mpv | installed/user 1" },
                                  StepRow{ "no player here any more", Op::Reinstall, true, false, true, false, "VapourSynth plugin: nothing here to set it up from (its player or the unpacked download is missing) | package ask:mpv uninstall:mpv install:mpv | failed/user 0" } }) {
            const std::string& l = k.other ? theirs : ours; web(l, l, sha);
            if (k.there) { fs::create_directories(steps.mark().parent_path()); std::ofstream(steps.mark()) << "version=1"; }
            steps.calls.clear(); steps.stays = k.stays; steps.nothing = k.nothing;
            const Result r = Execute(o, { k.op, "vsplugin", By::User }, kCatalogue, "{}", disk, net, [](const char*, const std::string&, const std::string&) {}, &steps);
            const Record rec = Load(o)["vsplugin"]; if (!steps.calls.empty()) steps.calls.pop_back();
            CHECK_EQ(std::string(k.label) + ": " + (r.ok ? "ok" : r.why) + " | " + steps.calls + " | " + Word(rec) + "/" + ByWord(rec) + " " + (fs::exists(steps.mark()) ? "1" : "0"), std::string(k.label) + ": " + k.want);
        }
        State gone = Load(o); gone["vsplugin"] = Record(Status::Installed, By::User, ""); Save(o, gone);
        CHECK_MSG(!LoadSeen(o).count("vsplugin"), "a part of Setup's that is gone since is not listed as there");
        put(o / "vapoursynth/lib/site-packages/vapoursynth/vsscript.dll", "x");
        CHECK_MSG(LoadSeen(o).count("vapoursynth") && !LoadSeen(o).count("vapoursynth-python"), "pinned rows Setup lays down itself are there when their marks are");
        for (const bool no : { false, true }) {   // a repair in the app gave them records by Auto: a plan keeps them, and the user's No to the one takes the other along
            const State s = { { "vapoursynth", Record(no ? Status::Removed : Status::Installed, no ? By::User : By::Auto, "") }, { "vapoursynth-python", Record(Status::Installed, By::Auto, "") } };
            std::string out; for (const Action& a : PlanProvision(amd, s).skipped) if (a.act) out += std::string(kCatalogue[a.row].id) + " ";
            CHECK_EQ("goes: " + out, std::string(no ? "goes: vapoursynth-python " : "goes: "));
        }
        put(o / "plex/plex.json", "{}");   // Plex by its other way (the swapped libmpv), set up by Setup: the list shows it, and a plan leaves it to Setup
        const std::string lists = ListJson(o, amd, LoadSeen(o), {}); const size_t pl = lists.find("\"plexnative\"");
        CHECK(pl != lists.npos && lists.substr(pl, lists.find('}', pl) - pl).find("\"status\": \"installed\", \"by\": \"auto\"") != lists.npos);
        for (const Request& q : pm::components::Provision(o, PlanProvision(amd, LoadSeen(o)), LoadSeen(o), kCatalogue, pd, disk)) CHECK_MSG(q.id != "plexnative" && q.id != "vsplugin", "Setup's own steps are not asked for by its provision: %s", q.id.c_str());
    }
    // one archive, its members into the runtime's folder: they join its manifest (a DLL that is new there is optional= too) and leave it again
    {
        const fs::path rt = root / "arch"; const Item ax[] = { { "runtime", Type::Core, Provision::Required, "", "", "", "release", false, "runtime", "Runtime" },
                                                               { "part", Type::Engine, Provision::Auto, "runtime", "", "", "pin:fixture", false, "runtime/part", "Part" } };
        std::ofstream(fix / "a.zip", std::ios::binary) << "the archive";
        const std::string base = "version=1\r\noptional=old.dll\r\nfile AA 2 base.dll\r\n", added = "version=1\r\noptional=old.dll|part\\a.dll\r\nfile AA 2 base.dll\r\nfile pinned:in/a.dll 5 part\\a.dll\r\nfile pinned:in/b.txt 5 part\\b.txt\r\n";
        const auto pins = [&](const std::string& from, const char* sha = "the archive") { return "{\"part\": {\"url\": \"file:///" + (fix / "a.zip").generic_string() + "\", \"sha256\": \"" + sha + "\", \"signer\": \"Vendor\", \"files\": [{\"rel\": \"runtime/part/a.dll\", \"from\": \"" + from +
            "\", \"sha256\": \"pinned:" + from + "\", \"size\": 5}, {\"rel\": \"runtime/part/b.txt\", \"from\": \"in/b.txt\", \"sha256\": \"pinned:in/b.txt\", \"size\": 5}]}}"; };
        const auto go = [&](Op o, const std::string& p) { net.gets = 0; net.members.clear(); const Result r = Execute(rt, { o, "part", By::User }, ax, p, disk, net, [](const char*, const std::string&, const std::string&) {});
            return (r.ok ? "ok" : r.why + (r.file.empty() ? "" : " (" + r.file + ")")) + "/" + std::to_string(net.gets) + "/" + net.members + (fs::exists(rt / "runtime/part/a.dll") ? "/there" : "/none"); };
        const auto list = [&] { return ReadFile(rt / "runtime/manifest.txt"); };
        const auto listed = [&](const std::string& done) { return done + " " + list(); };   // the operation first, then the manifest
        CHECK_EQ(go(Op::Install, pins("in/a.dll")), std::string("part: the runtime is not installed/0//none"));
        fs::create_directories(rt / "runtime"); std::ofstream(rt / "runtime/manifest.txt", std::ios::binary) << base;
        for (const char* bad : { "../a.dll", "in/../../a.dll", "/a.dll", "C:/a.dll", "in\\\\a.dll", "-C", "@list" })   // a member's path is an unpacker's argument
            CHECK_EQ(go(Op::Install, pins(bad)).rfind("a pinned file outside its folder", 0) == 0 && list() == base ? std::string() : std::string("a member path is refused: ") + bad, std::string());
        CHECK_EQ(go(Op::Install, pins("in/a.dll", "another archive")), std::string("part: could not be downloaded: its archive is not the expected one (runtime/part/a.dll)/1//none"));
        net.signer = "Somebody";
        CHECK_EQ(go(Op::Install, pins("in/a.dll")), std::string("part: a file of it is not validly signed by Vendor (runtime/part/a.dll)/1/in/a.dll in/b.txt /none"));
        net.signer = "Vendor"; fs::remove_all(rt / kTemp);
        CHECK_EQ(list(), base);
        CHECK_EQ(listed(go(Op::Install, pins("in/a.dll"))), "ok/1/in/a.dll in/b.txt /there " + added);
        CHECK_EQ(listed(go(Op::Repair, pins("in/a.dll"))), "ok/0//there " + added);
        // a runtime being built beside the installed one takes the whole files from there; a copy follows the file it is a copy of
        net.gets = 0; std::vector<Pinned> files; pm::JValue pd; std::string pe; CHECK(pm::JsonParse(pins("in/a.dll"), pd, pe) && Resolve(ax[1], pd, files).empty());
        std::vector<Pinned> copy(1); Pinned& beside = copy[0]; beside.rel = "runtime/part/c.dll"; beside.copy = "runtime/part/a.dll"; CHECK(SafePin(beside, "runtime/part"));
        const auto quiet = [](const char*, const std::string&) {}; const Place built{ rt / "built", 8 };
        std::vector<Loose> got; const auto lay = [&] { for (const Loose& g : got) disk.Move(g.at, built.of(g.rel)); got.clear(); };
        CHECK_EQ(Bring(rt, rt / "tmp", built, files, disk, net, quiet, got), std::string()); CHECK(got.size() == files.size() && !fs::exists(rt / "built")); lay();   // it only stages
        CHECK_EQ(std::to_string(net.gets) + ReadFile(rt / "built/part/a.dll"), std::string("0pinned:in/a.dll"));
        CHECK_EQ(Bring(rt, rt / "tmp", built, copy, disk, net, quiet, got), std::string()); lay();
        CHECK_EQ(ReadFile(rt / "built/part/c.dll"), std::string("pinned:in/a.dll"));
        // the part changes (a.dll and the owner's list) and the power goes after every single change of the disk: what may be loaded is whole, old or new, with its
        // own list, and so is what the next start finds; asked again it is the new one
        {
            const std::string newer = std::string(added).replace(added.find("pinned:in/a.dll"), 15, "pinned:in/c.dll"); std::string wrong; int k = 0;
            const auto set = [&] { const std::string a = ReadFile(rt / "runtime/part/a.dll"), l = list(); return a == "pinned:in/a.dll" && l == added ? "old" : a == "pinned:in/c.dll" && l == newer ? "new" : "MIXED"; };
            for (bool whole = false; !whole; k++) {
                go(Op::Repair, pins("in/a.dll")); whole = true; disk.left = k;
                try { go(Op::Repair, pins("in/c.dll")); } catch (int) { whole = false; }
                disk.left = -1;
                const State s = Load(rt); const bool moving = s.at("part").moving; const std::string loads = moving ? "none" : set();
                const std::string left = Finish(rt, disk).why, ends = set(), again = go(Op::Repair, pins("in/c.dll"));
                if (loads == "MIXED" || !left.empty() || ends == "MIXED" || set() != std::string("new") || again.rfind("ok", 0) || Load(rt).at("part").moving || fs::exists(rt / pm::install_root::kMovingJsonA)) wrong += std::to_string(k) + ": loads " + loads + ", ends " + ends + " " + left + again + " | ";
            }
            std::printf("components: a part's change cut after each of %d changes\n", k - 1);
            CHECK_EQ(wrong.empty() && k > 8 ? std::string() : std::to_string(k) + " " + wrong, std::string());
            CHECK_EQ(listed(go(Op::Repair, pins("in/a.dll"))).substr(0, 3), std::string("ok/"));
            {   // the part's exchange broke off at any step, and a program holds the part: a part of another folder is set up, repaired and taken out beside it, whatever breaks off then; the held one waits, and with it a part whose folder has the same list
                const Item ay[] = { ax[0], ax[1], { "twin", Type::Engine, Provision::Auto, "runtime", "", "", "pin:fixture", false, "runtime/twin", "Twin" }, { "far", Type::Engine, Provision::Auto, "", "", "", "pin:fixture", false, "far", "Far" } }; std::string bad; int waited = 0, backs = 0;
                const auto more = [&](const char* v) { std::string p = pins("in/c.dll"); p.pop_back(); for (const char* x : { "runtime/twin", "far" }) p += std::string(", \"") + (*x == 'f' ? "far" : "twin") + "\": {\"files\": [{\"rel\": \"" + x + "/t.dll\", \"text\": \"" + v + "\", \"sha256\": \"" + v + "\", \"size\": 2}]}"; return p + "}"; };
                const auto now = [&](Op o, const char* id, const char* v) { const Result r = Execute(rt, { o, id, By::User }, ay, more(v), disk, net, [](const char*, const std::string&, const std::string&) {}); return r.ok ? std::string("ok") : (r.inUse ? "in use: " : "") + r.why; };
                const auto far = [&] { return fs::exists(rt / "far/t.dll") ? ReadFile(rt / "far/t.dll") : std::string("none"); }; const std::string newer = std::string(added).replace(added.find("pinned:in/a.dll"), 15, "pinned:in/c.dll"), held = "in use: in use by player (pid 7)";
                const auto broken = [&](int k) { go(Op::Repair, pins("in/a.dll")); now(Op::Install, "far", "t1"); disk.left = k; bool whole = true; try { go(Op::Repair, pins("in/c.dll")); } catch (int) { whole = false; } disk.left = -1; disk.held = rt / "runtime/part/a.dll"; return whole; };
                const auto ends = [&](const std::string& what, const std::string& may) {   // the program closes: the part that waited is the new one, whole
                    disk.held.clear(); const std::string left = Finish(rt, disk).why, is = ReadFile(rt / "runtime/part/a.dll"), other = far();
                    if (!left.empty() || fs::exists(rt / pm::install_root::kMovingJsonA) || is != "pinned:in/c.dll" || may.find(other) == may.npos || list() != newer) bad += what + ": " + left + " " + is + " " + other + ", may be " + may + " " + list() + "\n"; };
                for (int k = 0;; k++) {
                    const bool whole = broken(k); if (Finish(rt, disk).ok) { disk.held.clear(); if (whole) break; continue; }
                    waited++; const std::string at = "step " + std::to_string(k); std::string did; for (const auto& [o, v] : { std::pair{ Op::Repair, "t2" }, { Op::Uninstall, "t2" }, { Op::Install, "t1" } }) { did += now(o, "far", v) + " "; did += far() + " "; }
                    if (did != "ok t2 ok none ok t1 ") bad += at + ", the other folder: " + did + "\n";
                    for (const char* id : { "part", "twin" }) if (const std::string no = now(Op::Install, id, "t1"); no != held) bad += at + ", " + id + ": " + no + "\n";
                    ends(at, "t1");
                    const auto whole2 = [&](const std::string& what, const std::string& may) {   // the next run, the program still open: the second one has ended by itself, in its old files or its new ones, and a player may load it; the first one waits on
                        const State s = Load(rt); const Record& r = s.at("far"); const std::string t = far();
                        if (r.moving || r.status != Status::Installed || may.find(t) == may.npos || !s.at("part").moving || !fs::exists(rt / pm::install_root::kMovingJsonA)) bad += what + ", the first still waits: far is " + t + (r.moving ? ", marked" : "") + " " + Word(r) + (s.at("part").moving ? "" : ", the first is not marked") + "\n"; };
                    for (const bool lost : { false, true }) for (int j = 0;; j++) {   // the power goes at any step of the second one, with both in the journal; lost: and its new files that lay ready are gone, so it goes back, alone
                        const std::string what = at + " then " + std::to_string(j) + (lost ? ", its files lost" : ""); broken(k); bool all = true; disk.left = j; try { now(Op::Repair, "far", "t2"); } catch (int) { all = false; } disk.left = -1;
                        if (lost && !all) { std::error_code e; for (fs::directory_iterator i(rt / kTemp, e), none; !e && i != none; i.increment(e)) if (i->path().filename().string().rfind("beside", 0) == 0) fs::remove_all(i->path(), e); }
                        Finish(rt, disk); whole2(what, all ? "t2" : "t1 t2"); ends(what, all ? "t2" : "t1 t2"); if (all) break;
                    }
                    {   // the other way round: a program has the second one's file open and none the first one's. The first ends, the second waits
                        broken(k); disk.left = 2; try { now(Op::Repair, "far", "t2"); } catch (int) {} disk.left = -1; disk.held = rt / "far/t.dll"; const Result r = Finish(rt, disk); const State s = Load(rt); const std::string a = ReadFile(rt / "runtime/part/a.dll");
                        if (r.ok || r.why != "in use by player (pid 7)" || s.at("part").moving || a != "pinned:in/c.dll" || list() != newer || !s.at("far").moving) bad += at + ", the second alone is held: " + r.why + " " + a + (s.at("part").moving ? ", the first is marked" : "") + (s.at("far").moving ? "" : ", the second is not") + "\n"; ends(at + ", the second held", "t1 t2");
                    }
                    {   // the first one goes back, for want of its new files: the second one's files and its record stay to the letter
                        broken(k); now(Op::Repair, "far", "t2"); const std::string had = RecordText(Load(rt).at("far")); fs::remove_all(rt / kTemp); disk.held.clear(); const std::string left = Finish(rt, disk).why, a = ReadFile(rt / "runtime/part/a.dll"); backs += a == "pinned:in/a.dll";
                        if (!left.empty() || fs::exists(rt / pm::install_root::kMovingJsonA) || far() != "t2" || RecordText(Load(rt).at("far")) != had || Load(rt).at("part").moving || list() != (a == "pinned:in/a.dll" ? added : newer)) bad += at + ", the first goes back: " + left + " " + a + " " + far() + " " + list() + "\n";
                    }
                }
                now(Op::Uninstall, "far", "t1"); CHECK_EQ(bad, std::string()); CHECK_MSG(waited > 4 && backs > 0, "it waited after %d steps, and went back %d times", waited, backs);
            }
            {   // a version without a file that the one before had: the file goes, from the folder and from the runtime's list, and comes back with that version. One that another part's record names stays
                std::string less = pins("in/a.dll"); const size_t b = less.find(", {\"rel\": \"runtime/part/b.txt\""); less.erase(b, less.find("]", b) - b);
                const auto one = [&] { const std::string done = go(Op::Repair, less).substr(0, 5); return done + (fs::exists(rt / "runtime/part/b.txt") ? "b lies there" : "no b") + (list().find("b.txt") == std::string::npos ? "" : ", listed"); };
                const std::string gone = one(); CHECK_EQ(gone + " | " + listed(go(Op::Repair, pins("in/a.dll"))), "ok/0/no b | ok/0/in/b.txt /there " + added);
                State m = Load(rt); m["other"].Set(Status::Installed, By::Auto, ""); m["other"].files = { { "runtime/part/b.txt", 5, "BB", {} } }; CHECK(Save(rt, m)); CHECK_EQ(one(), std::string("ok/0/b lies there, listed")); m = Load(rt); m.erase("other"); CHECK(Save(rt, m)); go(Op::Repair, pins("in/a.dll"));
            }
            // on trial until a player says that it runs; its note goes into the record and is gone
            const bool tried = Load(rt).at("part").trying;
            CHECK(WriteNote(rt, { "part", "7-1", kPassed, "", FilesId(Load(rt).at("part")), "core", "driver", "2026-12-16T00:00:00Z", "" }));
            TakeNotes(rt, rt, [](const std::string&) { return true; });
            CHECK(tried && !Load(rt).at("part").trying && !Load(rt).at("part").passed.date.empty() && ReadNotes(rt).empty());
            // a maker's part is on trial until a player ran a method that lives on its files
            const Item lives[] = { { "maker", Type::Engine, Provision::Auto, "", "", "", "pin:fixture", false, "maker", "Maker", "windows", "", "", "", "part/m.one" } };
            State m = Load(rt); Record& x = m["maker"]; x.Set(Status::Installed, By::Auto, ""); x.files = { { "maker/a.dll", 1, std::string(64, 'A'), {} } }; x.trying = true; CHECK(Save(rt, m));
            for (const auto& [method, ends] : { std::pair{ "m.two", false }, { "m.one", true } }) {
                CHECK(WriteNote(rt, { "part", "7-2", kPassed, method, FilesId(Load(rt).at("part")), "core", "driver", "2026-12-16T00:00:01Z", "" })); TakeNotes(rt, rt, [](const std::string&) { return true; }, lives);
                const Record r = Load(rt).at("maker"); CHECK_MSG(r.trying != ends && r.passed.date.empty() != ends, "a player ran %s: the maker's part is%s on trial", method, r.trying ? "" : " not");
            }
            m = Load(rt); m.erase("maker"); CHECK(Save(rt, m));
            // a method that ran here with the version before and does not with the new one: that version goes back, the part that changed last and no other; else the method alone is barred
            const Item makers[] = { { "one", Type::Engine, Provision::Auto, "", "", "", "pin:fixture", false, "one", "One", "windows", "", "", "", "part/m.one|part/m.two" },
                                    { "two", Type::Engine, Provision::Auto, "", "", "", "pin:fixture", false, "two", "Two", "windows", "", "", "", "part/m.one" } };
            struct Blame { const char* label; const char* ran; bool trying, both; std::vector<std::array<const char*, 4>> notes; const char* want; };   // ran: the driver the version before ran with; process, state, pass before, method
            const Blame blames[] = {
                { "two lost starts", "driver", true, false, { { "1", "started", "", "m.one" }, { "2", "started", "", "m.one" } }, "one back, bars m.one" },
                { "it said no, twice", "driver", true, false, { { "1", "failed", "", "m.one" }, { "2", "failed", "", "m.one" } }, "one back" },
                { "it said no once", "driver", true, false, { { "1", "failed", "", "m.one" } }, "stays" },
                { "one player, twice", "driver", true, false, { { "1", "failed", "", "m.one" }, { "1", "failed", "", "m.one" } }, "stays" },
                { "a pass between", "driver", true, false, { { "1", "failed", "", "m.one" }, { "2", "passed", "", "m.one" }, { "3", "failed", "", "m.one" } }, "stays" },
                { "a pass in that player before", "driver", true, false, { { "1", "failed", "T", "m.one" }, { "2", "failed", "T", "m.one" } }, "stays" },
                { "two of its methods, once each", "driver", true, false, { { "1", "failed", "", "m.one" }, { "2", "failed", "", "m.two" } }, "stays" },
                { "not known to have run here", "", true, false, { { "1", "started", "", "m.one" }, { "2", "started", "", "m.one" } }, "stays, bars m.one" },
                { "it ran on another card", "driver@1002:7550", true, false, { { "1", "started", "", "m.one" }, { "2", "started", "", "m.one" } }, "stays, bars m.one" },
                { "it ran on this card", "driver@10DE:2B85", true, false, { { "1", "started", "", "m.one" }, { "2", "started", "", "m.one" } }, "one back, bars m.one" },
                { "it ran with another driver", "31.0", true, false, { { "1", "started", "", "m.one" }, { "2", "started", "", "m.one" } }, "stays, bars m.one" },
                { "not on trial", "driver", false, false, { { "1", "started", "", "m.one" }, { "2", "started", "", "m.one" } }, "stays, bars m.one" },
                { "two parts on trial", "driver", true, true, { { "1", "started", "", "m.one" }, { "2", "started", "", "m.one" } }, "stays, bars m.one" },
            };
            const State clean = Load(rt);
            for (const Blame& b : blames) {
                State st = clean; st["part"].refused.clear(); st["part"].lost.clear();
                for (const char* id : { "one", "two" }) {
                    Record& r = st[id]; r.Set(Status::Installed, By::Auto, ""); r.version = "2"; r.files = { { std::string(id) + "/new.dll", 1, std::string(64, 'B'), {} } };
                    r.trying = b.trying && (*id == 'o' || b.both); r.was = Before{ "1", "", { { std::string(id) + "/old.dll", 1, std::string(64, 'A'), {} } }, {}, {} };
                    if (const std::string ran = b.ran; !ran.empty()) Pass(r.was->passed, { "core", ran.substr(0, ran.find('@')), ran.find('@') == ran.npos ? "" : ran.substr(ran.find('@') + 1) }, "2026-12-15T00:00:00Z", { "part/m.one", "part/m.two" });
                }
                CHECK(Save(rt, st)); int second = 0;
                for (const auto& n : b.notes) {   // each player closes before the next one starts
                    CHECK(WriteNote(rt, { "part", n[0], n[1], n[3], FilesId(Load(rt).at("part")), "core", "driver", "2026-12-16T00:00:0" + std::to_string(++second) + "Z", "", n[2], "10DE:2B85" }));
                    TakeNotes(rt, rt, [](const std::string&) { return false; }, makers);
                }
                const State l = Load(rt); std::string got, bars;
                for (const char* id : { "one", "two" }) if (pm::components::Judge(&l.at(id), { "core", "driver" }).use == Use::Refused) got += std::string(id) + " back";
                for (const Refusal& y : l.at("part").refused) bars += ", bars " + y.method;
                CHECK_EQ(std::string(b.label) + ": " + (got.empty() ? "stays" : got) + bars, std::string(b.label) + ": " + b.want);
            }
            CHECK(Save(rt, clean));
            CHECK(Served({ "nvidia-dlss", "rife" }) == (std::map<std::string, std::set<std::string>>{ { "core", { "core/nvidia.dlss" } }, { "core-dml", { "core-dml/veyra.rife" } } }));
        }
        CHECK_EQ(listed(go(Op::Uninstall, pins("in/a.dll"))), "ok/0//none " + base);
        // the user's: a file where one of the part goes is kept beside it, and the part's removal leaves both his files and the folder
        const fs::path at = rt / "runtime/part"; fs::create_directories(at); for (const char* n : { "b.txt", "mine.conf" }) std::ofstream(at / n, std::ios::binary) << "u";
        const auto his = [&] { std::string s; for (const char* n : { "a.dll", "b.txt", "b.txt.yours", "mine.conf" }) s += !fs::exists(at / n) ? "-" : ReadFile(at / n) == "u" ? "u" : "p"; return s; };
        go(Op::Install, pins("in/a.dll")); const std::string with = his(); go(Op::Uninstall, pins("in/a.dll"));
        CHECK_EQ("the user's files in, out: " + with + " " + his(), std::string("the user's files in, out: ppuu --uu"));
    }
    {   // an update's units: the records go with the files, in and back; the first update finds records without files
        namespace update = pm::update;
        const fs::path up = root / "update"; const update::Rows units(kRows);
        struct Real : TestFs { std::string Hash(const fs::path& p) override { std::string h; uint64_t n = 0; return fs::is_regular_file(p) && pm::Sha256::File(p.string(), h, n) ? h : ""; } } real;
        const auto put = [&](const fs::path& at, const std::string& body) { fs::create_directories(at.parent_path()); std::ofstream(at, std::ios::binary) << body; return "file " + real.Hash(at) + " " + std::to_string(body.size()) + " "; };
        const auto unit = [&](const fs::path& at, const std::string& id, const std::string& v) {
            std::string list = "version=" + v + "\r\n" + put(at / "own.dll", id + v) + "own.dll\r\n";
            put(at / kManifestFile, list); };
        struct Asked : update::Checks { std::string fails; std::optional<std::string> After(const update::Row& r) override { return fails == r.id ? "fails" : ""; } } checks;
        const auto judge = [&] { std::string t; const Installed in = ReadInstalled(up); for (const char* id : { "core", "filter" }) { const Verdict v = Judge(in, id, {}, [&](const fs::path& p) { return real.Hash(p); }); t += (v ? std::string("yes ") : v.why + " ") + Find(in.records, id)->version + ", "; } return t; };
        const auto goTo = [&](const std::string& v, const char* fails) {
            std::vector<update::Staged> st; checks.fails = fails;
            for (const char* id : { "core", "filter" }) { const fs::path dir = up / "staging" / id; unit(dir, id, v); std::vector<update::StagedFile> l; for (const fs::path& f : update::FilesBelow(dir)) l.push_back({ f, real.Hash(dir / f) }); st.push_back({ update::IndexOf(units, id), v, dir, l }); }
            const auto there = [&](const update::Row& r) { update::Installed i; i.present = true; i.files.push_back({ kManifestFile, "" }); for (const File& f : Listed(up, r.folder, i.version)) i.files.push_back({ fs::path(f.path).lexically_relative(r.folder), f.sha256 }); return i; };
            update::Apply(units, up, st, there, real, checks, [](const update::Record&) {}, Marks(up)); return judge(); };
        for (const char* id : { "core", "filter" }) unit(up / id, id, "1");
        CHECK_EQ("back from the first: " + goTo("2", "filter"), std::string("back from the first: yes 1, yes 1, "));
        CHECK_EQ("in: " + goTo("2", ""), std::string("in: yes 2, yes 2, "));
        CHECK_EQ("what lies in previous: " + Load(up).at("core").was.value_or(Before{}).version, std::string("what lies in previous: 1"));
        CHECK_EQ("back: " + goTo("3", "filter"), std::string("back: yes 2, yes 2, "));
    }
    // Provision brings a PC to its plan: the engine's own rows only (runtime is a release row, gap lies in its folder, which is not there), installed
    // where missing, repaired where recorded, removed after the user's choice even though that choice replaced the installed record
    const fs::path pv = root / "provision";
    const Item px[] = { { "runtime", Type::Core, Provision::Required, "", "", "", "release", false, "runtime", "Runtime" },
                        { "gap", Type::Engine, Provision::Auto, "runtime", "", "", "pin:fixture", false, "runtime/gap", "Gap" },
                        { "xess", Type::Model, Provision::Auto, "", "", "", "pin:fixture", false, "addons/xess", "Model" } };
    rels = { "addons/xess/a.dll", "addons/xess/b.dll" };
    pm::JValue parsed; std::string perr; CHECK(pm::JsonParse(data("xess", true), parsed, perr));
    const auto provision = [&](const char* user) { std::string t; State s = Load(pv); CHECK(UserChoices(user, s) && Save(pv, s));
        for (const Request& q : pm::components::Provision(pv, PlanProvision({}, s, px), s, px, parsed, disk)) {
            const Result r = Execute(pv, q, px, data("xess", true), disk, net, [](const char*, const std::string&, const std::string&) {});
            t += (t.empty() ? "" : " ") + std::string(kOps[int(q.op)]) + ":" + q.id + (r.ok ? "" : "!" + r.why) + "/" + std::to_string(r.fetched.size() + r.removed.size()); }
        return t; };
    const std::string p1 = provision(""), p2 = provision(""), p3 = provision("xess=removed"), p4 = provision(""), p5 = provision("xess=auto");
    CHECK_EQ(p1 + " | " + p2 + " | " + p3 + " | " + p4 + " | " + p5, std::string("install:xess/2 | repair:xess/0 | uninstall:xess/2 |  | install:xess/2"));
    {   // "a/b" (any one will do), a processor's own files, a file that is text, and what a change makes out of date (resets)
        const auto row = [](const char* id, const char* needs, const char* folder, bool dep = false, const char* arch = "") { return Item{ id, Type::Engine, dep ? Provision::Dependency : Provision::Auto, needs, "", "", "pin:x", false, folder, id, "windows", arch }; };
        const Item af[] = { row("dml", "", "m/b", true), row("a", "", "m/a", true), row("b", "dml", "m/b", true), row("ep", "a", "m/ep"), row("x64", "a", "m/x64", false, "x64"), row("up", "a/b", "m/up") };
        const auto one = [&](const std::string& id, const std::string& rel, const std::string& more = "") { const Pinned p = pin(rel);
            return "\"" + id + "\": {\"resets\": \"m/bench.json\", \"files\": [{\"rel\": \"" + rel + "\", \"url\": \"" + p.url + "\", \"sha256\": \"" + p.sha256 + "\", \"size\": 1}" + more + "]}"; };
        const std::string anyPins = "{" + one("dml", "m/b/dml.dll") + ", " + one("a", "m/a/a.dll") + ", " + one("a@arm64", "m/a/arm.dll") + ", " + one("b", "m/b/b.dll") + ", " +
            one("ep", "m/ep/ep.dll", ", {\"rel\": \"m/ep/ep.json\", \"text\": \"said\", \"sha256\": \"said\", \"size\": 4}") + ", " + one("x64", "m/x64/x.dll") + ", " + one("up", "m/up/up.bin") + "}";
        pm::JValue ap; CHECK(pm::JsonParse(anyPins, ap, perr));
        const auto mute = [](const char*, const std::string&, const std::string&) {};
        const auto go = [&](const fs::path& d, const char* ep, const std::string& arch) {   // ep: "" = Auto decides, else its user's record
            State s = Load(d); if (*ep) s["ep"] = Record(Status::Removed, By::User, ""); else if (s.count("ep") && s["ep"].by == By::User) s.erase("ep");
            CHECK(Save(d, s)); Facts f; f.arch = arch; std::string t;
            for (const Request& q : pm::components::Provision(d, PlanProvision(f, s, af), s, af, ap, disk, arch)) { const Result r = Execute(d, q, af, anyPins, disk, net, mute, nullptr, f); t += (t.empty() ? "" : " ") + std::string(kOps[int(q.op)]) + ":" + q.id + (r.ok ? "" : "!" + r.why); }
            return t; };
        const fs::path d = root / "any", e = root / "arm"; const auto measured = [&](const fs::path& x) { std::ofstream(x / "m/bench.json") << "ms"; };
        CHECK_EQ("any: " + go(d, "", "x64"), std::string("any: install:a install:ep install:x64 install:up"));
        CHECK_EQ("text: " + ReadFile(d / "m/ep/ep.json"), std::string("text: said"));
        measured(d); const std::string same = go(d, "", "x64"); CHECK_EQ("resets: nothing changed " + std::to_string(fs::exists(d / "m/bench.json")) + " " + same, std::string("resets: nothing changed 1 repair:a repair:ep repair:x64 repair:up"));
        const std::string arm = go(e, "", "arm64"); CHECK_EQ("arch: " + arm + (fs::exists(e / "m/a/arm.dll") && !fs::exists(e / "m/a/a.dll") ? " own files" : " the other's files"), std::string("arch: install:a install:ep install:up own files"));
        measured(e);
        CHECK_EQ("any: " + go(e, "no", "arm64"), std::string("any: uninstall:ep install:dml install:b repair:up uninstall:a"));   // what takes its place first
        CHECK_EQ("resets: a change " + std::to_string(fs::exists(e / "m/bench.json")), std::string("resets: a change 0"));
        CHECK_EQ("any: " + go(e, "", "arm64"), std::string("any: install:a install:ep repair:up uninstall:b uninstall:dml"));
        const fs::path u = root / "alone"; const Result r = Execute(u, { Op::Install, "up", By::User }, af, anyPins, disk, net, mute);   // the user's add brings what it needs
        const State got = Load(u); CHECK_EQ("any: " + std::to_string(r.fetched.size()) + (got.count("b") && got.at("b").by == By::Auto && got.count("dml") && !got.count("a") ? " b, dml by Auto" : " ?"), std::string("any: 3 b, dml by Auto"));
        // ... also a part that Auto brings for itself, which never came; for Auto that one has its own turn
        const Item two[] = { row("sdk", "", "m/sdk"), row("full", "sdk", "m/full") }; const std::string both = "{" + one("sdk", "m/sdk/s.dll") + ", " + one("full", "m/full/f.dll") + "}";
        for (const By by : { By::User, By::Auto }) { const fs::path at = root / (by == By::User ? "sdk-user" : "sdk-auto"); const Result x = Execute(at, { Op::Install, "full", by }, two, both, disk, net, mute); const State s = Load(at);
            CHECK_MSG(x.ok && Is(s, two[0], Status::Installed) == (by == By::User) && (by != By::User || s.at("sdk").by == By::Auto), "a part asked for by %s: %s, %zu files", by == By::User ? "a person" : "Auto", x.why.c_str(), x.fetched.size()); }
        const Result gone = Execute(root / "sdk-user", { Op::Uninstall, "sdk", By::User, true }, two, both, disk, net, mute); const State no = Load(root / "sdk-user");
        CHECK_MSG(gone.ok && Is(no, two[0], Status::Removed, true) && Is(no, two[1], Status::Removed, true), "what goes along with a part the user removes stays removed: %s", gone.why.c_str());
        // a requirement that only Windows can meet asks nothing on Linux
        const std::string sr = "{" + one("artcnn", "pmml/graphs/anime-sr/a.onnx") + ", " + one("directml", "pmml/ort/directml/d.dll") + ", " + one("onnxruntime-directml", "pmml/ort/directml/o.dll") + "}";
        for (const char* os : { "windows", "linux" }) { Facts f; f.os = os; const Result x = Execute(root / "sr" / os, { Op::Install, "artcnn", By::User }, kCatalogue, sr, disk, net, mute, nullptr, f);
            CHECK_EQ(std::string(os) + ": " + x.why + std::to_string(x.fetched.size()), std::string(os) + ": " + (*os == 'w' ? "3" : "1")); }
    }
    // a row that became two: the new one takes the files that lie here, nothing is loaded; a second look changes nothing
    {
        const Item two[] = { { "one", Type::Engine, Provision::Auto, "", "", "", "pin:x", false, "x/one", "One" }, { "rest", Type::Engine, Provision::Auto, "one", "", "", "pin:x", false, "x/one", "Rest" } };
        const auto mute = [](const char*, const std::string&, const std::string&) {}; Facts here;
        for (const char* n : { "a", "b", "c", "d" }) std::ofstream(fix / (std::string("split-") + n), std::ios::binary) << n;
        const auto file = [&](const char* n, const char* bytes = nullptr) { const std::string b = bytes ? bytes : n; return std::string("{\"rel\": \"x/one/") + n + "\", \"url\": \"file:///" + (fix / ("split-" + b)).generic_string() + "\", \"sha256\": \"" + b + "\", \"size\": 1}"; };
        const auto parts = [&](const char* b) { return "{\"one\": {\"version\": \"1\", \"files\": [" + file("a") + "]}, \"rest\": {\"version\": \"7\", \"files\": [" + file("b", b) + ", " + file("c") + "]}}"; };
        for (const auto& [label, b, want] : { std::tuple{ "one of them never came: only that one is loaded", "gone", "one 1: a | rest : b needs repair user trying refused again: no, loaded 1" }, { "as the list pins them", "b", "one 1: a | rest 7: b c user trying refused again: no, loaded 0" }, { "one of them has other bytes: only that one is loaded", "d", "one 1: a | rest : b c user trying refused again: no, loaded 1" } }) {
            const fs::path l = root / "split" / b; const bool gone = *b == 'g'; std::string err;
            const std::string whole = "{\"one\": {\"version\": \"1\", \"files\": [" + file("a") + ", " + file("b") + (gone ? std::string() : ", " + file("c")) + "]}}", now = parts(gone ? "b" : b);
            pm::JValue pj; CHECK(pm::JsonParse(now, pj, err));
            CHECK(Execute(l, { Op::Install, "one", By::User }, std::span(two, 1), whole, disk, net, mute).ok);
            State s = Load(l); Record& r = s.at("one"); r.trying = true; r.refused.push_back({ FilesId(r), "1", "c", "d", "", "x", "", "m", {} });
            Newest n; n.taken["one"] = *[&] { pm::JValue w; CHECK(pm::JsonParse(whole, w, err)); return std::make_shared<pm::JValue>(*w.get("one")); }(); Put(s, n);
            std::string got; CHECK(Split(s, pj, two, here)); CHECK(Save(l, s)); s = Load(l);
            for (const auto& [id, x] : s) { got += (got.empty() ? "" : " | ") + id + " " + x.version + ":"; for (const File& f : x.files) got += " " + fs::path(f.path).filename().string(); if (id == "rest") got += std::string(x.status == Status::Failed ? " needs repair" : "") + (x.by == By::User ? " user" : "") + (x.trying ? " trying" : "") + (x.refused.size() == 1 && x.refused[0].files == FilesId(x) ? " refused" : ""); }
            CHECK_EQ(std::to_string(NewestOf(s).taken.at("one").get(kFiles)->a.size()), std::string("1"));
            got += std::string(" again: ") + (Split(s, pj, two, here) ? "yes" : "no"); net.gets = 0; CHECK(Execute(l, { s.count("rest") ? Op::Repair : Op::Install, "rest", By::Auto }, two, now, disk, net, mute).ok);   // as Provision asks
            CHECK_EQ(std::string(label) + ", then: " + Load(l).at("rest").version + Word(Load(l).at("rest")), std::string(label) + ", then: 7installed");
            CHECK_EQ(std::string(label) + ": " + got + ", loaded " + std::to_string(net.gets) + (fs::exists(l / "x/one/b.yours") ? ", the old one left beside it" : ""), std::string(label) + ": " + want);
        }
    }
    // the list a user sees (ListJson): per row its state, the operations allowed now (the main one first), the version there > the newer one, the download,
    // who keeps it (k), goes with it (g) and comes back with it (c); one operation's outcome is the next row's start
    {
        const fs::path l = root / "list"; const auto mute = [](const char*, const std::string&, const std::string&) {};
        const Item lc[] = { { "base", Type::Core, Provision::Required, "", "", "", "release", false, "base", "Base" }, { "dep", Type::Engine, Provision::Dependency, "", "", "", "pin:x", false, "x/dep", "Dep" },
                            { "part", Type::Engine, Provision::Auto, "dep", "", "", "pin:x", false, "x/part", "Part" }, { "top", Type::Engine, Provision::Offer, "part", "", "", "pin:x", false, "x/top", "Top" },
                            { "nv", Type::Engine, Provision::Auto, "", "rtx", "", "pin:x", false, "x/nv", "Nv" }, { "sw", Type::Engine, Provision::Auto, "", "", "HelixFg", "pin:x", false, "x/sw", "Sw" },
                            { "win", Type::Engine, Provision::Auto, "", "", "", "system:x", false, "x/win", "Win" } };
        const auto pins = [&](const char* v) { std::string t = "{"; for (const char* id : { "dep", "part", "top", "nv", "sw" }) t += std::string(t.size() > 1 ? ", " : "") + "\"" + id + "\": {\"version\": \"" + v + "\", \"files\": [{\"rel\": \"x/" + id + "/a\", \"text\": \"" + v + "\", \"sha256\": \"" + v + "\", \"size\": 7}]}"; return t + "}"; };
        struct ListRow { const char *label, *op, *id, *pins; bool along; const char* want; };
        for (const ListRow& k : { ListRow{ "fresh", "", "", "1", false, "base:outside:: dep:absent::1 part:absent:install:1 top:absent:install:1 nv:unfit::1 sw:off::1 win:outside::" },
                                  ListRow{ "a part and what it needs", "install", "part", "1", false, "base:outside:: dep:installed:repair,reinstall:1 k=Part g=Part part:installed:repair,reinstall,uninstall:1 top:absent:install:1 nv:unfit::1 sw:off::1 win:outside::" },
                                  ListRow{ "one on top of it", "install", "top", "1", false, "base:outside:: dep:installed:repair,reinstall:1 k=Part,Top g=Top,Part part:installed:repair,reinstall,uninstall:1 g=Top top:installed:repair,reinstall,uninstall:1 nv:unfit::1 sw:off::1 win:outside::" },
                                  ListRow{ "newer files", "", "", "2", false, "base:outside:: dep:update:repair,reinstall:1>2 k=Part,Top g=Top,Part part:update:repair,reinstall,uninstall:1>2 g=Top top:update:repair,reinstall,uninstall:1>2 nv:unfit::2 sw:off::2 win:outside::" },
                                  ListRow{ "one brought up to date", "repair", "part", "2", false, "base:outside:: dep:update:repair,reinstall:1>2 k=Part,Top g=Top,Part part:installed:repair,reinstall,uninstall:2 g=Top top:update:repair,reinstall,uninstall:1>2 nv:unfit::2 sw:off::2 win:outside::" },
                                  ListRow{ "others need it: not without them", "uninstall", "part", "2", false, "=" },
                                  ListRow{ "out with what needs it", "uninstall", "part", "2", true, "base:outside:: dep:update:repair,reinstall:1>2 part:removed:install:2 top:removed:install:2 c=Part nv:unfit::2 sw:off::2 win:outside::" },
                                  ListRow{ "the way back", "install", "top", "2", false, "base:outside:: dep:update:repair,reinstall:1>2 k=Part,Top g=Top,Part part:installed:repair,reinstall,uninstall:2 g=Top top:installed:repair,reinstall,uninstall:2 nv:unfit::2 sw:off::2 win:outside::" } }) {
            static std::string last; const std::string ps = pins(k.pins); std::string err, got; pm::JValue pj, v; CHECK(pm::JsonParse(ps, pj, err));
            if (*k.op) { const size_t o = std::find(std::begin(kOps), std::end(kOps), std::string(k.op)) - std::begin(kOps); const Result r = Execute(l, { Op(o), k.id, By::User, k.along }, lc, ps, disk, net, mute); CHECK_MSG(r.ok == (*k.want != '='), "list, %s: %s", k.label, r.why.c_str()); }
            Facts f; f.unlocksOff = { "HelixFg" }; CHECK(pm::JsonParse(ListJson(l, f, Load(l), pj, lc), v, err));
            const auto join = [](const pm::JValue* a) { std::string t; for (const pm::JValue& x : a->a) t += (t.empty() ? "" : ",") + x.s; return t; };
            for (const pm::JValue& r : v.get("rows")->a) {
                got += (got.empty() ? "" : " ") + r.str("id") + ":" + r.str("state") + ":" + join(r.get("ops")) + ":" + r.str("version") + (r.str("newer").empty() ? "" : ">" + r.str("newer"));
                for (const auto& [key, tag] : { std::pair{ "neededBy", " k=" }, { "goes", " g=" }, { "comes", " c=" } }) if (const std::string n = join(r.get(key)); !n.empty()) got += tag + n;
                if (pj.get(r.str("id").c_str()) && (r.get("files")->n != 1 || r.get("size")->n != 7)) got += " size?";
            }
            CHECK_EQ(std::string(k.label) + ": " + got, std::string(k.label) + ": " + (*k.want == '=' ? last : k.want)); last = got;
        }
        for (const bool equal : { true, false }) {   // the very files under another number are no update, and take the list's number; another file is one
            std::string ps = pins(equal ? "2" : "3"); for (size_t i = 0; (i = ps.find("\"version\": \"", i)) != ps.npos; i += 14) ps.insert(i + 12, "9.");
            pm::JValue pj; std::string err; CHECK(pm::JsonParse(ps, pj, err)); const std::string t = ListJson(l, {}, Load(l), pj, lc), top = t.substr(t.find("\"id\": \"top\""), 420);
            const std::string want = equal ? "\"version\": \"9.2\", \"newer\": \"\"" : "\"version\": \"2\", \"newer\": \"9.3\"";
            CHECK_MSG(top.find(equal ? "\"state\": \"installed\"" : "\"state\": \"update\"") != top.npos && top.find(want) != top.npos, "list, %s files under another number: %s", equal ? "equal" : "other", top.c_str());
        }
        State old = Load(l); old["top"].version = ""; pm::JValue pj; std::string err; CHECK(pm::JsonParse(pins("3"), pj, err));   // a record that does not say its version: its bytes say that the list has others; without files no update is claimed
        { const std::string t = ListJson(l, {}, old, pj, lc), top = t.substr(t.find("\"id\": \"top\""), 420); CHECK_MSG(top.find("\"state\": \"update\"") != top.npos, "list: other files under no version: %s", top.c_str()); } old["top"].files.clear();
        const std::string t = ListJson(l, {}, old, pj, lc); const size_t at = t.find("\"id\": \"top\"");
        CHECK_MSG(t.find("\"state\": \"installed\"", at) != t.npos && t.find("\"state\": \"update\"") < at, "list: an update is claimed without a recorded version");
        std::string cm = pins("4"); for (size_t i = 0; (i = cm.find("\"files\"", i)) != cm.npos; i += 24) cm.insert(i, "\"commit\": true, "); CHECK(pm::JsonParse(cm, pj, err));
        const std::string c = ListJson(l, {}, Load(l), pj, lc), part = c.substr(c.find("\"id\": \"part\""), 420);
        CHECK_MSG(part.find("\"state\": \"update\"") != part.npos && part.find("\"version\": \"\", \"newer\": \"\"") != part.npos, "a commit is no version: %s", part.c_str());
    }
    // a dependency row is not removed while rows installed or wanted on this PC require it: refused by name, only those rows listed
    const auto depUn = [&](const State& st) { const fs::path d = root / "dep"; fs::create_directories(d); CHECK(Save(d, st));
        return Execute(d, { Op::Uninstall, "helixsr-common", By::User }, kCatalogue, "{}", disk, net, [](const char*, const std::string&, const std::string&) {}).why; };
    const std::string dep1 = depUn({ { "helixsr-fg", Record(Status::Installed, By::Auto, "") } });
    const std::string dep2 = depUn({ { "helixsr-fg", Record(Status::Installed, By::Auto, "") }, { "helixsr-fsr4lite", Record(Status::Wanted, By::User, "") } });
    CHECK_EQ(dep1 == "Still needed by: HelixSR frame generation" ? std::string() : "dependency refusal, one row on this PC: got " + dep1, std::string());
    CHECK_EQ(dep2 == "Still needed by: HelixSR frame generation, HelixSR FSR 4 Lite" ? std::string() : "dependency refusal, rows on this PC only: got " + dep2, std::string());
    // script rows (Linux, macOS) through the hosts' one command body: a fake script that knows install and uninstall (else 64) and exits
    // as told; every row in turn: label, command, the user's choices, the script's exit for vlc, the calls it got for vlc, vlc's record
    struct Script : Verb {
        int code = 0; bool agrees = false; std::string calls, lacks;
        std::string Ready(const Item&) override { return lacks; }
        int Run(const char* v, const Item& it, bool agreed) override {
            if (std::string_view(it.id) != "vlc") return kNothingHere;
            calls += (calls.empty() ? "" : " ") + std::string(v) + (agreed ? "+" : "");
            if (std::string_view(v) == "ask") return agrees ? 0 : code;
            return std::string_view(v) != "install" && std::string_view(v) != "uninstall" ? 64 : code == kNothingHere && *v == 'u' ? 0 : code;   // "nothing for it here" is install's answer
        }
    } script;
    const fs::path lin = root / "linux";
    const auto command = [&](const char* c, const char* user, const char* op = "") { Args a; a.command = std::string(c).substr(0, std::string_view(c).find(' ')); a.dryRun = a.command != c; a.user = user; a.op = op; a.id = "vlc"; a.ids = a.command == "adopt" ? "vlc" : ""; a.os = "linux"; a.root = lin;
        return Command(a, { disk, net, &script, [](const fs::path&) { return std::make_shared<int>(0); }, [](const fs::path&, std::string&) { return true; }, [](const std::string&) {} }); };
    struct Step { const char* label; const char* command; const char* user; const char* op; int code; int rc; const char* calls; const char* record; };
    const Step steps[] = {
        { "nothing for it here: no record", "provision", "", "", 3, 0, "install", "none" },
        { "script row runs its verb", "provision", "", "", 0, 0, "install", "installed/auto" },
        { "an installed part with nothing here now stays as it is", "provision", "", "", 3, 0, "install", "installed/auto" },
        { "a part that failed: the run says so", "provision", "", "", 1, 1, "install", "failed/auto" },
        { "the next run sets it up", "provision", "", "", 0, 0, "install", "installed/auto" },
        { "a script that cannot remove ends the run, its record stays", "provision", "vlc=removed", "", 1, 1, "uninstall", "installed/auto" },
        { "a dry run writes and runs nothing", "provision --dry-run", "vlc=removed", "", 0, 0, "", "installed/auto" },
        { "wanted on an installed part makes it the user's", "provision", "vlc=wanted", "", 0, 0, "install", "installed/user" },
        { "a user's No takes it out", "provision", "vlc=removed", "", 0, 0, "uninstall", "removed/user" },
        { "removed part stays removed", "provision", "", "", 0, 0, "", "removed/user" },
        { "a No without our record runs nothing", "run", "", "uninstall", 0, 0, "", "removed/user" },
        { "the user's install wins over the removal", "run", "", "install", 0, 0, "install", "installed/user" },
        { "reinstall: out, then in", "run", "", "reinstall", 0, 0, "ask uninstall install+", "installed/user" },
        { "a script that cannot remove keeps the record", "run", "", "uninstall", 1, 1, "uninstall", "installed/user" },
        { "repair without its files fails", "run", "", "repair", 3, 1, "install", "installed/user" },
        { "reinstall with its question open takes nothing out", "run", "", "reinstall", 3, 1, "ask", "installed/user" },
        { "... nor does a No at it", "run", "", "fresh", 4, 1, "ask", "installed/user" },
        { "repair runs install again; a failure is recorded", "run", "", "repair", 1, 1, "install", "failed/user" },
        { "declined at its question = a user's No", "provision", "", "", 4, 0, "install", "removed/user" },
        { "adopt never beats a record", "adopt", "", "", 0, 0, "", "removed/user" },
    };
    for (const Step& k : steps) {
        script.code = k.code; script.calls.clear();
        const int rc = command(k.command, k.user, k.op);
        const State s = Load(lin); const auto v = s.find("vlc");
        const std::string got = v == s.end() ? "none" : Word(v->second) + "/" + ByWord(v->second);
        CHECK_EQ(rc == k.rc && script.calls == k.calls && got == k.record ? std::string() : std::string(k.label) + ": got " + std::to_string(rc) + " '" + script.calls + "' " + got, std::string());
    }
    {   // a whole run ends with one line for all of it. A No to a part one of Setup's steps sets up (Plex on Windows) takes it out, and is only noted where this install never set it up
        struct Steps : Verb { int code = 0; std::string calls; int Run(const char* v, const Item& it, bool) override { calls += std::string(v) + " " + it.id; return code; } } setup;
        const fs::path win = root / "whole"; fs::create_directories(win);
        const auto no = [&](int code) { Args a; a.command = "provision"; a.os = "windows"; a.root = win; a.json = true; a.user = "plexnative=removed"; setup.code = code; setup.calls.clear(); std::string last;
            const int rc = Command(a, { disk, net, &setup, [](const fs::path&) { return std::make_shared<int>(0); }, [](const fs::path&, std::string& t) { t = "{}"; return true; }, [&](const std::string& l) { last = l; } });
            return std::to_string(rc) + " '" + setup.calls + "' " + kStatus[int(Load(win)["plexnative"].status)] + " " + last; };
        const auto line = [](bool ok, const char* done, const char* failed) { return std::string("{\"op\": \"provision\", \"ok\": ") + (ok ? "true" : "false") + ", \"done\": [" + done + "], \"failed\": [" + failed + "], \"inUse\": []}"; };
        CHECK_EQ(no(0), "0 '' removed " + line(true, "", ""));
        fs::create_directories(win / "plexnative"); std::ofstream(win / "plexnative" / "manifest.txt") << "component=plexnative"; CHECK(Save(win, { { "plexnative", Record(Status::Installed, By::Auto, "") } }));
        CHECK_EQ(no(1), "1 'uninstall plexnative' installed " + line(false, "", "\"plexnative\""));
        CHECK_EQ(no(0), "0 'uninstall plexnative' removed " + line(true, "\"plexnative\"", ""));
        net.stopped = true; CHECK_EQ(no(0), std::string("1 'uninstall plexnative' removed {\"op\": \"provision\", \"ok\": false, \"why\": \"stopped\", \"done\": [\"plexnative\"], \"failed\": [], \"inUse\": []}")); net.stopped = false;   // ended by the user: the last line says so, and what was done before
        for (const bool mute : { false, true }) {   // a part somebody uses stands under those in use, or under those nobody could say it of
            CHECK(Save(win, { { "plexnative", Record(Status::Installed, By::Auto, "") } })); disk.held = win / "plexnative"; disk.mute = mute; const std::string got = no(0); disk.held.clear(); disk.mute = false;
            CHECK_EQ(got, "1 '' installed " + std::string("{\"op\": \"provision\", \"ok\": false, \"done\": [], \"failed\": [], \"inUse\": [") + (mute ? "], \"unsaid\": [\"plexnative\"]}" : "\"plexnative\"]}"));
        }
    }
    {   // a list older than the program: a part this PC should have and that the list does not name is said, once, and the run is not done. An empty list says nothing (one whose folder is not there is no word either: gap, above)
        const fs::path old = root / "older"; const auto prov = [&](const char* list, bool dry, By by = By::User) { fs::remove_all(old); fs::create_directories(old);
            Args a; a.command = "provision"; a.os = "windows"; a.arch = "x64"; a.root = old; a.gpu = L"8086:56A0:Intel(R) Arc(TM) A770 Graphics"; a.ids = "xess"; a.json = true; a.dryRun = dry; a.by = by; std::string said;
            const int rc = Command(a, { disk, net, &script, [](const fs::path&) { return std::make_shared<int>(0); }, [&](const fs::path&, std::string& t) { t = list; return true; }, [&](const std::string& l) { said += "\n" + l; } }); return std::to_string(rc) + said; };
        const std::string no = std::string(", \"why\": \"no pinned files for xess: PushMPC's list of parts does not name it. Run Setup to repair PushMPC\", \"fetched\": [], \"removed\": [], \"dependants\": []}"), one = "\n{\"op\": \"install\", \"id\": \"xess\", \"ok\": false",
            last = "\n{\"op\": \"provision\", \"ok\": false, \"done\": [], \"failed\": [\"xess\"], \"inUse\": []}", none = "0\n{\"op\": \"provision\", \"ok\": true, \"done\": [], \"failed\": [], \"inUse\": []}"; const char* older = R"({"another": {"files": []}})";
        for (const By by : { By::User, By::Auto }) CHECK_EQ(prov(older, false, by), (by == By::User ? "1" : "0") + one + ", \"absent\": true" + no + last);   // where nobody asked it is no reason to run again
        CHECK_EQ(prov(older, true), "1" + one + ", \"absent\": true" + no);
        CHECK_EQ(prov("{}", false), none);
        // the real parts and the real list: whose files stand on it is said by the part's own data, every one of those is on it for each system and processor, and no kind of card hears that one is missing;
        // from a list without a part whoever should have it hears that one alone
        std::ifstream f(rows::Table("pins.json"), std::ios::binary); std::stringstream b; b << f.rdbuf(); pm::JValue real; std::string bad; CHECK(pm::JsonParse(b.str(), real, bad) && real.get("artcnn"));
        size_t onList = 0; std::string wrong; for (const Item& it : kCatalogue) for (const char* arch : { "x64", "arm64" }) if (OnArch(it, arch) && !IsScript(it)) { onList += OnList(it); if (OnList(it) != (PinRow(it, real, arch) != nullptr)) wrong += std::string(" ") + it.id + "@" + arch; }
        CHECK_EQ(wrong, std::string()); CHECK(onList > 40);
        const auto missing = [&](const pm::JValue& list, const wchar_t* gpu, const char* os, const char* arch) { Args a; a.command = "provision"; a.os = os; a.arch = arch; a.root = old; a.gpu = gpu; a.json = a.dryRun = true; std::string ids; int asked = 0;
            (void)Command(a, { disk, net, &script, [](const fs::path&) { return std::make_shared<int>(0); }, [&](const fs::path&, std::string& t) { t = JsonText(list); return true; }, [&](const std::string& l) { pm::JValue v; std::string e; ++asked; if (pm::JsonParse(l, v, e) && !v.boolean("ok")) ids += v.str("id") + " "; else if (!v.get("id")) ids += l; } });
            return ids + (asked ? "" : "nothing was asked"); };
        fs::remove_all(old); fs::create_directories(old); for (const Item& it : kCatalogue) if (Unit(it)) { fs::create_directories(old / it.folder); std::ofstream(old / it.folder / kManifestFile) << "component=" << it.id; }   // every folder a part can lie in is there
        for (const wchar_t* gpu : { L"10DE:2B85:NVIDIA GeForce RTX 5090", L"10DE:2684:NVIDIA GeForce RTX 4090", L"10DE:2204:NVIDIA GeForce RTX 3090", L"10DE:2184:NVIDIA GeForce GTX 1660", L"10DE:1B80:NVIDIA GeForce GTX 1080", L"1002:7550:AMD Radeon RX 9070 XT", L"1002:744C:AMD Radeon RX 7900 XTX",
                 L"1002:73BF:AMD Radeon RX 6800 XT", L"1002:164E:AMD Radeon(TM) Graphics", L"8086:56A0:Intel(R) Arc(TM) A770 Graphics", L"8086:9A49:Intel(R) Iris(R) Xe Graphics", L"0000:0000:Qualcomm(R) Adreno(TM) 8cx Gen 3", L"1414:008C:Microsoft Basic Render Driver" })
            for (const auto& [os, arch] : { std::pair{ "windows", "x64" }, { "windows", "arm64" }, { "linux", "x64" }, { "linux", "arm64" }, { "macos", "arm64" } }) {
                const std::string at = pm::stored::Bytes(gpu) + ", " + os + " " + arch + ": "; const std::string whole = missing(real, gpu, os, arch); CHECK_EQ(at + (whole == "nothing was asked" ? "" : whole), at);
                pm::JValue less = real; std::erase_if(less.o, [](const auto& kv) { return kv.first.starts_with("artcnn"); }); const bool has = std::string_view(os) != "macos"; const std::string one = missing(less, gpu, os, arch); CHECK_EQ(at + (one == "nothing was asked" ? "" : one), at + (has ? "artcnn " : ""));
            }
    }
    for (const bool stopped : { true, false }) {   // a set-up the user ended begins no further part
        CHECK(Save(lin, {})); script.code = 0; script.calls.clear(); net.stopped = stopped; const int rc = command("provision", ""); net.stopped = false;
        CHECK_EQ(std::to_string(rc) + " " + script.calls, std::string(stopped ? "1 " : "0 install")); }
    script.agrees = true; script.code = kNothingHere; script.calls.clear();   // agreed, and then its files are gone: failed, so the next run sets it up
    CHECK(Save(lin, { { "vlc", Record(Status::Installed, By::User, "") } }));
    const int gone = command("run", "", "reinstall");
    CHECK_EQ(std::to_string(gone) + " " + script.calls + " " + Word(Load(lin)["vlc"]), std::string("1 ask uninstall install+ failed"));
    // the scripts' files cannot be fetched: nothing is taken out and the record stays; a removal needs none
    script.code = 0; script.lacks = "no network";
    for (const char* op : { "install", "repair", "reinstall", "fresh", "uninstall" }) {
        CHECK(Save(lin, { { "vlc", Record(Status::Installed, By::Auto, "") } })); script.calls.clear();
        const int rc = command("run", "", op); const bool un = *op == 'u';
        const Status st = Load(lin)["vlc"].status;
        CHECK_EQ((un ? rc == 0 && script.calls == "uninstall" : rc == 1 && script.calls.empty() && st == Status::Installed) ? std::string() : std::string("a source that cannot be fetched: nothing is taken out, ") + op + ": got " + std::to_string(rc) + " " + script.calls + " " + kStatus[int(st)], std::string());
    }
    script.lacks.clear();
    // a damaged file keeps script rows (who set the part up is on no disk); remove-all then takes them out and leaves no store behind
    script.code = 0;
    CHECK(Save(lin, { { "vlc", Record(Status::Installed, By::Auto, "") }, { "xess", Record(Status::Installed, By::Auto, "") } }) && Save(lin, Load(lin)));
    std::ofstream(lin / kStateFile, std::ios::binary | std::ios::trunc) << "{\"rec";
    const State hurt = Load(lin);
    CHECK_EQ(hurt.count("vlc") && !hurt.count("xess") ? std::string() : std::string("damaged file keeps script rows"), std::string());
    script.calls.clear();
    CHECK_EQ(command("remove-all", "") == 0 && script.calls == "uninstall" && fs::is_empty(lin) ? std::string() : "remove-all takes out what we set up: got " + script.calls, std::string());
    // what is known of this PC goes with the last part only, after the store's lock is free; where it cannot go yet the run says why
    for (const char* ids : { "vlc", "" }) for (const char* why : { "", "still measured" }) {
        CHECK(Save(lin, { { "vlc", Record(Status::Installed, By::Auto, "") }, { "kodi-addon", Record(Status::Installed, By::Auto, "") } }));
        struct Both : Verb { int Run(const char*, const Item&, bool) override { return 0; } } both; int asked = 0; std::string said; std::weak_ptr<void> held; bool free = true; Args a; a.command = "remove-all"; a.ids = ids; a.os = "linux"; a.root = lin;
        Io io{ disk, net, &both, [&](const fs::path&) { std::shared_ptr<void> l = std::make_shared<int>(0); held = l; return l; }, [](const fs::path&, std::string&) { return true; }, [&](const std::string& l) { said += l; } };
        io.forget = [&]() -> std::string { ++asked; free = held.expired(); std::ofstream(lin / kLockFile) << "a run that waited"; return why; };
        const std::string says = *why ? std::string("What was measured on this PC stays: ") + why : ""; a.command = "forget"; const int alone = Command(a, io); CHECK_MSG(asked == 1 && alone == int(*why != 0) && said == says && Leaves(a) && Load(lin).size() == 2, "forget alone: exit %d, it says '%s'", alone, said.c_str());
        a.command = "remove-all"; asked = 0; said.clear(); held.reset(); const int rc = Command(a, io); const bool all = !*ids;
        CHECK_MSG(asked == int(all) && free && rc == 0 && Leaves(a) == all && (all ? said == says && fs::is_empty(lin) : Load(lin).count("kodi-addon") == 1), "remove-all of '%s': asked %d times, exit %d, it says '%s'", ids, asked, rc, said.c_str());
    }
    CHECK(command("nope", "") == 64 && command("run", "", "instal") == 64 && command("provision", "xess=removed") == 64);   // xess: a Windows row
    { Args a; a.command = "provision"; a.root = lin; std::string said;   // pin data that cannot be read never ends as done
      const int rc = Command(a, { disk, net, &script, [](const fs::path&) { return std::make_shared<int>(0); }, [](const fs::path&, std::string& t) { t = "{\"xe"; return true; }, [&](const std::string& l) { said += l; } });
      CHECK_EQ(rc == 1 && said == kBadList ? std::string() : "unreadable pin data: got " + std::to_string(rc) + " " + said, std::string()); }
    std::error_code ec; fs::remove_all(root, ec);

    // the plan Setup reads: a GTX 1660 (TU116) wants the DLSS-G port under its chip's unlock; a malformed --gpu is refused
    const Facts gtx = Adapter(L"10DE:2184:NVIDIA GeForce GTX 1660", "");
    const std::string js = PlanJson(gtx, PlanProvision(gtx, {}));
    CHECK(js.find("{\"id\": \"dlssg-port\", \"install\": true, \"source\": \"pin:dlssg-port-pin.json#zip.files\", \"unlock\": \"TuringDlssg\", \"community\": true, \"why\": \"applies here\", \"requiredBy\": \"\"}") != std::string::npos);
    pm::JValue v; std::string err;
    CHECK(pm::JsonParse(js, v, err) && v.get("want") && v.get("skipped") && v.get("want")->a.size() + v.get("skipped")->a.size() == size_t(std::count_if(std::begin(kCatalogue), std::end(kCatalogue), [](const Item& i) { return CatalogueIndex(i.id, "windows") == &i - kCatalogue; })));
    State u;
    CHECK(!UserChoices("nope=removed", u) && !UserChoices("xess=installed", u) && !UserChoices("xess", u));
    Facts bad;
    CHECK(!AdapterFacts(L"10DE", bad) && !AdapterFacts(L"10DE:zz:x", bad) && AdapterFacts(L"10DE:2184:a:b", bad) && bad.name == L"a:b");
}
