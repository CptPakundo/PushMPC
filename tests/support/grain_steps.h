// tests/support/grain_steps.h: one centre of the drawn set on an engine and on the processor's reference, step by step: what each step of the plan wrote, bit for bit.
// An engine gives two functions (a resource of the plan out of it and into it) and calls after() behind each step; its tool takes the words of kUse.
//   heal: behind these shaders (names with commas, or "all") the engine goes on with the reference's values. So "all" shows which passes differ on equal inputs, and a
//         pass whose healing takes a fault away is the fault's cause
//   dump: everything one step reads and writes, as the reference has it and as the engine has it, into a folder
#pragma once
#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <string>
#include <utility>
#include <vector>
#include "grain_scene.h"

namespace grain_scene {

class Steps {
public:
    static constexpr const char* kUse = "--tool grain_steps <width> <height> <bits> <grain> <picture> [heal or -] [step to dump] [folder]";
    static constexpr int kWords = 5;   // the least of them
    struct Row { const char* name; size_t steps, values, differ; int64_t most; };   // a shader: its steps, what they wrote, how much of it was not the reference's and by how many places at most
    using Out = std::function<bool(uint16_t, uint8_t*)>; using In = std::function<bool(uint16_t, const uint8_t*)>;

    // plan: the reference's, so a wrong one shows that a difference is seen
    Steps(const Scene& scene, int picture, const gr::Plan& plan, Out out, In in) : s(scene), at_(picture), read(std::move(out)), write(std::move(in)), ref(plan, scene.store(), kThreads), want(scene.pitch() * size_t(scene.height())), off(plan.res.size())
    {
        for (size_t k = 0; k < plan.res.size(); ++k) is.resize(std::max(is.size(), bytes(uint16_t(k))));
        ref.begin({s.raw(at_ - 1), s.raw(at_), s.raw(at_ + 1)}, {want.data(), s.pitch()}, s.merge());
    }
    void options(int argc, char** argv) { if (argc > kWords) heal = "," + std::string(argv[kWords]) + ","; if (argc > kWords + 2) { dump = std::atoi(argv[kWords + 1]); folder = argv[kWords + 2]; } }
    std::string heal = ",all,"; bool silent = false;
    const std::vector<Row>& rows() const { return rows_; }
    size_t taken() const { return n; }
    size_t bytes(uint16_t id) const { const gr::Resource& r = ref.plan().res[id]; return wide(r) * r.w * (r.form == gr::Form::Data ? 1 : r.h); }

    bool after(const gr::Step& step)
    {
        const gr::Plan& plan = ref.plan(); const gr::Step& own = gr::StepsOf(plan, s.work())[n]; ref.go(own);
        const bool run = step.what == gr::Do::Run; Row& row = rows_[run ? size_t(step.shader) : rows_.size() - 1]; ++row.steps; bool carried = false;
        gr::AlignConsts c{}; if (run && step.consts && plan.consts[step.consts].size() == sizeof c) std::memcpy(&c, plan.consts[step.consts].data(), sizeof c);
        for (const gr::Use& u : step.uses) carried = carried || (u.how != gr::How::Write && off[u.id]);
        for (const gr::Use& u : step.uses) {
            const bool wrote = u.how == gr::How::Write || u.how == gr::How::Both; if (!wrote && n != dump) continue;
            const size_t size = bytes(u.id); const uint8_t* should = right(u.id); if (!read(u.id, is.data())) return false;
            if (n == dump) for (const uint8_t* from : {should, static_cast<const uint8_t*>(is.data())})
                std::ofstream(folder + "/" + std::to_string(n) + "-" + std::to_string(u.slot) + (u.how == gr::How::Texture ? "t" : "u") + (from == should ? ".ref" : ".engine"), std::ios::binary).write(reinterpret_cast<const char*>(from), std::streamsize(size));
            if (!wrote) continue;
            const gr::Resource& r = plan.res[u.id]; const size_t wide_ = wide(r), word = r.form == gr::Form::Luma ? wide_ : sizeof(uint32_t); std::vector<Far> bad;
            for (size_t at = 0; at < size; at += wide_) if (std::memcmp(&is[at], should + at, wide_)) { int64_t by = 0; for (size_t k = at; k < at + wide_; k += word) by = std::max(by, std::abs(place(is.data() + k, word) - place(should + k, word))); bad.push_back({by, at / wide_}); }
            std::sort(bad.begin(), bad.end(), [](const Far& a, const Far& b) { return a.by != b.by ? a.by > b.by : a.at < b.at; });
            row.values += size / wide_; row.differ += bad.size(); off[u.id] = !bad.empty(); if (bad.empty()) continue;
            row.most = std::max(row.most, bad[0].by); if (!silent) tell(row, c, r, u.id, bad, size / wide_, should, word, carried);
            if (heal == ",all," || heal.find("," + std::string(row.name) + ",") != std::string::npos) { if (!write(u.id, should)) return false; off[u.id] = false; }
        }
        ++n; return true;
    }
    std::string text() const
    {
        std::string t; size_t equal = 0, used = 0; for (const Row& r : rows_) { if (!r.steps) continue; ++used; equal += !r.differ; if (!r.differ) continue;
            char b[160]; std::snprintf(b, sizeof b, "  %s: %zu of %zu values in %zu steps are not the reference's, by %lld places at most\n", r.name, r.differ, r.values, r.steps, (long long)r.most); t += b; }
        return "STEPS " + std::to_string(n) + ", " + std::to_string(used) + " kinds (copy and clear: one), " + std::to_string(equal) + " of them the reference's bits\n" + t;
    }

private:
    static constexpr int kThreads = 8;
    struct Far { int64_t by; size_t at; };
    size_t wide(const gr::Resource& r) const { return r.form == gr::Form::Luma ? gr::SampleBytes(s.store()) : r.form == gr::Form::Data ? r.h : r.form == gr::Form::R32F ? sizeof(float) : r.form == gr::Form::RG32F ? sizeof(float[2]) : sizeof(float[4]); }   // bytes of an element
    const uint8_t* right(uint16_t id) const { return id == gr::kShown ? want.data() : id < gr::kOwn ? static_cast<const uint8_t*>(s.drawn(at_ - 1 + id)) : ref.at<uint8_t>(id); }
    static int64_t place(const uint8_t* from, size_t word)   // of a float among all floats; a sample as it is
    {
        uint32_t v = 0; std::memcpy(&v, from, word); return v >> 31 ? -int64_t(v & INT32_MAX) : int64_t(v);
    }
    void tell(const Row& row, const gr::AlignConsts& c, const gr::Resource& r, uint16_t id, const std::vector<Far>& bad, size_t all, const uint8_t* should, size_t word, bool carried) const
    {
        constexpr size_t kShow = 6; const size_t across = r.form == gr::Form::Data ? std::max(c.NX, 1u) : r.w;
        std::printf("step %zu %s %ux%u R %d CI %d para %d, writes %u (%ux%u): %zu of %zu differ, %lld places at most; %s\n", n, row.name, c.W, c.H, c.R, c.CI, c.para, unsigned(id), r.w, r.h, bad.size(), all, (long long)bad[0].by, carried ? "carried" : "ORIGIN");
        for (size_t k = 0; k < std::min(kShow, bad.size()); ++k) { std::printf("    %zu,%zu by %lld:", bad[k].at % across, bad[k].at / across, (long long)bad[k].by);
            for (const uint8_t* from : {is.data(), should}) { std::printf(from == should ? "  reference" : "  engine"); for (size_t i = 0; i < wide(r); i += word) { uint32_t v = 0; std::memcpy(&v, from + bad[k].at * wide(r) + i, word); if (r.form == gr::Form::Luma) std::printf(" %u", v); else std::printf(" %.9g", double(std::bit_cast<float>(v))); } }
            std::printf("\n"); }
    }
    const Scene& s; int at_; Out read; In write; gr::Reference ref; std::vector<uint8_t> want, is; std::vector<bool> off; size_t n = 0, dump = SIZE_MAX; std::string folder;
    std::vector<Row> rows_ = {
#define PM_GRAIN_SHADER(name, file, entry, define) {#name},
#include "../../logic/picture/grain_shaders.inc"
#undef PM_GRAIN_SHADER
        {"copy or clear"}};
};

}  // namespace grain_scene
