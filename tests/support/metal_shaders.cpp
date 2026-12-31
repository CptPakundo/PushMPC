// metal_shaders.cpp <out folder> <header with SPIR-V words>...: each shader to Metal's language with SPIRV-Cross, the bindings set as MoltenVK's MVKPipelineLayout::populateShaderConversionConfig sets them
// (scripts/metal-shaders.sh builds and calls it). Three ways: Metal argument buffers on (MoltenVK's default), the same with every storage buffer bound at an offset that changes, and off
#include "spirv_msl.hpp"
#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>
#include <regex>
using namespace SPIRV_CROSS_NAMESPACE;

namespace {
struct Way { const char* name; bool set, moving; };
constexpr Way kWays[] = { { "set", true, false }, { "set-offsets", true, true }, { "single", false, false } };
constexpr uint32_t kSizes = 29, kOffsets = 30;   // MoltenVK's own buffers lie at the end of the 31 a stage has

std::string ToMetal(const std::vector<uint32_t>& words, const Way& way)
{
    CompilerMSL m(words); CompilerMSL::Options o; o.set_msl_version(3, 1); o.texture_buffer_native = true; o.buffer_size_buffer_index = kSizes; o.dynamic_offsets_buffer_index = kOffsets;
    o.argument_buffers = o.pad_argument_buffer_resources = way.set; o.argument_buffers_tier = CompilerMSL::Options::ArgumentBuffersTier::Tier2; m.set_msl_options(o);
    // what a pipeline layout has at a binding: one descriptor, however many variables of the shader lie there
    struct Kind { SPIRType::BaseType type; uint32_t tex, buf, smp; bool storage; };
    std::map<std::pair<uint32_t, uint32_t>, Kind> at; const ShaderResources r = m.get_shader_resources();
    const auto lay = [&](const SmallVector<Resource>& all, Kind k) { for (const Resource& x : all) at[{ m.get_decoration(x.id, spv::DecorationDescriptorSet), m.get_decoration(x.id, spv::DecorationBinding) }] = k; };
    lay(r.uniform_buffers, { SPIRType::Void, 0, 1, 0, false }); lay(r.storage_buffers, { SPIRType::Void, 0, 1, 0, true }); lay(r.sampled_images, { SPIRType::SampledImage, 1, 0, 1, false });
    lay(r.separate_images, { SPIRType::Image, 1, 0, 0, false }); lay(r.storage_images, { SPIRType::Image, 1, 0, 0, false }); lay(r.separate_samplers, { SPIRType::Sampler, 0, 0, 1, false });
    MSLResourceBinding b; b.stage = spv::ExecutionModelGLCompute; b.count = 1;
    uint32_t tex = 0, buf = way.set ? 1 : 0, smp = 0, in = 0, moving = 0;   // with argument buffers one count for all that is in the set
    if (!r.push_constant_buffers.empty()) { b.basetype = SPIRType::Void; b.desc_set = kPushConstDescSet; b.binding = kPushConstBinding; b.msl_buffer = buf++; m.add_msl_resource_binding(b); }
    for (const auto& [place, k] : at) {
        b.basetype = k.type; b.desc_set = place.first; b.binding = place.second;
        b.msl_texture = way.set ? in : tex; b.msl_buffer = way.set ? in + k.tex : buf; b.msl_sampler = way.set ? in + k.tex : smp;
        in += k.tex + k.buf + k.smp; tex += k.tex; buf += k.buf; smp += k.smp; m.add_msl_resource_binding(b);
        if (way.moving && k.storage) m.add_dynamic_buffer(place.first, place.second, moving++);
    }
    return m.compile();
}

// places that two arguments of the kernel or two members of a set's struct have in common
std::string Shared(const std::string& metal)
{
    static const std::regex place(R"(\[\[(buffer|texture|sampler|id)\(\d+\)\]\])"); std::map<std::string, int> n; std::string s;
    for (std::sregex_iterator i(metal.begin(), metal.end(), place), end; i != end; ++i) if (++n[i->str()] == 2) s += " " + i->str();
    return s;
}
} // namespace

int main(int argc, char** argv)
{
    const std::string open = "uint32_t kSpv", words0 = "[] = {"; int bad = 0, n = 0;
    for (int a = 2; a < argc; ++a) {
        std::ifstream f(argv[a]); const std::string text((std::istreambuf_iterator<char>(f)), {}); std::string file = argv[a]; file = file.substr(file.find_last_of('/') + 1); file.resize(file.size() - 2);
        for (size_t i = text.find(open); i != std::string::npos; i = text.find(open, i + 1)) {
            const size_t from = text.find(words0, i), to = text.find('}', from); if (to == std::string::npos) break;
            const std::string own = text.substr(i + open.size(), from - i - open.size()), name = own.empty() ? file : own.substr(1); std::vector<uint32_t> words; ++n;
            for (size_t w = text.find("0x", from); w < to; w = text.find("0x", w + 1)) words.push_back(uint32_t(std::stoul(text.substr(w, 10), nullptr, 16)));
            for (const Way& way : kWays) {
                std::string wrong;
                try { const std::string metal = ToMetal(words, way); std::ofstream(std::string(argv[1]) + "/" + name + "." + way.name + ".metal") << metal; if (const std::string s = Shared(metal); !s.empty()) wrong = "two resources in" + s; }
                catch (const std::exception& e) { wrong = e.what(); }
                if (!wrong.empty()) { ++bad; std::printf("BAD %s (%s): %s\n", name.c_str(), way.name, wrong.c_str()); }
            }
        }
    }
    std::printf("metal-shaders: %d shaders, %d of %d conversions bad\n", n, bad, n * int(std::size(kWays)));
    return bad || !n;
}
