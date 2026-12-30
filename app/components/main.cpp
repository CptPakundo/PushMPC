// pushmpc-components: the component engine's host on Linux and macOS (Windows: the updater's --components). One source file, std and
// a few POSIX calls: c++ -std=c++20 -O2 -o pushmpc-components app/components/main.cpp (packaging/linux/make-tarball.sh does it).
//   pushmpc-components <command> --install-dir <dir> [--scripts <dir>] [--pins <file>] [options]   commands and options: logic/components/commands.h
// --test-loopback: pinned addresses may be http on this computer (tests)
// The pinned files' data (default: pins.json in the scripts' folder; none there = no such row here) are fetched by the system's curl and unpacked
// by its tar (a zip where tar reads none: unzip or python3). The scripts (default: the program's folder) hold each part's verbs: sh <scripts>/<script> part install|uninstall <id>. What a
// script sets its part up from lies in parts/<name> of the install folder (logic/components/own_parts.h): copied from the unpacked download, or the one package from the installed release's list.
//   pushmpc-components update --install-dir <dir> [--look] [--by auto] [--feed <url>]   the newest release's parts, what changed; its last line says what came of it (own_parts.h)
//   pushmpc-components measure --install-dir <dir> [--again] [--parent-pid <pid>]   what this PC can do, without a film (measure.h); it ends with the process of that number
//   pushmpc-components player --op connect|repair|disconnect|install --id <player> --install-dir <dir>   one player of the table (logic/players), over the parts above
// tests/contract builds it for Windows too, so integrations/linux/tests run the real program on a Windows PC under Git's sh.
#include "../../platform/os/file_hash.h"
#include "../../platform/os/holders.h"
#include "../../platform/os/playing.h"
#include "../../platform/os/players_pc.h"
#include "../../platform/os/process.h"
#include "../../logic/components/commands.h"
#include "../../logic/components/own_parts.h"
#include "../../logic/players/install.h"
#include "measure.h"
#include <cstdio>
#ifdef _WIN32
#include <process.h>
#else
#include <fcntl.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace pc = pm::components;
namespace fs = std::filesystem;

namespace {
#if defined(__aarch64__) || defined(_M_ARM64)
constexpr const char* kArch = "arm64";
#else
constexpr const char* kArch = "x64";
#endif
constexpr int kNotStarted = 127;   // as a shell reports it
int Run(std::vector<std::string> a) {   // a program on PATH with its arguments; its exit code
    std::fflush(stdout);
#ifdef _WIN32
    for (size_t i = 1; i < a.size(); i++) a[i] = "\"" + a[i] + "\"";
#endif
    std::vector<char*> v;
    for (auto& x : a) v.push_back(x.data());
    v.push_back(nullptr);
#ifdef _WIN32
    const intptr_t rc = _spawnvp(_P_WAIT, v[0], v.data());
    return rc < 0 ? kNotStarted : int(rc);
#else
    constexpr int kSignalled = 128;   // plus the signal, as a shell reports it
    pid_t pid = 0; int st = 0;
    if (posix_spawnp(&pid, v[0], nullptr, nullptr, v.data(), environ) != 0 || waitpid(pid, &st, 0) != pid) return kNotStarted;
    return WIFEXITED(st) ? WEXITSTATUS(st) : kSignalled + WTERMSIG(st);
#endif
}
int Ask(const std::string& line, std::string& said) {   // a command line of the players table; what it prints is kept. The shell answers kNotStarted for a program that is not here
    said.clear();
#ifdef _WIN32
    (void)line; return kNotStarted;   // the test build installs no player
#else
    FILE* f = popen(line.c_str(), "r"); if (!f) return kNotStarted;
    char part[4096];
    for (size_t n; (n = std::fread(part, 1, sizeof part, f)) > 0;) said.append(part, n);
    const int st = pclose(f);
    return WIFEXITED(st) ? WEXITSTATUS(st) : kNotStarted;
#endif
}
struct Files : pc::DiskFs {
    fs::path root; pc::Facts here; std::optional<pm::Players> players;
    pm::update::Users Films() override { return pm::Players::Films(); }
    pm::update::Users Playing() override { if (!players) players.emplace(root, pc::PlayersFolders(here)); return players->Playing(); }
    std::string Hash(const fs::path& p) override { return pm::FileHash(p); }
#ifndef _WIN32
    pm::update::Users Holders(const std::vector<fs::path>& at) override { return pm::Holders(at); }
#endif
};
struct Download : pc::Fetch {   // what comes is checked by its SHA-256 (files.h Bring), so file: serves a copy on this disk as well
    bool testLoopback = false;
    std::string Allowed(const std::string& url) const { const std::string h = pc::Split(url).host; return testLoopback && (h == "127.0.0.1" || h == "localhost") ? "=https,file,http" : "=https,file"; }
    bool Get(const pc::Pinned& p, const fs::path& to) override {
        if (Dead(p.url)) return false;
        constexpr int kNoName = 6, kNoConnection = 7;   // curl's exit codes
        const int rc = Run({ "curl", "-fsSL", "--retry", "3", "--proto", Allowed(p.url), "--proto-redir", "=https", "-o", to.generic_string(), "--url", p.url });
        if (rc != kNotStarted) Answered(p.url, rc != kNoName && rc != kNoConnection);
        return rc == 0;
    }
    bool Range(const std::string& url, uint64_t from, uint64_t count, const fs::path& to, std::string& head) override {   // a whole file's answer is longer than what was asked: curl ends before its body
        if (pc::Split(url).scheme == "file") return false;
        const fs::path lines = fs::path(to).concat(".head"); std::error_code e; bool there = false; fs::remove(lines, e);
        const int rc = Run({ "curl", "-s", "--proto", Allowed(url), "--connect-timeout", "15", "--speed-time", "30", "--speed-limit", "1", "--range", std::to_string(from) + "-" + std::to_string(from + count - 1),
                             "--max-filesize", std::to_string(count), "-D", lines.generic_string(), "-o", to.generic_string(), "--url", url });
        head = pm::components::ReadText(lines, there);
        return rc != kNotStarted;
    }
    // for the makers' newer versions (logic/components/newest.h); nobody signs a program file here (Signer stays None), so those versions' digests decide
    int Page(const std::string& url, std::string& body) override {
        const fs::path at = fs::temp_directory_path() / ("pushmpc-page-" + std::to_string(std::hash<std::string>{}(url))), lines = fs::path(at).concat(".head"); std::error_code e; bool there = false;
        const int rc = Run({ "curl", "-sL", "--proto", Allowed(url), "--proto-redir", "=https", "--connect-timeout", "15", "--max-time", "60", "--max-filesize", "8388608", "-D", lines.generic_string(), "-o", at.generic_string(), "--url", url });
        const int status = rc == 0 ? pc::Read(pc::ReadText(lines, there)).status : 0; if (status) body = pc::ReadText(at, there);
        fs::remove(at, e); fs::remove(lines, e); return status;
    }
    std::string Digest(const fs::path& file, const std::string& kind) override {
        const fs::path out = fs::path(file).concat(".digest"), blob = fs::path(file).concat(".blob"); std::error_code e; bool there = false; int rc = kNotStarted;
        if (kind == "sha512") rc = Run({ "openssl", "dgst", "-sha512", "-r", "-out", out.generic_string(), file.generic_string() });
        if (kind == "gitblob") {   // git's name of a file: SHA-1 over "blob <size>", a zero byte and the file
            { std::ofstream o(blob, std::ios::binary); o << "blob " << fs::file_size(file, e) << '\0' << std::ifstream(file, std::ios::binary).rdbuf(); }
            rc = Run({ "openssl", "dgst", "-sha1", "-r", "-out", out.generic_string(), blob.generic_string() });
        }
        std::string text = rc == 0 ? pc::ReadText(out, there) : ""; fs::remove(out, e); fs::remove(blob, e);
        return text.substr(0, text.find(' '));
    }
    bool Unpack(const fs::path& archive, const std::vector<std::string>& members, const fs::path& to) override {
        std::vector<std::string> a{ "tar", "-xf", archive.generic_string(), "-C", to.generic_string() };
        a.insert(a.end(), members.begin(), members.end());
        if (Run(a) == 0) return true;
        std::string head(std::string_view("PK").size(), '\0');   // a zip, and Linux' own tar reads none
        return std::ifstream(archive, std::ios::binary).read(head.data(), std::streamsize(head.size())) && head == "PK"
            && (Run({ "unzip", "-q", "-o", archive.generic_string(), "-d", to.generic_string() }) == 0 || Run({ "python3", "-m", "zipfile", "-e", archive.generic_string(), to.generic_string() }) == 0);
    }
};
// RSA-SHA256 by the system's openssl program (on Windows the updater asks BCrypt). It wants the key as PEM: base64 of the DER form of RFC 5280's
// SubjectPublicKeyInfo, a sequence of the algorithm and, as a bit string, RFC 8017's sequence of modulus and exponent
using Bytes = std::vector<uint8_t>;
std::string Openssl(const fs::path& tmp, const Bytes& modulus, const Bytes& exponent, const std::string& data, const Bytes& signature) {
    constexpr uint8_t kSequence = 0x30, kInteger = 0x02, kBitString = 0x03, kTop = 0x80;   // DER's types; kTop: a long length, a negative number
    const Bytes rsaEncryption = { 0x06, 0x09, 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x01, 0x05, 0x00 };   // 1.2.840.113549.1.1.1, no parameters
    const auto join = [](Bytes a, const Bytes& b) { a.insert(a.end(), b.begin(), b.end()); return a; };
    const auto der = [&](uint8_t type, const Bytes& body) {
        Bytes len, r = { type };
        for (size_t n = body.size(); n; n >>= 8) len.insert(len.begin(), uint8_t(n));
        if (body.size() >= kTop) r.push_back(uint8_t(kTop | len.size()));
        return join(join(r, len), body);
    };
    const auto number = [&](const Bytes& v) { return der(kInteger, v[0] & kTop ? join({ 0 }, v) : v); };
    const std::string key = pm::B64(der(kSequence, join(der(kSequence, rsaEncryption), der(kBitString, join({ 0 }, der(kSequence, join(number(modulus), number(exponent))))))));
    constexpr size_t kLine = 64;   // PEM's line length (RFC 7468)
    std::string pem = "-----BEGIN PUBLIC KEY-----\n";
    for (size_t i = 0; i < key.size(); i += kLine) pem += key.substr(i, kLine) + "\n";
    const auto file = [&](const char* name, const std::string& text) { std::ofstream(tmp / name, std::ios::binary) << text; return (tmp / name).generic_string(); };
    const int rc = Run({ "openssl", "dgst", "-sha256", "-verify", file("key.pem", pem + "-----END PUBLIC KEY-----\n"), "-signature", file("signature", { signature.begin(), signature.end() }), "-out", file("checked", ""), file("signed", data) });
    return rc == 0 ? "" : rc == kNotStarted ? "its signature cannot be checked, this system has no openssl program" : pm::kNotSigned;
}
struct Scripts : pc::Verb {
    fs::path dir, root; Files& files; Download& fetch; std::string os, arch, fresh;   // fresh: the part whose package this run laid down where none was
    Scripts(Files& f, Download& d) : files(f), fetch(d) {}
    std::string Ready(const pc::Item& it) override {
        const bool had = *it.folder && files.Exists(root / it.folder); const std::string why = pc::KeepOwn(root, dir, it, files, fetch, os, arch);
        fresh = had ? "" : it.id;
        return why;
    }
    int Run(const char* verb, const pc::Item& it, bool agreed) override {
        std::vector<std::string> a = { "sh", (dir / pc::ScriptOf(it)).generic_string(), "part", verb, it.id };
        if (agreed) a.push_back("--yes");
        const int rc = ::Run(a); const bool out = std::string_view(verb) == pc::kUninstallVerb;
        if (*it.folder && (out ? rc == 0 && !again : rc != 0 && fresh == it.id)) { files.Remove(root / it.folder); std::error_code e; fs::remove((root / it.folder).parent_path(), e); }
        return rc;
    }
    bool again = false;   // the part comes back at once: its package stays
};
// the store's writer lock: flock, gone with the process (never stale), not inherited by a part's background program
std::shared_ptr<void> Lock(const fs::path& root) {
    std::error_code e; fs::create_directories(root, e);
#ifdef _WIN32
    return std::make_shared<int>(0);   // the test build: one writer by construction
#else
    const int fd = open((root / pc::kLockFile).c_str(), O_RDWR | O_CREAT | O_CLOEXEC, S_IRUSR | S_IWUSR);
    if (fd < 0 || flock(fd, LOCK_EX) != 0) { if (fd >= 0) close(fd); return nullptr; }
    return std::shared_ptr<void>(new int(fd), [](void* p) { close(*static_cast<int*>(p)); delete static_cast<int*>(p); });
#endif
}
// one player (logic/players/players.h Run, install.h Install), as the updater does it on Windows; every way here is a part of the engine
int Player(const pc::Args& a, const pc::Io& io) {
    namespace pp = pm::players; const pp::PosixPc here;
    if (a.op != "install") return pp::Run(here, a.root, a.op, a.id, {
        [&](const pc::Item& part, const char* op) { pc::Args one = a; one.command = "run"; one.op = op; one.id = part.id; return pc::Command(one, io); },
        [](const pp::Step&, bool, std::string&) { return kNotStarted; }, io.out }, a.os);
    const pp::Row* r = pp::Find(a.id, a.os);
    return pp::Install(here, a.root, r, r ? pp::WayOf(*r) : pp::Way{}, { a.root / pc::kTemp / "player",
        [](const pp::Tool& t, const std::string& args, std::string& said) { return Ask(std::string(t.program) + " " + args, said); },
        [](const fs::path& p) { return pp::Lower(pm::FileHash(p)); }, nullptr, io.out });   // no source here brings a file of its own (players.json installAbout)
}
// A newer version of the makers' files is tried here as on Windows (logic/components/newest.h; the updater's Parts): what the methods that run on them do before and after, each time in a process of
// its own. Who can say it is the model program that came with the runtime (pmml_cli methods). Without it, with an older one that does not know the question, or for files no method is known of (the
// content model), nothing could be tried: the version goes in and stays on trial, as the page says. No program of ours tries a file on a graphics card here,
// and it runs below what else the PC does
constexpr const char* kModels = "pmml", * kModelProgram = "pmml_cli";
struct ModelTrial : pc::Try {
    fs::path root; std::string os; pm::update::Trials trials;
    pm::update::Methods Ask(const std::set<std::string>& methods) const {
        constexpr int kNoSuchCommand = 2; pm::Child c; std::string ids; pm::update::Methods none; std::error_code e;
        for (const std::string& m : methods) { ids += (ids.empty() ? "" : ",") + m; none[m] = std::string(pm::update::kNone) + "; no program here can try it"; }
        fs::path program = root / kModels / kModelProgram; if (!fs::exists(program, e)) program += ".exe";
        if (methods.empty() || !c.Start(program, { "methods", "--ids", ids, "--runtime", pm::stored::Text(root / kModels), "--graphs", pm::stored::Text(root / kModels / "graphs") }, true)) return none;
        c.Lower(); std::string report; const bool ended = pm::Follow(c, [&](const std::string& l) { if (l.starts_with('{')) report = l; }, std::chrono::seconds(pm::update::Seconds(int(pm::measure_run::Limit().count()), before)));
        const pm::update::Methods whole = pm::update::MethodsOf(report), said = ended ? whole : pm::update::CutShort(whole, methods);
        for (const auto& [m, word] : said) std::printf("  %s: %s\n", m.c_str(), word.c_str());
        std::fflush(stdout);
        return said.empty() && c.Code() == kNoSuchCommand ? none : said;
    }
    pm::update::Trials::Run Run() const { return [this](const std::string&, const std::string&, const std::set<std::string>& m) { return Ask(m); }; }
    void Before(const std::vector<std::string>& ids) override { trials.Before(pc::Served(ids), Run()); }
    pm::update::Word After(const std::vector<std::string>& ids) override { return trials.After(pc::Served(ids), Run()); }
    std::vector<pc::On> Here() const { const int i = pc::CatalogueIndex(kModels, os); return { { i < 0 ? "" : pc::ManifestValue(root / pc::kCatalogue[i].folder, "version"), "", "" } }; }   // what a verdict holds for: the version of the part that runs them
};
// After the look for PushMPC's own release, whatever came of it: the makers' newer files, each through its trial (the updater's BringParts), by the installed program, whose list they are in. The
// makers are asked where that is due (newest.h), else what is loaded already goes in. What it says is handed on as it comes. "" = done, else what the person is told
std::string BringModels(const pc::Args& a, const std::string& arch, bool ask, bool testLoopback, const std::function<void(const std::string&)>& line) {
    constexpr int kMostMinutes = 30;   // the largest file (the content model, 176 MB) comes in that time at 0.8 Mbit a second
    std::vector<std::string> words = { "newest", "--by", "auto", "--json", "--install-dir", pm::stored::Text(a.root), "--os", a.os, "--arch", arch }; if (testLoopback) words.push_back("--test-loopback"); if (!ask) words.push_back("--put");
    pm::Child c; if (!c.Start(fs::absolute(a.root) / pm::names::kComponentsExeA, words)) return "newer files of the parts could not be looked for: its program did not start";
    std::map<std::string, pc::Heard> said; std::string last;
    const bool ended = pm::Follow(c, [&](const std::string& l) { line(l); pm::JValue v; std::string err; if (!pm::JsonParse(l, v, err)) { last = l; return; } if (v.str("op") == "newest") said[v.str("id")] = { { v.str("version"), v.str("state"), v.str("why") }, v.boolean("ok") }; }, std::chrono::minutes(kMostMinutes));
    const std::string undone = pc::Undone(said, a.os);
    if (!ended) return "newer files did not all come within " + std::to_string(kMostMinutes) + " minutes; the next update goes on" + (undone.empty() ? "" : ". " + undone);
    return undone.empty() && c.Code() != 0 ? "newer files of the parts could not be looked for" + (last.empty() ? "" : ": " + last) : undone;
}
// the runner that measures this PC, and its child (measure.h kTrial)
int Measure(const pc::Args& a, bool again, int parent, const std::string& film, int runs, const std::string& module) {
#ifdef _WIN32
    (void)a; (void)again; (void)parent; (void)film; (void)runs; (void)module; return kNotStarted;   // the test build: the updater measures a Windows PC
#else
    namespace mr = pm::measure_run;
    std::string parts; for (const auto& [id, r] : pc::Load(a.root)) if (!r.version.empty()) parts += (parts.empty() ? "" : " ") + id + "=" + r.version;
    const auto out = [](const std::string& t) { std::printf("%s\n", t.c_str()); std::fflush(stdout); };
    if (!film.empty()) _exit(mr::kIs + int(mr::ModuleTrial(module, runs, a.ids, parts, [](const char* word, const char* text) { std::printf("%s %s\n", word, text); std::fflush(stdout); })));   // a driver's threads may not end with the engine
    return mr::Measure({ fs::absolute(a.root) / pm::names::kComponentsExeA, a.root, parts, false, [&] { return Lock(a.root); }, out, [parent] { return parent && getppid() != parent; } }, again);
#endif
}
}  // namespace

int main(int argc, char** argv) {
    pc::Args a; Files files; Download fetch; Scripts verb(files, fetch); fs::path pins; std::string feed = pm::names::kDefaultFeedA;
    verb.dir = fs::path(argv[0]).parent_path();
#ifdef __APPLE__   // started from the app, which has the system's own PATH: Homebrew's programs lie elsewhere
    setenv("PATH", (pm_env_str("PATH") + ":/opt/homebrew/bin:/usr/local/bin").c_str(), 1);
#endif
    if (argc > 1) a.command = argv[1];
    const bool trial = argc > 3 && a.command == pm::measure_run::kTrial; std::string module, parent; bool again = false;
    for (int i = trial ? 4 : 2; i < argc; i++) {
        const std::string_view k = argv[i];
        if (k == "--json") { a.json = true; continue; }
        if (k == "--save") { a.save = true; continue; }
        if (k == "--dry-run") { a.dryRun = true; continue; }
        if (k == "--look") { a.look = true; continue; }
        if (k == "--with-dependants") { a.withDependants = true; continue; }
        if (k == "--test-loopback") { fetch.testLoopback = true; continue; }
        const struct { const char* name; std::string* to; } text[] = { { "--os", &a.os }, { "--arch", &verb.arch }, { "--feed", &feed }, { "--unlocks-off", &a.unlocksOff }, { "--user", &a.user }, { "--op", &a.op }, { "--id", &a.id }, { "--ids", &a.ids }, { "--keep", &a.keep }, { "--module", &module }, { "--parent-pid", &parent } };
        if (k == "--put") { a.put = true; continue; }
        if (k == "--off") { a.off = true; continue; }
        if (k == "--again") { again = true; continue; }
        const char* v = i + 1 < argc ? argv[++i] : nullptr;
        bool known = v != nullptr;
        if (known && k == "--install-dir") a.root = v;
        else if (known && k == "--scripts") verb.dir = v;
        else if (known && k == "--pins") pins = v;
        else if (known && k == "--gpu") a.gpu.assign(v, v + std::string_view(v).size());
        else if (known && k == "--by") a.by = std::string_view(v) == "auto" ? pc::By::Auto : pc::By::User;
        else { known = false; for (const auto& t : text) if (v && k == t.name) { *t.to = v; known = true; } }
        if (!known) { std::fprintf(stderr, "unknown or incomplete argument %s\n", argv[v ? i - 1 : i]); return 64; }
    }
    if (trial || a.command == "measure") return Measure(a, again, std::atoi(parent.c_str()), trial ? argv[2] : "", trial ? std::max(1, std::atoi(argv[3])) : 0, module);
    verb.root = a.root; verb.os = a.os; verb.again = a.op == "reinstall" || a.op == "fresh";
    if (verb.arch.empty()) verb.arch = kArch;
    fetch.rsa = [&](const Bytes& m, const Bytes& x, const std::string& data, const Bytes& sig) { return Openssl(a.root / pc::kTemp, m, x, data, sig); };
    files.root = a.root; files.here.os = a.os; files.here.arch = verb.arch;
    bool there = false; pm::JValue copy; std::string err; std::error_code e; pm::JsonParse(pc::ReadText(a.root / pc::kBundleFile, there), copy, err); const std::string owner = copy.str("owner");   // who else keeps this copy up to date
    if (a.command == "newest" && a.by == pc::By::Auto && !owner.empty()) { std::printf("%s\n", pc::OwnedBy(owner).c_str()); return 0; }   // nobody asked, and it is not ours to change
    if (a.command == "update" || (a.command != "list" && a.command != "plan" && a.command != "forget" && fs::exists(a.root / pm::install_root::kMovingJsonA, e))) {
        std::shared_ptr<void> lock = Lock(a.root); if (!lock) { std::fputs("the install folder could not be locked\n", stderr); return 1; }
        pc::UpdateAsk ask{ a.root, a.os, verb.arch, feed, owner, a.look };
        std::string last; const auto line = [&] { if (!last.empty()) std::printf("%s\n", last.c_str()); std::fflush(stdout); };   // the outcome is the last line, whatever comes after it
        const pc::UpdateHost host{ files, fetch, verb, [&](const std::string& t) { line(); last = t; } };
        if (a.command == "update") {
            const int rc = pc::UpdateOwn(ask, host); lock.reset();
            pm::JValue did; const std::string came = pm::JsonParse(last, did, err) ? did.str("update") : "";
            if (!a.look && came != "owned" && came != "held") {   // not ours to change; an exchange waits for a program to close, and nothing goes beside it
                const std::string more = BringModels(a, verb.arch, came == "done" || pc::Due(a.root), fetch.testLoopback, [](const std::string& l) { std::printf("%s\n", l.c_str()); std::fflush(stdout); });
                std::vector<std::string> parts; if (const pm::JValue* l = did.get("parts")) for (const pm::JValue& p : l->a) parts.push_back(p.s);
                if (const std::string why = did.str("why"); !more.empty()) last = pc::OwnJson(came, did.str("release"), parts, why.empty() ? more : why + "; " + more);
            }
            line(); return rc;
        }
        pc::EndOwn(ask, host); line();   // an update that broke off ends before anything else starts
    }
#ifndef _WIN32
    std::optional<pm::measure_run::Leaving> leaving; if (pc::Leaves(a)) leaving.emplace();   // before the parts' lock, which a trial holds
#endif
    ModelTrial tries; tries.root = a.root; tries.os = a.os;
    const pc::Io io{ files, fetch, &verb, Lock, [&](const fs::path&, std::string& text) { bool there = false; const std::string t = pc::ReadText(pins.empty() ? verb.dir / pc::kPinsFile : pins, there); if (there) text = t; return there || pins.empty(); }, [](const std::string& t) { std::printf("%s\n", t.c_str()); std::fflush(stdout); },
        [](const fs::path& root) { pc::TakeNotes(root, root, pm::ProcessRuns); }, &tries, [&](pc::Facts&) { return tries.Here(); },
#ifdef _WIN32
        {} };   // the test build measures nothing (Measure), so there is nothing of its own to take
#else
        [&] { if (!leaving) leaving.emplace(); return leaving->Forget(); } };
#endif
    return a.command == "player" ? Player(a, io) : pc::Command(a, io);
}
