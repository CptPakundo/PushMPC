// Module "areas": logic/picture/areas.h: the words tied to the settings table, what the list text means and what is refused, the edge of a
// box as the engine's shader draws it, hard where the box ends with the picture, the cells a box touches. The sizes of logic/auto/sizes.h for the two optional ways to enlarge stand beside it.
#include "logic_test.h"
#include <cmath>
#include "../../logic/auto/sizes.h"
#include "../../logic/picture/areas.h"
#include "../../logic/settings/settings_table.h"

LOGIC_MODULE(areas) {
    using namespace pm::areas;
    const pm::settings::Desc& d = pm::settings::kTable[pm::settings::kRow_areas];
    for (int c = TopLeft; c < Mine; ++c) CHECK(std::string_view(d.words[c].word) == kCorners[c - 1] && int(d.words[c].v) == c && Of(c, "")[0] == Corner(c) && Corner(c).Valid());
    CHECK(int(d.words[Mine].v) == Mine && d.nWords > Mine && !Any(Of(Off, "TopLeft")) && Corner(BottomRight) == (Area{ 800, 850, 1000, 1000 }));
    const struct { const char* text; int boxes; Area last; } rows[] = {   // boxes -1: refused whole
        { "", 0, {} }, { "topleft", 1, { 0, 0, 200, 150 } }, { "0,0,100,100", 1, { 0, 0, 1000, 1000 } }, { "12.5,0.1,10,20.9;BottomLeft;1,1,1,1;80,90,20,10", 4, { 800, 900, 1000, 1000 } },
        { "60,0,40.1,10", -1, {} }, { "0,95,10,6", -1, {} }, { "0,0,0,10", -1, {} }, { "0,0,10", -1, {} }, { "0,0,10,10,", -1, {} }, { "0,0,10.25,10", -1, {} }, { "0,0,10.,10", -1, {} }, { "-1,0,10,10", -1, {} },
        { "a logo", -1, {} }, { ";TopLeft", -1, {} }, { "TopLeft;TopLeft;TopLeft;TopLeft;TopLeft", -1, {} } };
    for (const auto& r : rows) {
        const auto l = Read(r.text); int n = 0; if (l) for (const Area& a : *l) n += a.Valid();
        CHECK_MSG((l ? n : -1) == r.boxes && (r.boxes < 1 || (*l)[size_t(r.boxes) - 1] == r.last), "PO-A areas text: \"%s\" gives %d", r.text, l ? n : -1);
    }
    // a box written as text reads as the same box
    for (const Area& a : { Corner(TopLeft), Corner(BottomRight), Area{ 1, 205, 400, 606 }, Area{ 0, 0, 1000, 1000 } }) { const auto l = Read(Text(a)); CHECK_MSG(l && (*l)[0] == a, "areas text: %s", Text(a).c_str()); }
    // what the engine's own shader (ProtectionRegionWeight of NrProtection.hlsli, run on the software adapter) gave for these pixels; ours differs where
    // the box ends with the picture: no soft edge there, else a corner box would leave the outermost pixels half filled
    const Area logo{ 100, 205, 400, 605 }, corner = Corner(BottomRight);
    const struct { float x, y; uint32_t w, h; Area a; float want; } px[] = {
        { 191.5f, 437.5f, 1920, 1080, logo, 0 }, { 192.5f, 437.5f, 1920, 1080, logo, 0.156250f }, { 193.5f, 437.5f, 1920, 1080, logo, 0.843750f }, { 195.5f, 437.5f, 1920, 1080, logo, 1 }, { 195.5f, 222.5f, 1920, 1080, logo, 0.574755f },
        { 767.5f, 437.5f, 1920, 1080, logo, 0.156250f }, { 385.5f, 874.5f, 3840, 2160, logo, 0.316406f }, { 387.5f, 874.5f, 3840, 2160, logo, 0.957031f }, { 387.5f, 443.5f, 3840, 2160, logo, 0.081159f },
        { 3839.5f, 1998.5f, 3840, 2160, corner, 1 }, { 3839.5f, 2159.5f, 3840, 2160, corner, 1 }, { 3072.5f, 2159.5f, 3840, 2160, corner, 0.042969f }, { 3075.5f, 1837.5f, 3840, 2160, corner, 0.316406f }, { 128.5f, 216.5f, 1280, 534, logo, 0.508427f }, { 1027.5f, 454.5f, 1280, 534, corner, 0.657645f } };
    for (const auto& p : px) {
        const float f = Feather(p.h), w = Weight(p.x, p.y, p.w, p.h, f, p.a);
        CHECK_MSG(std::fabs(w - p.want) < 0.001f && Weight(p.x, p.y, p.w, p.h, f, List{ p.a, {}, p.a }) == w, "PO-A areas weight: %g,%g of %ux%u gives %.6f, the engine %.6f", p.x, p.y, p.w, p.h, w, p.want);
    }
    CHECK(Weight(960, 540, 1920, 1080, 2, List{}) == 0 && Feather(1080) == 2 && Feather(2160) == 4 && Feather(100000) == 64);
    // a mask gives back the cells a box touches and those around it, nothing else
    uint8_t mask[10 * 8]; int kept = 0;
    const struct { const char* text; uint32_t around; Cells none; } cells[] = { { "20,25,30,25", 0, { 2, 2, 5, 4 } }, { "20,25,30,25", 1, { 1, 1, 6, 5 } }, { "25,30,20,10", 0, { 2, 2, 5, 4 } }, { "BottomRight", 1, { 7, 5, 10, 8 } } };
    for (const auto& r : cells) {
        std::fill(std::begin(mask), std::end(mask), uint8_t(255));
        Clear(mask, 10, 8, r.around, *Read(r.text));
        for (uint32_t y = 0; y < 8; ++y) for (uint32_t x = 0; x < 10; ++x) kept += (mask[y * 10 + x] == 0) != (x >= r.none.x0 && x < r.none.x1 && y >= r.none.y0 && y < r.none.y1);
    }
    CHECK_MSG(kept == 0, "PO-C cells: %d cells wrong", kept);
}

LOGIC_MODULE(sr_sizes) {
    using pm::Extent; using pm::SrWay;
    // source, output (as the engine makes it), the size between, the size above, the way with two steps on, with supersampling on
    const struct { Extent src, out, between, above; SrWay two, over; } rows[] = {
        { { 854, 480 }, { 3840, 2158 }, { 1810, 1018 }, { 7680, 4316 }, SrWay::TwoSteps, SrWay::Above }, { { 854, 480 }, { 2560, 1438 }, { 1478, 830 }, { 5120, 2876 }, SrWay::TwoSteps, SrWay::Above },
        { { 854, 480 }, { 5120, 2878 }, { 2090, 1174 }, { 7680, 4316 }, SrWay::TwoSteps, SrWay::Above }, { { 720, 576 }, { 2700, 2160 }, { 1394, 1114 }, { 5400, 4320 }, SrWay::TwoSteps, SrWay::Above },
        { { 720, 576 }, { 1800, 1440 }, { 1138, 910 }, { 3600, 2880 }, SrWay::TwoSteps, SrWay::Above }, { { 1280, 720 }, { 3840, 2160 }, { 2216, 1246 }, { 7680, 4320 }, SrWay::TwoSteps, SrWay::Above },
        { { 1280, 720 }, { 2560, 1440 }, { 1810, 1018 }, { 5120, 2880 }, SrWay::Once, SrWay::Above }, { { 1920, 1080 }, { 3840, 2160 }, { 2714, 1526 }, { 7680, 4320 }, SrWay::Once, SrWay::Above },
        { { 1920, 1080 }, { 5120, 2880 }, { 3134, 1764 }, { 7680, 4320 }, SrWay::TwoSteps, SrWay::Above }, { { 1920, 1080 }, { 2560, 1440 }, { 2216, 1246 }, { 5120, 2880 }, SrWay::Once, SrWay::Above },
        { { 3840, 2160 }, { 3840, 2160 }, { 3840, 2160 }, { 7680, 4320 }, SrWay::Once, SrWay::Once } };
    const auto is = [](Extent a, Extent b) { return a.w == b.w && a.h == b.h; };
    for (const auto& r : rows) {
        const Extent b = pm::Between(r.src, r.out), a = pm::Above(r.out);
        CHECK_MSG(is(b, r.between), "PO-A sizes between: %ux%u on %ux%u gives %ux%u", r.src.w, r.src.h, r.out.w, r.out.h, b.w, b.h);
        CHECK_MSG(is(a, r.above), "PO-A above: %ux%u gives %ux%u", r.out.w, r.out.h, a.w, a.h);
        CHECK_MSG(pm::SrWayOf(true, false, r.src, r.out) == r.two && pm::SrWayOf(false, true, r.src, r.out) == r.over && pm::SrWayOf(false, false, r.src, r.out) == SrWay::Once
                  && pm::SrWayOf(true, true, r.src, r.out) == (r.two == SrWay::TwoSteps ? r.two : r.over), "PO-A the way: %ux%u on %ux%u", r.src.w, r.src.h, r.out.w, r.out.h);
    }
}
