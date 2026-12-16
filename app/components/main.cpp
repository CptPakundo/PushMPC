// pushmpc-components: the component engine's host on Linux and macOS (Windows: the updater's --components). One source file, std and
// a few POSIX calls: c++ -std=c++20 -O2 -o pushmpc-components app/components/main.cpp (packaging/linux/make-tarball.sh does it).
//   pushmpc-components <command> --install-dir <dir> [--scripts <dir>] [--pins <file>] [options]   commands and options: logic/components/commands.h
// The pinned files' data (default: pins.json in the scripts' folder; none there = no such row here) are fetched by the system's curl and unpacked
// by its tar. The scripts (default: the program's folder) hold each part's verbs: sh <scripts>/<script> part install|uninstall <id>. Run from
// an installed copy they get the files of the download it came from (logic/components/bundle.h), its list checked by the system's openssl.
// tests/contract builds it for Windows too, so integrations/linux/tests run the real program on a Windows PC under Git's sh.
#include "../../base/sha256.h"
#include "../../logic/components/bundle.h"
#include "../../logic/components/commands.h"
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
struct Files : pc::DiskFs {
    std::string Hash(const fs::path& p) override { std::error_code e; std::string hex; uint64_t size = 0; return fs::is_regular_file(p, e) && pm::Sha256::File(p.string(), hex, size) ? hex : ""; }
};
struct Download : pc::Fetch {   // what comes is checked by its SHA-256 (files.h Bring), so file: serves a copy on this disk as well
    bool Get(const pc::Pinned& p, const fs::path& to) override { return Run({ "curl", "-fsSL", "--retry", "3", "--proto", "=https,file", "--proto-redir", "=https", "-o", to.generic_string(), "--url", p.url }) == 0; }
    bool Unpack(const fs::path& archive, const std::vector<std::string>& members, const fs::path& to) override {
        std::vector<std::string> a{ "tar", "-xf", archive.generic_string(), "-C", to.generic_string() };
        a.insert(a.end(), members.begin(), members.end());
        return Run(a) == 0;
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
    fs::path dir, root; Files& files; Download& fetch; bool asked = false; std::string why;
    Scripts(Files& f, Download& d) : files(f), fetch(d) {}
    std::string Ready(const pc::Item&) override {   // asked once a run: from the install folder itself, dir becomes the unpacked download
        std::error_code e; fs::path from;
        if (!asked && fs::equivalent(dir, root, e) && (why = pc::BringBundle(root, root / pc::kTemp, files, fetch, from)).empty()) dir = from;
        asked = true;
        return why;
    }
    int Run(const char* verb, const pc::Item& it, bool agreed) override {
        std::vector<std::string> a = { "sh", (dir / pc::ScriptOf(it)).generic_string(), "part", verb, it.id };
        if (agreed) a.push_back("--yes");
        return ::Run(a);
    }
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
}  // namespace

int main(int argc, char** argv) {
    pc::Args a; Files files; Download fetch; Scripts verb(files, fetch); fs::path pins;
    verb.dir = fs::path(argv[0]).parent_path();
    if (argc > 1) a.command = argv[1];
    for (int i = 2; i < argc; i++) {
        const std::string_view k = argv[i];
        if (k == "--json") { a.json = true; continue; }
        if (k == "--save") { a.save = true; continue; }
        if (k == "--dry-run") { a.dryRun = true; continue; }
        if (k == "--with-dependants") { a.withDependants = true; continue; }
        const struct { const char* name; std::string* to; } text[] = { { "--os", &a.os }, { "--package", &a.package }, { "--unlocks-off", &a.unlocksOff }, { "--user", &a.user }, { "--op", &a.op }, { "--id", &a.id }, { "--ids", &a.ids }, { "--keep", &a.keep } };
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
    verb.root = a.root;
    fetch.rsa = [&](const Bytes& m, const Bytes& x, const std::string& data, const Bytes& sig) { return Openssl(a.root / pc::kTemp, m, x, data, sig); };
    return pc::Command(a, { files, fetch, &verb, Lock, [&](const fs::path&, std::string& text) { bool there = false; const std::string t = pc::ReadText(pins.empty() ? verb.dir / pc::kPinsFile : pins, there); if (there) text = t; return there || pins.empty(); }, [](const std::string& t) { std::printf("%s\n", t.c_str()); std::fflush(stdout); } });
}
