// zluda_vsr_test: the parts of the ZLUDA VSR route that run without an AMD GPU (engine/include/pushmpc/zluda_vsr.h,
// engine/src/ZludaVsrClient.h): NGX CUDA parameter packing, the worker protocol, LZ4 + the cubin -> PTX index, the
// picture check, the refusals ("no AMD GPU", "no ZLUDA", "no nvngx_vsr"), the self-test record, and the whole worker
// round trip with the STUB worker on WARP (frames, a worker that exits, one that hangs, one that refuses). Never on a
// hardware GPU: every D3D12 device here is WARP.
//
//   zluda_vsr_test [--stub <zluda_vsr_stub_worker.exe>] [--real <pushcore_zluda_vsr_worker.exe>] [--vsr-dll <nvngx_vsr.dll>]
// One module per part on the one runner (tests/contract/logic_test.h); a module whose program is not given is skipped.
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>
#include "pushmpc/unlocks.h"
#include "pushmpc/zluda_vsr.h"
#include "../../engine/src/ZludaVsrClient.h"
#include "../../platform/store/own_root.h"   // the registry rows: this run's own root
#include "../contract/logic_test.h"   // the one runner: one module per part, CHECK_MSG, the verdict line

using Microsoft::WRL::ComPtr;

namespace {
// a module's program from its option, or "" (the module is skipped)
std::wstring Program(const char* key) { return std::filesystem::path(logic_test::Option(key)).wstring(); }

// ---- packing
struct Recorder {
    std::map<std::string, unsigned> u; std::map<std::string, void*> p;
    void Set(const char* n, unsigned v) { u[n] = v; }
    void Set(const char* n, void* v) { p[n] = v; }
};
LOGIC_MODULE(packing)
{
    void* ctx = reinterpret_cast<void*>(uintptr_t(0x1111)); void* stream = reinterpret_cast<void*>(uintptr_t(0x2222));
    for (uint32_t layout : pmz::kLayoutOrder) {
        Recorder c; pmz::PackCreate(c, 960, 540, 1920, 1080, 3, layout, ctx, stream);
        const bool withCtx = !(layout & pmz::kLayoutNoContext);
        CHECK_MSG(c.u["Width"] == 960 && c.u["Height"] == 540 && c.u["OutWidth"] == 1920 && c.u["OutHeight"] == 1080 && c.u["VSR.QualityLevel"] == 3 &&
                  c.u["CreationNodeMask"] == 1 && c.u["VisibilityNodeMask"] == 1, "create: sizes, quality, node masks (layout %u)", layout);
        CHECK_MSG(withCtx ? (c.p["Input1"] == ctx && c.p["Input2"] == stream) : (c.p.count("Input1") == 0 && c.p.count("Input2") == 0),
                  "%s", withCtx ? "create: Input1 = CUcontext, Input2 = CUstream (NVIDIA's CUDA feature convention)" : "create: no context / stream (layout bit 2)");
        pmz::CudaImage in{ 0xABCDull, 960, 540, 3840, 28 }, out{ 0xBEEFull, 1920, 1080, 7680, 28 };
        Recorder e; pmz::PackEvaluate(e, in, out, 3, layout);
        const bool value = layout & pmz::kLayoutHandleValue;
        CHECK_MSG(value ? (e.p["Input1"] == reinterpret_cast<void*>(uintptr_t(0xABCD)) && e.p["Output"] == reinterpret_cast<void*>(uintptr_t(0xBEEF)))
                        : (e.p["Input1"] == &in && e.p["Output"] == &out),
                  "%s", value ? "evaluate: images as the texture / surface object value" : "evaluate: images as a pointer to { object, width, height, pitch, format }");
        CHECK_MSG(e.u["Rect.X"] == 0 && e.u["Rect.Y"] == 0 && e.u["Rect.W"] == 960 && e.u["Rect.H"] == 540 && e.u["OutRect.W"] == 1920 && e.u["OutRect.H"] == 1080 && e.u["VSR.QualityLevel"] == 3,
                  "evaluate: Rect / OutRect / quality");
    }
    pmz::CudaImage img{ 0x123456789ull, 1, 2, 3, 4 };
    uint64_t first = 0; memcpy(&first, &img, 8);
    CHECK_MSG(first == 0x123456789ull && sizeof(img) == 24, "descriptor: the object is the first 8 bytes (what NGX reads)");
}

// ---- protocol
LOGIC_MODULE(protocol)
{
    pmz::Init i = pmz::MakeInit();
    i.inW = 1920; i.inH = 1080; i.outW = 3840; i.outH = 2160; i.quality = 2; i.handles = { 1, 2, 3, 4 };
    pmz::PutPath(i.zluda, L"C:\\z"); pmz::PutPath(i.vsr, L"C:\\v.dll"); pmz::PutPath(i.cache, L"C:\\c"); pmz::PutPath(i.log, L"C:\\l.log");
    CHECK_MSG(pmz::ValidateInit(i).empty(), "a valid initialisation passes");
    auto bad = [&](auto edit, const char* what) { pmz::Init j = i; edit(j); CHECK_MSG(!pmz::ValidateInit(j).empty(), "refused: %s", what); };
    bad([](pmz::Init& j) { j.h.magic = 0; }, "wrong magic");
    bad([](pmz::Init& j) { j.h.bytes = 12; }, "wrong size");
    bad([](pmz::Init& j) { j.h.sequence = 7; }, "non-zero sequence");
    bad([](pmz::Init& j) { j.outW = 1000; }, "output smaller than input");
    bad([](pmz::Init& j) { j.inW = 32; }, "input below 64");
    bad([](pmz::Init& j) { j.outW = 9000; j.outH = 4320; }, "output above 8K");
    bad([](pmz::Init& j) { j.inW = 640; j.outW = 3840; }, "more than 4x");
    bad([](pmz::Init& j) { j.quality = 0; }, "quality 0");
    bad([](pmz::Init& j) { j.quality = 5; }, "quality 5");
    bad([](pmz::Init& j) { j.layout = 4; }, "layout 4");
    bad([](pmz::Init& j) { j.handles[2] = 0; }, "a missing handle");
    bad([](pmz::Init& j) { j.vsr.fill(L'x'); }, "an unterminated path");
    bad([](pmz::Init& j) { j.cache[0] = 0; }, "an empty path");
    CHECK_MSG(pmz::ValidExtent(64, 64, 64, 64) && pmz::ValidExtent(4096, 2304, 7680, 4320) && !pmz::ValidExtent(4097, 2160, 7680, 4320), "extent limits");
    const auto e = pmz::MakeEvaluate(5);
    CHECK_MSG(pmz::ValidHeader(e.h, pmz::Op::Evaluate, pmz::Bytes<pmz::Evaluate>()) && e.h.sequence == 5, "evaluate header");
    const auto s = pmz::MakeStop(9);
    CHECK_MSG(pmz::ValidHeader(s, pmz::Op::Stop, sizeof(pmz::Header)), "stop header");
    const auto r = pmz::MakeReply(3, 1, std::string(2000, 'y'), 1.5f);
    CHECK_MSG(pmz::ValidHeader(r.h, pmz::Op::Reply, pmz::Bytes<pmz::Reply>()) && r.result == 1 && r.message.back() == 0 && strlen(r.message.data()) == r.message.size() - 1, "reply: long messages are cut and terminated");
}

// ---- LZ4, ELF, PTX index
std::vector<uint8_t> Lz4Literal(const std::string& s)
{
    // one literal-only sequence
    std::vector<uint8_t> b;
    size_t n = s.size();
    if (n < 15) b.push_back(uint8_t(n << 4));
    else { b.push_back(0xF0); n -= 15; while (n >= 255) { b.push_back(255); n -= 255; } b.push_back(uint8_t(n)); }
    b.insert(b.end(), s.begin(), s.end());
    return b;
}
std::vector<uint8_t> MakeElf(const std::vector<std::string>& kernels, uint32_t sm)
{
    // header, then the string table, then the section headers: null, .shstrtab, .text.<k>...
    std::string str(1, '\0');
    std::vector<uint32_t> names;
    names.push_back(uint32_t(str.size())); str += ".shstrtab"; str += '\0';
    for (const auto& k : kernels) { names.push_back(uint32_t(str.size())); str += ".text." + k; str += '\0'; }
    const uint64_t stroff = 64, shoff = (64 + str.size() + 7) & ~7ull;
    const uint16_t shnum = uint16_t(2 + kernels.size());
    std::vector<uint8_t> b(size_t(shoff + shnum * 64), 0);
    b[0] = 0x7F; b[1] = 'E'; b[2] = 'L'; b[3] = 'F'; b[4] = 2; b[5] = 1; b[6] = 1;
    const uint16_t type = 2, em = pmz::kEmCuda, shent = 64, strndx = 1; const uint32_t flags = sm | (sm << 16);
    memcpy(&b[16], &type, 2); memcpy(&b[18], &em, 2); memcpy(&b[40], &shoff, 8); memcpy(&b[48], &flags, 4);
    memcpy(&b[58], &shent, 2); memcpy(&b[60], &shnum, 2); memcpy(&b[62], &strndx, 2);
    memcpy(&b[stroff], str.data(), str.size());
    for (uint16_t i = 1; i < shnum; ++i) {
        uint8_t* h = &b[size_t(shoff + i * 64)];
        const uint32_t nm = names[i - 1], t = i == 1 ? 3u : 1u;
        memcpy(h, &nm, 4); memcpy(h + 4, &t, 4);
        const uint64_t off = i == 1 ? stroff : 0, sz = i == 1 ? str.size() : 0;
        memcpy(h + 24, &off, 8); memcpy(h + 32, &sz, 8);
    }
    return b;
}
void AppendEntry(std::vector<uint8_t>& fat, uint16_t kind, const std::vector<uint8_t>& payload, bool compressed, size_t rawSize)
{
    std::vector<uint8_t> h(64, 0);
    const uint32_t ehs = 64; const uint64_t size = payload.size(); const uint32_t csz = uint32_t(payload.size());
    const uint64_t flags = compressed ? 0x2041 : 0x41, dsz = compressed ? rawSize : 0;
    memcpy(&h[0], &kind, 2); memcpy(&h[4], &ehs, 4); memcpy(&h[8], &size, 8); memcpy(&h[16], &csz, 4); memcpy(&h[40], &flags, 8); memcpy(&h[56], &dsz, 8);
    fat.insert(fat.end(), h.begin(), h.end()); fat.insert(fat.end(), payload.begin(), payload.end());
}
std::vector<uint8_t> Fatbin(const std::vector<std::vector<uint8_t>>& entries)
{
    std::vector<uint8_t> body;
    for (const auto& e : entries) body.insert(body.end(), e.begin(), e.end());
    std::vector<uint8_t> f(16, 0);
    const uint32_t magic = 0xBA55ED50; const uint16_t ver = 1, hsz = 16; const uint64_t fsz = body.size();
    memcpy(&f[0], &magic, 4); memcpy(&f[4], &ver, 2); memcpy(&f[6], &hsz, 2); memcpy(&f[8], &fsz, 8);
    f.insert(f.end(), body.begin(), body.end());
    return f;
}
LOGIC_MODULE(lz4_index)
{
    std::vector<uint8_t> out;
    const auto lit = Lz4Literal("hello");
    CHECK_MSG(pmz::Lz4Block(lit.data(), lit.size(), out, 5) && std::string(out.begin(), out.end()) == "hello", "LZ4: a literal run");
    const uint8_t match[] = { 0x35, 'a', 'b', 'c', 0x03, 0x00 };   // "abc" + a 9-byte match at offset 3
    CHECK_MSG(pmz::Lz4Block(match, sizeof(match), out, 12) && std::string(out.begin(), out.end()) == "abcabcabcabc", "LZ4: an overlapping match");
    const uint8_t badOffset[] = { 0x35, 'a', 'b', 'c', 0x00, 0x00 };
    CHECK_MSG(!pmz::Lz4Block(badOffset, sizeof(badOffset), out, 12), "LZ4: offset 0 refused");
    const uint8_t overrun[] = { 0x35, 'a', 'b', 'c', 0x09, 0x00 };
    CHECK_MSG(!pmz::Lz4Block(overrun, sizeof(overrun), out, 12), "LZ4: an offset before the start refused");
    const auto longLit = Lz4Literal(std::string(300, 'q'));
    CHECK_MSG(pmz::Lz4Block(longLit.data(), longLit.size(), out, 300) && out.size() == 300, "LZ4: a long literal length");
    CHECK_MSG(!pmz::Lz4Block(lit.data(), lit.size(), out, 4), "LZ4: more output than declared refused");

    const std::string ptxA = ".version 8.6\n.target sm_80\n.address_size 64\n.visible .entry conv_a(\n.param .u64 p)\n{ ret; }\n.visible .entry conv_b(\n.param .u64 p)\n{ ret; }\n";
    const std::string ptxB = ".version 8.6\n.target sm_80\n.visible .entry upsample_c()\n{ ret; }\n";
    const auto elfAB = MakeElf({ "conv_a", "conv_b" }, 80), elfC = MakeElf({ "upsample_c" }, 80), elfX = MakeElf({ "turing_only" }, 75), elfMixed = MakeElf({ "conv_a", "upsample_c" }, 80);
    CHECK_MSG(pmz::IsCudaElf(elfAB.data()) && pmz::ElfSize(elfAB.data()) == elfAB.size(), "ELF: CUDA image and its size from the header");
    const auto k = pmz::ElfKernels(elfAB.data(), elfAB.size());
    CHECK_MSG(k.size() == 2 && k[0] == "conv_a" && k[1] == "conv_b", "ELF: kernel names from .text.<name>");
    std::vector<uint8_t> e1, e2;
    AppendEntry(e1, 1, std::vector<uint8_t>(ptxA.begin(), ptxA.end()), false, 0);
    const auto comp = Lz4Literal(ptxB);
    AppendEntry(e2, 1, comp, true, ptxB.size());
    std::vector<uint8_t> e3; AppendEntry(e3, 2, elfC, false, 0);   // an ELF inside a fatbin is not a "standalone" cubin
    std::vector<uint8_t> image(100, 0xCC);
    for (const auto& f : { Fatbin({ e1 }), Fatbin({ e2, e3 }) }) { image.insert(image.end(), f.begin(), f.end()); image.insert(image.end(), 37, 0); }
    const size_t elfAt = image.size(); image.insert(image.end(), elfAB.begin(), elfAB.end()); image.insert(image.end(), 16, 0);
    image.insert(image.end(), elfX.begin(), elfX.end());
    pmz::PtxIndex idx;
    CHECK_MSG(idx.Build(image.data(), image.size()) && idx.Modules() == 2 && idx.stats().compressed == 1 && idx.stats().bad == 0 && idx.stats().elfInFatbin == 1, "index: 2 PTX modules (1 LZ4), the fatbin's ELF counted apart");
    const std::string* m = idx.ForCubin(image.data() + elfAt);
    CHECK_MSG(m && m->find("conv_b") != std::string::npos, "index: a cubin maps to the PTX module with all its kernels");
    CHECK_MSG(idx.ForCubin(elfC.data()) && idx.ForCubin(elfC.data())->find("upsample_c") != std::string::npos, "index: the LZ4 module is found too");
    CHECK_MSG(!idx.ForCubin(elfX.data()), "index: a kernel without PTX maps to nothing (passed on as it is)");
    CHECK_MSG(!idx.ForCubin(elfMixed.data()), "index: kernels spread over two modules map to nothing");
    CHECK_MSG(!idx.ForCubin(ptxA.c_str()), "index: PTX text is not a cubin");
    auto cov = pmz::Coverage(image.data(), image.size(), idx);
    CHECK_MSG(cov.cubins[80] >= 1 && cov.mapped[80] >= 1 && cov.cubins[75] == 1 && cov.mapped[75] == 0 && cov.unmapped.size() == 1, "coverage: sm_80 mapped, the sm_75-only kernel listed");
}

// nvngx_vsr.dll coverage (--vsr-dll): every standalone sm_80 cubin has a PTX twin
LOGIC_MODULE(real_dll)
{
    const std::wstring dll = Program("vsr-dll");
    if (dll.empty()) { logic_test::Skip(lt_counts_, "no --vsr-dll <nvngx_vsr.dll>"); return; }
    HANDLE f = CreateFileW(dll.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) { CHECK_MSG(false, "the DLL can be read"); return; }
    LARGE_INTEGER sz{}; GetFileSizeEx(f, &sz);
    std::vector<uint8_t> img(size_t(sz.QuadPart)); DWORD got = 0;
    ReadFile(f, img.data(), DWORD(img.size()), &got, nullptr); CloseHandle(f);
    pmz::PtxIndex idx;
    const bool built = idx.Build(img.data(), img.size());
    CHECK_MSG(built && idx.stats().bad == 0, "%s", std::format("{} PTX modules from {} fatbins, {} LZ4, {} unreadable", idx.Modules(), idx.stats().fatbins, idx.stats().compressed, idx.stats().bad).c_str());
    const auto c = pmz::Coverage(img.data(), img.size(), idx);
    for (const auto& [smv, n] : c.cubins) printf("        sm_%d: %zu standalone cubins, %zu with a PTX twin\n", smv, n, c.mapped.count(smv) ? c.mapped.at(smv) : 0);
    const size_t c80 = c.cubins.count(80) ? c.cubins.at(80) : 0, m80 = c.mapped.count(80) ? c.mapped.at(80) : 0;
    CHECK_MSG(c80 == 0 || m80 == c80, "every standalone sm_80 cubin has a PTX twin (%zu of %zu)", m80, c80);
}

// ---- picture check
LOGIC_MODULE(judge)
{
    const uint32_t w = 160, h = 90, ow = 320, oh = 180;
    const auto in = pmz::MakeInput(w, h);
    const auto bic = pmz::Bicubic(in, w, h, ow, oh);
    CHECK_MSG(pmz::Judge(in, w, h, bic, ow, oh, true).pass, "a bicubic upscale passes");
    CHECK_MSG(!pmz::Judge(in, w, h, std::vector<uint8_t>(size_t(ow) * oh * 4, 0), ow, oh, true).pass, "a black output fails (blank)");
    CHECK_MSG(!pmz::Judge(in, w, h, bic, ow, oh, false).pass, "a removed device fails");
    CHECK_MSG(!pmz::Judge(in, w, h, std::vector<uint8_t>(10), ow, oh, true).pass, "a short read back fails");
    // a softer picture: 5x5 box blur of the bicubic result
    std::vector<uint8_t> soft = bic;
    for (uint32_t y = 2; y + 2 < oh; ++y) for (uint32_t x = 2; x + 2 < ow; ++x) for (int c = 0; c < 3; ++c) {
        int s = 0; for (int j = -2; j <= 2; ++j) for (int i = -2; i <= 2; ++i) s += bic[(size_t(y + j) * ow + x + i) * 4 + c];
        soft[(size_t(y) * ow + x) * 4 + c] = uint8_t(s / 25);
    }
    const auto v = pmz::Judge(in, w, h, soft, ow, oh, true);
    CHECK_MSG(!v.pass && v.sharp < 0.9, "a blurred output fails (softer than bicubic)");
    std::vector<uint8_t> wrong = bic; for (size_t i = 0; i < wrong.size(); i += 4) { wrong[i] = 255 - wrong[i]; wrong[i + 1] = 255 - wrong[i + 1]; }
    CHECK_MSG(!pmz::Judge(in, w, h, wrong, ow, oh, true).pass, "an output that lost the picture fails (PSNR)");
}

// ---- refusals and the unlock ZludaVsr
LOGIC_MODULE(refusals)
{
    auto e = pmz::Check(0x10DE, 1, true, L"", true);
    CHECK_MSG(!e.hardware && e.why.find("no AMD GPU") != std::string::npos, "NVIDIA: refused, no AMD GPU");
    e = pmz::Check(0x8086, 11, true, L"", true);
    CHECK_MSG(!e.hardware && e.why.find("no AMD GPU") != std::string::npos, "Intel: refused, no AMD GPU");
    e = pmz::Check(0x1002, 8, true, L"", true);
    CHECK_MSG(!e.hardware && e.why.find("RDNA3 / RDNA4") != std::string::npos, "RX 6000: refused (RX 7000 / 9000 only)");
    e = pmz::Check(0x1002, 7, false, L"", true);
    CHECK_MSG(e.hardware && !e.files && e.why.find("HIP") != std::string::npos, "RX 7000 without HIP: no files");
    e = pmz::Check(0x1002, 6, true, L"nvcuda.dll", true);
    CHECK_MSG(e.hardware && !e.files && e.why.find("ZLUDA is not installed") != std::string::npos && e.why.find("nvcuda.dll") != std::string::npos, "RX 9000 without ZLUDA: no ZLUDA");
    e = pmz::Check(0x1002, 7, true, L"", false);
    CHECK_MSG(e.hardware && !e.files && e.why.find("nvngx_vsr.dll") != std::string::npos, "RX 7000 without nvngx_vsr.dll: no nvngx_vsr");
    e = pmz::Check(0x1002, 7, true, L"", true);
    CHECK_MSG(e.hardware && e.files && e.why.empty(), "RX 7000 with everything: eligible");
    // the file layout on disk
    const auto root = std::filesystem::temp_directory_path() / std::format("pushmpc-zluda-test-{}", GetCurrentProcessId());
    std::error_code ec;
    std::filesystem::create_directories(root / "runtime" / "experimental", ec);
    std::filesystem::create_directories(root / "runtime" / "amd-nr-rdna3" / "zluda", ec);
    std::filesystem::create_directories(root / "runtime" / "zluda-vsr", ec);
    std::filesystem::create_directories(root / "runtime" / "nvidia-vfg", ec);
    const std::wstring rt = (root / "runtime" / "experimental").wstring();
    auto touch = [](const std::filesystem::path& p) { FILE* f = nullptr; _wfopen_s(&f, p.c_str(), L"wb"); if (f) fclose(f); };
    CHECK_MSG(pmz::MissingZluda(rt) == L"nvapi64.dll", "files: an empty ZLUDA folder names nvapi64.dll first");
    for (const wchar_t* n : { L"nvapi64.dll", L"zluda_nvapi.dll", L"zluda_real.dll" }) touch(root / "runtime" / "amd-nr-rdna3" / "zluda" / n);
    CHECK_MSG(pmz::MissingZluda(rt) == L"nvcuda.dll", "files: the first missing ZLUDA file is named");
    for (const wchar_t* n : { L"nvcuda.dll", L"nvngx.dll" }) touch(root / "runtime" / "amd-nr-rdna3" / "zluda" / n);
    CHECK_MSG(pmz::MissingZluda(rt).empty(), "files: a complete ZLUDA folder");
    CHECK_MSG(pmz::FindVsr(rt).empty(), "files: no nvngx_vsr.dll anywhere");
    touch(root / "runtime" / "nvidia-vfg" / "nvngx_vsr.dll");
    CHECK_MSG(pmz::FindVsr(rt).find(L"nvidia-vfg") != std::wstring::npos, "files: the Video Effects copy when it is the only one");
    touch(root / "runtime" / "zluda-vsr" / "nvngx_vsr.dll");
    CHECK_MSG(pmz::FindVsr(rt).find(L"zluda-vsr") != std::wstring::npos, "files: the product's own AMD copy first");
    std::filesystem::remove_all(root, ec);

    using namespace pmu;
    SelfTest none; SelfTest pass; pass.known = true; pass.passed = true; pass.reason = L"pass layout=2 ms=7.250 at 960x540 x2"; pass.when = L"2026-11-26T00:00:00Z";
    SelfTest fail; fail.known = true; fail.passed = false; fail.reason = L"layout 0: CreateFeature 0xBAD00001";
    auto d = DecideUnlock(Unlock::ZludaVsr, UnlockMode::Auto, false, L"needs an AMD RX 7000 or RX 9000 (no AMD GPU)", pass);
    CHECK_MSG(!d.on && !d.runSelfTest && d.why.find(L"not for this GPU") != std::wstring::npos, "ineligible: off, no self-test");
    d = DecideUnlock(Unlock::ZludaVsr, UnlockMode::Auto, true, L"", none);
    CHECK_MSG(!d.on && d.runSelfTest, "eligible, untested: off until the self-test ran (it is started)");
    d = DecideUnlock(Unlock::ZludaVsr, UnlockMode::Auto, true, L"", pass);
    CHECK_MSG(d.on && !d.runSelfTest, "self-test passed: on");
    d = DecideUnlock(Unlock::ZludaVsr, UnlockMode::Auto, true, L"", fail);
    CHECK_MSG(!d.on && !d.runSelfTest && d.why.find(L"0xBAD00001") != std::wstring::npos, "self-test failed: off with its reason");
    d = DecideUnlock(Unlock::ZludaVsr, UnlockMode::Off, true, L"", pass, false, L"PUSHMPC_DISABLE_ZLUDAVSR=1");
    CHECK_MSG(!d.on && d.why.find(L"off") != std::wstring::npos, "off switch wins over a pass");
    d = DecideUnlock(Unlock::ZludaVsr, UnlockMode::On, true, L"", none);
    CHECK_MSG(d.on, "forced on (testers) without a result");
    CHECK_MSG(EnvName(Unlock::ZludaVsr) == L"PUSHMPC_DISABLE_ZLUDAVSR", "env name PUSHMPC_DISABLE_ZLUDAVSR");
    CHECK_MSG(pmz::LayoutFromReason(pass.reason) == 2 && std::fabs(pmz::MsFromReason(pass.reason) - 7.25) < 1e-6, "the record: layout and ms read back");
    CHECK_MSG(pmz::LayoutFromReason(L"no layout") == 0 && pmz::MsFromReason(L"nothing") < 0, "the record: absent values");
    // the registry round trip on this run's own root (never the user's key)
    const pm::test::OwnRoot own(L"zluda");
    const std::wstring key = SelfTestKey(0x1002, 0x744C, L"32.0.21025.1000");
    WriteSelfTest(Unlock::ZludaVsr, key, true, L"pass layout=1 ms=5.000 at 960x540 x2");
    const auto back = ReadSelfTest(Unlock::ZludaVsr, key);
    CHECK_MSG(back.known && back.passed && pmz::LayoutFromReason(back.reason) == 1, "registry: the record round trip (scratch key)");
    CHECK_MSG(!ReadSelfTest(Unlock::ZludaVsr, SelfTestKey(0x1002, 0x744C, L"32.0.21025.2000")).known, "registry: another driver = no result (the test runs again)");
}

// ---- the worker round trip with the stub, on WARP
struct Warp {
    ComPtr<ID3D12Device> dev; ComPtr<ID3D12CommandQueue> q; ComPtr<ID3D12CommandAllocator> a; ComPtr<ID3D12GraphicsCommandList> l;
    ComPtr<ID3D12Fence> f; UINT64 v = 0; HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    bool Init()
    {
        ComPtr<IDXGIFactory4> fac; ComPtr<IDXGIAdapter> warp;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&fac))) || FAILED(fac->EnumWarpAdapter(IID_PPV_ARGS(&warp)))) return false;
        if (FAILED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev)))) return false;
        D3D12_COMMAND_QUEUE_DESC qd{}; qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        return SUCCEEDED(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&q))) && SUCCEEDED(dev->CreateCommandAllocator(qd.Type, IID_PPV_ARGS(&a))) &&
               SUCCEEDED(dev->CreateCommandList(0, qd.Type, a.Get(), nullptr, IID_PPV_ARGS(&l))) && SUCCEEDED(l->Close()) &&
               SUCCEEDED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&f)));
    }
    void Begin() { a->Reset(); l->Reset(a.Get(), nullptr); }
    void Exec() { l->Close(); ID3D12CommandList* x[] = { l.Get() }; q->ExecuteCommandLists(1, x); }
    bool Flush(DWORD ms = 20000) { q->Signal(f.Get(), ++v); if (f->GetCompletedValue() >= v) return true; f->SetEventOnCompletion(v, ev); return WaitForSingleObject(ev, ms) == WAIT_OBJECT_0; }
    void Barrier(ID3D12Resource* r, D3D12_RESOURCE_STATES x, D3D12_RESOURCE_STATES y)
    {
        D3D12_RESOURCE_BARRIER b{}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b.Transition.pResource = r; b.Transition.StateBefore = x; b.Transition.StateAfter = y;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES; l->ResourceBarrier(1, &b);
    }
    ComPtr<ID3D12Resource> Tex(UINT w, UINT h)
    {
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC rd{}; rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; rd.Width = w; rd.Height = h; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
        rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM; rd.SampleDesc.Count = 1;
        ComPtr<ID3D12Resource> r; dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&r)); return r;
    }
    ComPtr<ID3D12Resource> Buf(UINT64 n, D3D12_HEAP_TYPE t)
    {
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = t;
        D3D12_RESOURCE_DESC rd{}; rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; rd.Width = n; rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1; rd.SampleDesc.Count = 1; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ComPtr<ID3D12Resource> r; dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, t == D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&r)); return r;
    }
    bool Upload(ID3D12Resource* t, const std::vector<uint8_t>& px, UINT w, UINT h)
    {
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{}; UINT64 total = 0; const auto d = t->GetDesc(); dev->GetCopyableFootprints(&d, 0, 1, 0, &fp, nullptr, nullptr, &total);
        auto s = Buf(total, D3D12_HEAP_TYPE_UPLOAD); uint8_t* m = nullptr; s->Map(0, nullptr, reinterpret_cast<void**>(&m));
        for (UINT y = 0; y < h; ++y) memcpy(m + fp.Offset + size_t(y) * fp.Footprint.RowPitch, &px[size_t(y) * w * 4], size_t(w) * 4);
        s->Unmap(0, nullptr);
        Begin(); D3D12_TEXTURE_COPY_LOCATION dst{ t, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX }, src{ s.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT }; src.PlacedFootprint = fp;
        Barrier(t, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST); l->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr); Barrier(t, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
        Exec(); return Flush();
    }
    std::vector<uint8_t> Read(ID3D12Resource* t, UINT w, UINT h)
    {
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{}; UINT64 total = 0; const auto d = t->GetDesc(); dev->GetCopyableFootprints(&d, 0, 1, 0, &fp, nullptr, nullptr, &total);
        auto rb = Buf(total, D3D12_HEAP_TYPE_READBACK);
        Begin(); D3D12_TEXTURE_COPY_LOCATION src{ t, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX }, dst{ rb.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT }; dst.PlacedFootprint = fp;
        Barrier(t, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE); l->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr); Barrier(t, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
        Exec(); std::vector<uint8_t> out; if (!Flush()) return out;
        out.resize(size_t(w) * h * 4); uint8_t* m = nullptr; rb->Map(0, nullptr, reinterpret_cast<void**>(&m));
        for (UINT y = 0; y < h; ++y) memcpy(&out[size_t(y) * w * 4], m + fp.Offset + size_t(y) * fp.Footprint.RowPitch, size_t(w) * 4);
        rb->Unmap(0, nullptr); return out;
    }
};

void Env(const wchar_t* n, const wchar_t* v) { SetEnvironmentVariableW(n, v); }

// every start of a stand-in with a log of its own (one that lives on keeps its file), and for a row that is red what the stand-ins of the last three wrote: a row has no more
std::vector<std::filesystem::path> gLogs;
bool Start(pmz::WorkerClient& c, Warp& g, pmz::WorkerClient::Config cfg)
{
    gLogs.push_back(std::filesystem::path(cfg.cache) / std::format("worker-{}.log", gLogs.size() + 1));
    cfg.log = gLogs.back().wstring();
    return c.Open(g.dev.Get(), cfg);
}
std::string Told()
{
    std::string all;
    for (size_t i = gLogs.size() > 3 ? gLogs.size() - 3 : 0; i < gLogs.size(); ++i) {
        std::ifstream in(gLogs[i], std::ios::binary);
        all += std::format("\n      start {}:{}", i + 1, in ? "" : " no log, it never read its orders");
        for (std::string l; std::getline(in, l);) all += " [" + l + "]";
    }
    return all;
}

LOGIC_MODULE(stub)
{
    const std::wstring stub = Program("stub");
    if (stub.empty()) { logic_test::Skip(lt_counts_, "no --stub <zluda_vsr_stub_worker.exe>"); return; }
    Warp g;
    if (!g.Init()) { CHECK_MSG(false, "WARP device"); return; }
    const UINT w = 128, h = 96, ow = 256, oh = 192;
    const auto tmp = std::filesystem::temp_directory_path() / std::format("pushmpc-zluda-stub-{}", GetCurrentProcessId());
    std::error_code ec; std::filesystem::create_directories(tmp, ec);
    pmz::WorkerClient::Config cfg;
    cfg.worker = stub; cfg.zluda = tmp.wstring(); cfg.vsr = (tmp / "nvngx_vsr.dll").wstring(); cfg.cache = tmp.wstring();
    cfg.inW = w; cfg.inH = h; cfg.outW = ow; cfg.outH = oh; cfg.quality = 1; cfg.initTimeoutMs = 30000; cfg.frameTimeoutMs = 5000;
    auto src = g.Tex(w, h), dst = g.Tex(ow, oh);
    std::vector<uint8_t> pics[3];
    for (int i = 0; i < 3; ++i) { pics[i] = pmz::MakeInput(w, h); for (size_t p = 0; p < pics[i].size(); p += 4) pics[i][p] = uint8_t(pics[i][p] + 40 * i); }
    // one frame: copy in, run, copy out, then the CPU reads the result (the test only). Judged by its loss alone: the limit of a frame is hang_in_playback's
    constexpr double kNoLimit = 1e9;
    auto frame = [&](pmz::WorkerClient& c, const std::vector<uint8_t>& px, std::vector<uint8_t>* out) -> bool {
        g.Upload(src.Get(), px, w, h);
        g.Begin(); g.Barrier(src.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        c.CopyIn(g.l.Get(), src.Get()); g.Barrier(src.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON); g.Exec();
        if (!c.Run(g.q.Get(), 0, kNoLimit)) return false;
        g.Begin(); g.Barrier(dst.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        c.CopyOut(g.l.Get(), dst.Get()); g.Barrier(dst.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON); g.Exec();
        if (!g.Flush(15000) || c.Lost()) return false;
        if (out) *out = g.Read(dst.Get(), ow, oh);
        return true;
    };
    {
        Env(L"PUSHMPC_ZLUDA_STUB_EXIT_AFTER", nullptr); Env(L"PUSHMPC_ZLUDA_STUB_HANG_AFTER", nullptr); Env(L"PUSHMPC_ZLUDA_STUB_REFUSE", nullptr);
        pmz::WorkerClient c;
        const bool opened = Start(c, g, cfg);
        CHECK_MSG(opened, "the stub worker starts and opens the shared textures and fences: %s%s", c.Error().c_str(), Told().c_str());
        if (!opened) return;
        bool all = true; double worst = 99;
        for (int i = 0; i < 6; ++i) {
            std::vector<uint8_t> out;
            if (!frame(c, pics[i % 3], &out)) { all = false; break; }
            worst = std::min(worst, pmz::Psnr(out, pmz::Bicubic(pics[i % 3], w, h, ow, oh)));
        }
        CHECK_MSG(all && worst > 60, "6 frames through the worker, each the bicubic upscale of its own input (worst PSNR %.1f dB)", worst);
        CHECK_MSG(!c.Lost() && c.LastMs() >= 0, "no loss; the worker reports its time per frame");
        CHECK_MSG(c.Close() && !c.IsOpen(), "a clean stop: the worker ended");
    }
    {
        Env(L"PUSHMPC_ZLUDA_STUB_EXIT_AFTER", L"4");   // its two probes and two frames
        pmz::WorkerClient c;
        bool ok = Start(c, g, cfg);
        for (int i = 0; ok && i < 5; ++i) if (!frame(c, pics[0], nullptr)) break;
        // frame 3 was sent but never finished: Windows ends the shared fence with its process (its value is the highest there is), the reader notices the exit a moment later
        for (int i = 0; ok && !c.Lost() && i < 500; ++i) Sleep(10);
        CHECK_MSG(g.Flush(5000), "the queue does not hang on the lost frame (done fence released)");
        CHECK_MSG(ok && c.Lost() && c.Frames() == pmz::WorkerLife::kProbes + 2, "a worker that exits mid-stream: lost after %llu answers (%s)%s", static_cast<unsigned long long>(c.Frames()), c.Error().c_str(), Told().c_str());
        c.Close();
        Env(L"PUSHMPC_ZLUDA_STUB_EXIT_AFTER", nullptr);
    }
    {
        Env(L"PUSHMPC_ZLUDA_STUB_HANG_AFTER", L"2");
        pmz::WorkerClient::Config hc = cfg; hc.frameTimeoutMs = 1500;
        // C30: the watchdog row judges its one bounded wait by an upper limit of two bounds (w3, the bound x 3, cannot come in under three);
        // the Close rows by outcome only (says not ended, the failed open says so, the next open runs; a Close that never returns ends the
        // run by its timeout): their times are in the row's text, not judged (3773 ms against a bound of 1500 beside GPU arms, CORE-21; no plant reds them)
        pmz::WorkerClient c;
        bool ok = Start(c, g, hc);   // the stub hangs on the first frame after its two probes: no frame must beat the short bound
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; ok && i < 3 && frame(c, pics[1], nullptr); ++i) {}
        const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        const bool lost = c.Lost(), named = c.Error().starts_with("frame 1 took longer"), inBound = s * 1000 < 2.0 * hc.frameTimeoutMs;
        CHECK_MSG(ok && lost && named && inBound, "a worker that hangs: stopped by the watchdog after %.1f s (%s) [ok %d lost %d named %d in bound %d]%s", s, c.Error().c_str(), ok, lost, named, inBound, Told().c_str());
        CHECK_MSG(g.Flush(5000), "the queue does not hang on the hung frame");
        HANDLE killed = OpenProcess(SYNCHRONIZE, FALSE, c.Pid());
        c.Close();
        const bool gone = killed && WaitForSingleObject(killed, 0) == WAIT_OBJECT_0; if (killed) CloseHandle(killed);
        Env(L"PUSHMPC_ZLUDA_STUB_HANG_AFTER", nullptr); Env(L"PUSHMPC_ZLUDA_STUB_REFUSE", L"test");
        const bool again = Start(c, g, cfg);   // at once, on the same client: a worker that refuses at open
        CHECK_MSG(gone && !again && c.Error().find("refused") != std::string::npos, "the killed worker has ended when Close returns (%d); the open at once fails with its reason (%s)%s", gone, c.Error().c_str(), Told().c_str());
        Env(L"PUSHMPC_ZLUDA_STUB_REFUSE", nullptr);
        hc.end = [](HANDLE, UINT) -> BOOL { return TRUE; };   // a worker the kill cannot end: the end reports success, the hung stub lives on
        Env(L"PUSHMPC_ZLUDA_STUB_HANG_AFTER", L"2"); ok = Start(c, g, hc); while (ok && frame(c, pics[1], nullptr)) {}
        const auto t1 = std::chrono::steady_clock::now(); const bool ended = c.Close(); const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();
        Env(L"PUSHMPC_ZLUDA_STUB_HANG_AFTER", L"-1"); hc.initTimeoutMs = hc.frameTimeoutMs; const bool told = !Start(c, g, hc) && c.Error().find(pmz::WorkerClient::kNotEnded) != std::string::npos; const std::string why = c.Error();
        Env(L"PUSHMPC_ZLUDA_STUB_HANG_AFTER", nullptr); const bool next = Start(c, g, cfg) && frame(c, pics[0], nullptr); c.Close();
        CHECK_MSG(ok && !ended && told && next, "a worker the kill cannot end: Close returns in %.0f ms (bound %u ms) and says so; a failed open says so (%s); the next open runs [ok %d not ended %d told %d next %d] %s%s", ms, unsigned(hc.frameTimeoutMs), why.c_str(), ok, !ended, told, next, c.Error().c_str(), Told().c_str());
        // the same worker hung on a frame sent, not yet lost: Close passes all three of its waits (drain, clean exit, end), each in bound
        Env(L"PUSHMPC_ZLUDA_STUB_HANG_AFTER", L"2"); hc.initTimeoutMs = cfg.initTimeoutMs; ok = Start(c, g, hc) && c.Run(g.q.Get(), 0, kNoLimit) && !c.Lost();
        const auto t2 = std::chrono::steady_clock::now(); const bool ended3 = c.Close(); const double ms3 = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t2).count();
        Env(L"PUSHMPC_ZLUDA_STUB_HANG_AFTER", nullptr); const bool next3 = Start(c, g, cfg) && frame(c, pics[0], nullptr); c.Close();
        CHECK_MSG(ok && !ended3 && next3, "a hung worker not yet lost: Close returns in %.0f ms (three waits of %u ms) and says not ended; the next open runs [ok %d not ended %d next %d] %s%s", ms3, unsigned(hc.frameTimeoutMs), ok, !ended3, next3, c.Error().c_str(), Told().c_str());
        // A12-F1: the rows above judge Close against a worker that never ends; this one against a worker the end seam ends half a bound after
        // Close's stop (on the loss it ends nothing): Close's end wait alone must last until then and say ended, at any machine speed
        static DWORD late; late = 0;   // (a captureless seam reads it)
        hc.end = [](HANDLE h, UINT code) -> BOOL { HANDLE d = nullptr; if (!late) return TRUE; if (!DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &d, 0, FALSE, DUPLICATE_SAME_ACCESS)) return FALSE;
                                                   std::thread([d, code] { Sleep(late); TerminateProcess(d, code); CloseHandle(d); }).detach(); return TRUE; };
        Env(L"PUSHMPC_ZLUDA_STUB_HANG_AFTER", L"2"); ok = Start(c, g, hc); while (ok && frame(c, pics[1], nullptr)) {}
        late = hc.frameTimeoutMs / 2; const bool endedLate = c.Close(); Env(L"PUSHMPC_ZLUDA_STUB_HANG_AFTER", nullptr);
        CHECK_MSG(ok && endedLate, "a worker the end seam ends %lu ms after Close's stop (bound %u ms): Close waits for its end and says ended [ok %d ended %d]%s", late, unsigned(hc.frameTimeoutMs), ok, endedLate, Told().c_str());
    }
    {
        pmz::WorkerClient::Config bad = cfg; bad.worker = (tmp / "missing.exe").wstring();
        pmz::WorkerClient c;
        CHECK_MSG(!Start(c, g, bad) && c.Error().find("did not start") != std::string::npos, "no worker exe: the open fails cleanly");
        pmz::WorkerClient::Config big = cfg; big.outW = 1024;
        CHECK_MSG(!Start(c, g, big) && c.Error().find("range") != std::string::npos, "a size outside RTX VSR's range is refused before any worker starts");
    }
    // the self-test through the stub on WARP, recorded on this run's own root (the worker inherits it through the env)
    {
        const pm::test::OwnRoot own(L"zluda");
        auto run = [&](const std::wstring& extra) {
            std::wstring cmd = std::format(L"\"{}\" --self-test --warp 1 --any-vendor --width 128 --height 96 --scale 2 --zluda \"{}\" --vsr \"{}\" --cache \"{}\" --record 1002:744C:test{}",
                                           stub, tmp.wstring(), (tmp / "nvngx_vsr.dll").wstring(), tmp.wstring(), extra);
            STARTUPINFOW si{ sizeof(si) }; PROCESS_INFORMATION pi{};
            if (!CreateProcessW(stub.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return -1;
            WaitForSingleObject(pi.hProcess, 60000); DWORD code = 0; GetExitCodeProcess(pi.hProcess, &code); CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
            return int(code);
        };
        CHECK_MSG(run(L"") == 0, "the self-test (stub) passes on WARP");
        auto t = pmu::ReadSelfTest(pmu::Unlock::ZludaVsr, L"1002:744C:test");
        CHECK_MSG(t.known && t.passed && t.reason.find(L"layout=0") != std::wstring::npos && pmz::MsFromReason(t.reason) > 0, "the self-test recorded pass, layout 0 and its time");
        Env(L"PUSHMPC_ZLUDA_STUB_LAYOUT", L"3");
        CHECK_MSG(run(L"") == 0, "the self-test tries the layouts in turn (the stub takes only layout 3)");
        t = pmu::ReadSelfTest(pmu::Unlock::ZludaVsr, L"1002:744C:test");
        CHECK_MSG(t.passed && pmz::LayoutFromReason(t.reason) == 3, "the layout that passed is recorded");
        Env(L"PUSHMPC_ZLUDA_STUB_LAYOUT", nullptr);
        Env(L"PUSHMPC_ZLUDA_STUB_BLANK", L"1");
        CHECK_MSG(run(L"") == 1, "a blank result fails the self-test");
        t = pmu::ReadSelfTest(pmu::Unlock::ZludaVsr, L"1002:744C:test");
        CHECK_MSG(t.known && !t.passed && t.reason.find(L"blank") != std::wstring::npos, "the failure is recorded with its reason");
        Env(L"PUSHMPC_ZLUDA_STUB_BLANK", nullptr);
    }
    std::filesystem::remove_all(tmp, ec);
}

// ---- ZLUDA-HANG: the worker hangs while pictures play. One picture every kEveryMs, shown kLeadMs after it was given or when it is done; the pass is the graph's
// (PushMpcGraphPasses.cpp) with copies for its draws. What is shown: w = the worker's picture of this frame, p = the plain one, ? = anything else
struct Played { double gapMs = 0; std::string shown; bool lost = false, ok = false; std::string error; };
Played Play(Warp& g, pmz::WorkerClient::Config cfg, const wchar_t* hangAfter)
{
    constexpr int kPictures = 40; constexpr double kEveryMs = 40, kLeadMs = 80, kJudgedBy = 1000;   // kJudgedBy: the interval a frame's limit gets, wide enough for a full PC (worker_life.cpp has the limits themselves)
    const UINT w = cfg.inW, h = cfg.inH, ow = cfg.outW, oh = cfg.outH;
    Played r;
    Env(L"PUSHMPC_ZLUDA_STUB_HANG_AFTER", hangAfter);
    pmz::WorkerClient c;
    r.ok = Start(c, g, cfg);
    Env(L"PUSHMPC_ZLUDA_STUB_HANG_AFTER", nullptr);
    if (!r.ok) { r.error = c.Error(); return r; }
    const std::vector<uint8_t> grey(size_t(ow) * oh * 4, 0x55);
    auto plain = g.Tex(ow, oh); g.Upload(plain.Get(), grey, ow, oh);
    struct Pic { std::vector<uint8_t> in; ComPtr<ID3D12Resource> src, dst; ComPtr<ID3D12CommandAllocator> a[2]; ComPtr<ID3D12GraphicsCommandList> l[2]; double done = 0; };
    std::vector<Pic> pics(kPictures);
    for (int i = 0; i < kPictures; ++i) {
        Pic& p = pics[i];
        p.in = pmz::MakeInput(w, h); for (size_t k = 0; k < p.in.size(); k += 4) p.in[k] = uint8_t(p.in[k] / 2 + 3 * i);
        p.src = g.Tex(w, h); p.dst = g.Tex(ow, oh); g.Upload(p.src.Get(), p.in, w, h);
        for (int k = 0; k < 2; ++k) { g.dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&p.a[k])); g.dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, p.a[k].Get(), nullptr, IID_PPV_ARGS(&p.l[k])); }
    }
    ComPtr<ID3D12Fence> shown; g.dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&shown));
    std::thread watch([&] { HANDLE e = CreateEventW(nullptr, FALSE, FALSE, nullptr); for (int i = 0; i < kPictures; ++i) { shown->SetEventOnCompletion(i + 1, e); WaitForSingleObject(e, 60000); pics[i].done = pm::MonoMs(); } CloseHandle(e); });
    auto exec = [&](ID3D12GraphicsCommandList* l) { l->Close(); ID3D12CommandList* x[] = { l }; g.q->ExecuteCommandLists(1, x); };
    auto copyPlain = [&](ID3D12GraphicsCommandList* l, ID3D12Resource* dst) { l->CopyResource(dst, plain.Get()); };
    const double t0 = pm::MonoMs();
    for (int i = 0; i < kPictures; ++i) {
        Pic& p = pics[i]; const double at = t0 + i * kEveryMs;
        while (pm::MonoMs() < at) Sleep(1);
        auto bar = [&](int k, ID3D12Resource* t, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) { D3D12_RESOURCE_BARRIER x{}; x.Transition = { t, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b }; p.l[k]->ResourceBarrier(1, &x); };
        bar(0, p.src.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        const bool in = c.CopyIn(p.l[0].Get(), p.src.Get()); exec(p.l[0].Get());
        bar(1, p.dst.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        if (in && c.Run(g.q.Get(), at + kLeadMs, kJudgedBy)) {
            uint64_t word = 0; ID3D12Resource* words = c.Missed(word);
            p.l[1]->SetPredication(words, word, D3D12_PREDICATION_OP_NOT_EQUAL_ZERO); c.CopyOut(p.l[1].Get(), p.dst.Get());
            p.l[1]->SetPredication(words, word, D3D12_PREDICATION_OP_EQUAL_ZERO); copyPlain(p.l[1].Get(), p.dst.Get());
            p.l[1]->SetPredication(nullptr, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
        } else copyPlain(p.l[1].Get(), p.dst.Get());
        bar(1, p.dst.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
        exec(p.l[1].Get()); g.q->Signal(shown.Get(), i + 1);
        if (i + 1 == kPictures) { r.lost = c.Lost(); r.error = c.Error(); }
    }
    watch.join(); g.Flush();
    double last = 0;
    for (int i = 0; i < kPictures; ++i) {
        const double at = (std::max)({ t0 + i * kEveryMs + kLeadMs, pics[i].done, last });
        if (i) r.gapMs = (std::max)(r.gapMs, at - last);
        last = at;
        const auto out = g.Read(pics[i].dst.Get(), ow, oh);
        r.shown += out == grey ? 'p' : out == pmz::Bicubic(pics[i].in, w, h, ow, oh) ? 'w' : '?';
    }
    c.Close();
    return r;
}
LOGIC_MODULE(hang_in_playback)
{
    const std::wstring stub = Program("stub");
    if (stub.empty()) { logic_test::Skip(lt_counts_, "no --stub <zluda_vsr_stub_worker.exe>"); return; }
    Warp g;
    if (!g.Init()) { CHECK_MSG(false, "WARP device"); return; }
    const auto tmp = std::filesystem::temp_directory_path() / std::format("pushmpc-zluda-hang-{}", GetCurrentProcessId());
    std::error_code ec; std::filesystem::create_directories(tmp, ec);
    pmz::WorkerClient::Config cfg;
    cfg.worker = stub; cfg.zluda = tmp.wstring(); cfg.vsr = (tmp / "nvngx_vsr.dll").wstring(); cfg.cache = tmp.wstring();
    cfg.inW = 128; cfg.inH = 96; cfg.outW = 256; cfg.outH = 192; cfg.initTimeoutMs = 30000; cfg.frameTimeoutMs = 10000;
    const Played well = Play(g, cfg, nullptr);
    CHECK_MSG(well.ok && well.shown == std::string(40, 'w') && !well.lost, "a worker that answers: every picture is its own (%s), the longest gap %.0f ms %s%s", well.shown.c_str(), well.gapMs, well.error.c_str(), Told().c_str());
    const Played hung = Play(g, cfg, L"20");
    const size_t w = hung.shown.find_first_not_of('w');
    CHECK_MSG(hung.ok && w != std::string::npos && w > 10 && hung.shown.find_first_not_of('p', w) == std::string::npos, "a worker that hangs: the plain picture from there on, none old or half (%s)%s", hung.shown.c_str(), Told().c_str());
    CHECK_MSG(hung.ok && !hung.lost && hung.gapMs < cfg.frameTimeoutMs / 2, "and no picture waits for it: the longest gap between two pictures %.0f ms, its loss comes after %u ms [lost %d] %s%s", hung.gapMs, unsigned(cfg.frameTimeoutMs), hung.lost, hung.error.c_str(), Told().c_str());
    std::filesystem::remove_all(tmp, ec);
}

// the real worker never touches a GPU that is not AMD: on WARP it refuses before loading anything
LOGIC_MODULE(real_refusal)
{
    const std::wstring real = Program("real");
    if (real.empty()) { logic_test::Skip(lt_counts_, "no --real <pushcore_zluda_vsr_worker.exe>"); return; }
    auto run = [&](const std::wstring& args, std::string& out) {
        SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE }; HANDLE r = nullptr, w = nullptr; CreatePipe(&r, &w, &sa, 0); SetHandleInformation(r, HANDLE_FLAG_INHERIT, 0);
        std::wstring cmd = L"\"" + real + L"\" " + args;
        STARTUPINFOW si{ sizeof(si) }; si.dwFlags = STARTF_USESTDHANDLES; si.hStdOutput = w; si.hStdError = w;
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(real.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) { CloseHandle(r); CloseHandle(w); return -1; }
        CloseHandle(w);
        char buf[4096]; DWORD n = 0; while (ReadFile(r, buf, sizeof(buf), &n, nullptr) && n) out.append(buf, n);
        WaitForSingleObject(pi.hProcess, 60000); DWORD code = 0; GetExitCodeProcess(pi.hProcess, &code); CloseHandle(pi.hThread); CloseHandle(pi.hProcess); CloseHandle(r);
        return int(code);
    };
    std::string out;
    int code = run(L"--self-test --warp 1 --zluda C:\\none --vsr C:\\none\\nvngx_vsr.dll --cache C:\\none", out);
    CHECK_MSG(code == 1 && out.find("RESULT pass=0") != std::string::npos && out.find("software adapter") != std::string::npos, "on WARP: refused (a software adapter), nothing loaded");
    out.clear();
    code = run(L"--self-test --warp 1", out);
    CHECK_MSG(code == 2 && out.find("usage") != std::string::npos, "without its paths: usage");
    out.clear();
    code = run(L"1 2 3", out);
    CHECK_MSG(code == 2, "a wrong command line: usage");
}

} // namespace
