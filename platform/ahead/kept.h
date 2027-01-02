// platform/ahead/kept.h: what was read of a film, kept for the next time it plays: one file a film in <data root>/cache/cuts, each new block added at its end, so nothing has to be saved
// when a player closes. Its name is a sum over the file's size, its date, three pieces of it, which network answered, and a number made once on this PC: it says nothing of the film to
// anybody, holds no name, path or picture, and a renamed or moved film is known again.
#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>
#include "../../base/sha256.h"
#include "../../logic/picture/ahead_blocks.h"

namespace pm::ahead {

class Kept {
public:
    static constexpr uintmax_t kMost = uintmax_t{ 64 } << 20;    // bytes of all films together: about 90 of two hours
    static constexpr auto kOld = std::chrono::hours(24 * 180);   // not played since
    static constexpr const char* kEnd = ".cuts"; static constexpr const char* kSalt = "salt";

    // the film's blocks from earlier, or none. network: what answered (another network or another way to cut the film into windows is another name)
    std::vector<Block> Open(const std::filesystem::path& folder, const std::filesystem::path& film, const std::string& network)
    {
        std::error_code ec;
        std::filesystem::create_directories(folder, ec);
        const std::string name = Name(folder, film, network);
        if (name.empty()) return {};
        file_ = folder / (name + kEnd);
        std::vector<Block> all; size_t whole = 0;
        {
            std::ifstream in(file_, std::ios::binary);
            const std::string text{ std::istreambuf_iterator<char>(in), {} };
            std::string_view left = text, body; Kind kind{};
            for (Block b; Take(left, kind, body) == Took::One && kind == Kind::Block && Unpack(body, b);) { all.push_back(b); whole = text.size() - left.size(); }
            if (whole < text.size()) { in.close(); std::filesystem::resize_file(file_, whole, ec); }   // a block that was being written when it ended
        }
        if (!all.empty()) { all.front().fresh = true; std::filesystem::last_write_time(file_, std::filesystem::file_time_type::clock::now(), ec); }
        CleanUp(folder, file_);
        return all;
    }
    void Add(const Block& b)
    {
        if (file_.empty()) return;
        std::ofstream out(file_, std::ios::binary | std::ios::app);
        const std::string m = Message(Kind::Block, Pack(b));
        out.write(m.data(), std::streamsize(m.size()));
    }
    static void CleanUp(const std::filesystem::path& folder, const std::filesystem::path& but, uintmax_t most = kMost)   // the ones not played for longest go first
    {
        struct One { std::filesystem::path path; std::filesystem::file_time_type when; uintmax_t size; };
        std::vector<One> all; uintmax_t sum = 0; std::error_code ec;
        for (const auto& f : std::filesystem::directory_iterator(folder, ec)) if (f.path().extension() == kEnd) { all.push_back({ f.path(), f.last_write_time(ec), f.file_size(ec) }); sum += all.back().size; }
        std::sort(all.begin(), all.end(), [](const One& a, const One& b) { return a.when < b.when; });
        const auto now = std::filesystem::file_time_type::clock::now();
        for (const One& o : all) if (o.path != but && (sum > most || now - o.when > kOld) && std::filesystem::remove(o.path, ec)) sum -= o.size;
    }

private:
    static std::string Name(const std::filesystem::path& folder, const std::filesystem::path& film, const std::string& network)
    {
        constexpr size_t kPiece = size_t{ 1 } << 16, kSaltBytes = 32;
        std::string salt{ std::istreambuf_iterator<char>(std::ifstream(folder / kSalt, std::ios::binary).rdbuf()), {} };
        if (salt.size() != kSaltBytes) {
            std::random_device r; salt.clear();
            while (salt.size() < kSaltBytes) salt += char(r());
            if (std::ofstream out(folder / kSalt, std::ios::binary); !out.write(salt.data(), std::streamsize(salt.size()))) return {};
        }
        std::error_code ec; const uintmax_t size = std::filesystem::file_size(film, ec); const auto when = std::filesystem::last_write_time(film, ec).time_since_epoch().count();
        std::ifstream in(film, std::ios::binary);
        if (ec || !in) return {};
        Sha256 sum; const auto add = [&](const void* p, size_t n) { sum.Update(p, n); };
        add(salt.data(), salt.size()); add(network.data(), network.size()); add(&size, sizeof size); add(&when, sizeof when);
        std::array<char, kPiece> piece;
        for (const uintmax_t at : { uintmax_t(0), size / 2, size - std::min<uintmax_t>(size, kPiece) }) { in.clear(); in.seekg(std::streamoff(at)); in.read(piece.data(), std::streamsize(piece.size())); add(piece.data(), size_t(in.gcount())); }
        return sum.HexUpper();
    }
    std::filesystem::path file_;
};

}  // namespace pm::ahead
