// logic/picture/out_yuv.h - the one place that says which YUV a picture of pushcore is handed out in: its matrix and range, and the numbers they stand for
// (H.273), and what a film's colours are where the film does not say them. C++17: the CUDA kernels read it too. A player's own pictures stand between ours and are told as the file is, so ours have the file's matrix and range too; only HDR10 made from an
// ordinary video has its own, and is told so. Pure: no OS, no GPU.
#pragma once

namespace pm {

struct YuvColour {
    static constexpr int kLimited = 1, kFull = 2;                // FFmpeg's and the bridge's range
    static constexpr int kBt709 = 1, kBt601 = 6, kBt2020 = 9;    // H.273's matrices
    int matrix = kBt709, range = kLimited;
    friend constexpr bool operator==(const YuvColour& a, const YuvColour& b) { return a.matrix == b.matrix && a.range == b.range; }
};
// the source's own (a range nobody named is limited), or BT.2020 limited where HDR was made of it
constexpr YuvColour HandedOut(int matrix, int range, bool hdrMade)
{
    return hdrMade ? YuvColour{ YuvColour::kBt2020, YuvColour::kLimited } : YuvColour{ matrix, range == YuvColour::kFull ? YuvColour::kFull : YuvColour::kLimited };
}

// What a film says of its colours, in H.273's codes (range: YuvColour's; 0 is not said).
struct FilmColour {
    static constexpr int kUnnamed = 2, kPq = 16, kHlg = 18;
    static constexpr int kPalPrimaries = 5, kNtscPrimaries = 6;   // BT.601's two: 625 and 525 lines
    int matrix = kUnnamed, primaries = kUnnamed, transfer = kUnnamed, range = 0;
    static constexpr bool Named(int code) { return code > 0 && code != kUnnamed; }   // 0 is RGB's: no film here is that
    constexpr bool Hdr() const { return transfer == kPq || transfer == kHlg; }
    constexpr FilmColour Or(const FilmColour& o) const { return { Named(matrix) ? matrix : o.matrix, Named(primaries) ? primaries : o.primaries, Named(transfer) ? transfer : o.transfer, range > 0 ? range : o.range }; }
    friend constexpr bool operator==(const FilmColour& a, const FilmColour& b) { return a.matrix == b.matrix && a.primaries == b.primaries && a.transfer == b.transfer && a.range == b.range; }
};
// What a player takes for a film that names no matrix, as its own source has it: BT.601 up to this size (the part that is shown), BT.709 above it, whatever the
// bits and the transfer. The primaries of such a small film by its lines; BT.709's where no row holds them. A new player is a row here
struct PlayerTakes {
    struct Lines { int from, to, primaries; };
    int width, height;
    bool wideByTransfer;   // BT.2020 where the film says half of it: MPC's by an HDR transfer (its HDR10 pictures leave as BT.2020), the others' primaries by the matrix
    Lines sd[3];
};
constexpr int kAnyWidth = 1 << 30;
constexpr PlayerTakes kMpcTakes = { 1024, 576, true, {} };    // MPC Video Renderer 0.9.1 to 0.11.3, Helper.cpp SpecifyExtendedFormat
constexpr PlayerTakes kMpvTakes = { 1279, 576, false, { { 576, 576, FilmColour::kPalPrimaries }, { 480, 480, FilmColour::kNtscPrimaries }, { 486, 486, FilmColour::kNtscPrimaries } } };   // mpv 0.39 to 0.41, csputils.c mp_csp_guess_colorspace, _primaries
constexpr PlayerTakes kKodiTakes = { 1024, 599, false, { { 0, 599, FilmColour::kPalPrimaries } } };   // Kodi 21.2 and 22, SetColParams of its YUV shaders; DVDVideoCodecFFmpeg.cpp
constexpr PlayerTakes kVlcTakes = { kAnyWidth, 576, false, { { 0, 525, FilmColour::kNtscPrimaries }, { 526, 576, FilmColour::kPalPrimaries } } };   // VLC 3.0.21 to 3.0.24, vlc_es.h video_format_AdjustColorSpace

// the film's colours, whole: what it says itself, and for the rest what the player that shows it takes (w x h: the part that is shown)
constexpr FilmColour Completed(FilmColour film, const PlayerTakes& player, int w, int h)
{
    const bool isSd = w <= player.width && h <= player.height, hdr = player.wideByTransfer && film.Hdr();
    if (!FilmColour::Named(film.matrix)) film.matrix = hdr ? YuvColour::kBt2020 : isSd ? YuvColour::kBt601 : YuvColour::kBt709;
    if (!FilmColour::Named(film.primaries)) {
        film.primaries = (player.wideByTransfer ? hdr : film.matrix == YuvColour::kBt2020) ? YuvColour::kBt2020 : YuvColour::kBt709;
        if (isSd && film.matrix == YuvColour::kBt601) for (const PlayerTakes::Lines& l : player.sd) if (l.primaries && h >= l.from && h <= l.to) film.primaries = l.primaries;
    }
    if (!FilmColour::Named(film.transfer)) film.transfer = YuvColour::kBt709;
    film.range = film.range == YuvColour::kFull ? YuvColour::kFull : YuvColour::kLimited;
    return film;
}
// What to open with where the host has not heard the film's colours yet: 10 bits at UHD size are nearly always BT.2020 with PQ, and a wrong guess opens the engine
// twice. Good until the first picture, which says it: from there Completed
constexpr FilmColour Expected(FilmColour film, const PlayerTakes& player, int w, int h, int bits)
{
    constexpr int kUhdWidth = 3200, kUhdHeight = 1800;
    if (bits > 8 && !FilmColour::Named(film.matrix) && (w >= kUhdWidth || h >= kUhdHeight)) film.matrix = YuvColour::kBt2020;
    if (bits > 8 && !FilmColour::Named(film.transfer) && film.matrix == YuvColour::kBt2020) film.transfer = FilmColour::kPq;
    return Completed(film, player, w, h);
}

struct LumaShare { float r, b; };   // of the luma; green has the rest
constexpr LumaShare LumaShareOf(int matrix)
{
    constexpr LumaShare k709 = { 0.2126f, 0.0722f }, k601 = { 0.299f, 0.114f }, k2020 = { 0.2627f, 0.0593f };
    constexpr int kBt601Pal = 5, kBt2020Cl = 10;
    return matrix == YuvColour::kBt2020 || matrix == kBt2020Cl ? k2020 : matrix == YuvColour::kBt601 || matrix == kBt601Pal ? k601 : k709;
}

// an engine that was opened for a, and the film turns out to be b: does it show it right? Two ordinary transfers, and primaries that are not BT.2020's, are shown alike
constexpr bool ShownAlike(const FilmColour& a, const FilmColour& b)
{
    return LumaShareOf(a.matrix).r == LumaShareOf(b.matrix).r && a.range == b.range && (a.primaries == YuvColour::kBt2020) == (b.primaries == YuvColour::kBt2020) &&
           (a.transfer == b.transfer || (!a.Hdr() && !b.Hdr()));
}

// what the chroma (-0.5 .. 0.5) adds to the luma (0 .. 1): R' = Y + rv V, G' = Y + gu U + gv V, B' = Y + bu U
struct ChromaShare { double rv, gu, gv, bu; };
constexpr ChromaShare ChromaShareOf(int matrix)
{
    const double r = LumaShareOf(matrix).r, b = LumaShareOf(matrix).b, g = 1 - r - b, rv = 2 * (1 - r), bu = 2 * (1 - b);
    return { rv, -bu * b / g, -rv * r / g, bu };
}

// a range's codes at 8 bits or more: black, what white is above it, no colour, the chroma's whole swing, the highest code
struct YuvCodes { float black, luma, mid, chroma, most; };
constexpr YuvCodes CodesOf(int range, int bits)
{
    constexpr YuvCodes kStudio = { 16, 219, 128, 224, 255 };
    const float s = float(1 << (bits - 8)), most = float((1 << bits) - 1);
    return range == YuvColour::kFull ? YuvCodes{ 0, most, kStudio.mid * s, most, most } : YuvCodes{ kStudio.black * s, kStudio.luma * s, kStudio.mid * s, kStudio.chroma * s, most };
}

}  // namespace pm

// Fit(p): the core's picture `src` (sw x sh) at pixel p of the w x h handed out: as it is, or the plain (bilinear) resize where a player keeps its size while
// nothing enlarges any more (PushMPC switched off during a film). HLSL for the two places that write the core's RGB as 4:2:0; their constants name the four
#define PM_FIT_HLSL \
    "float3 Fit(int2 p)\n" \
    "{\n" \
    "    const int2 last = int2(sw, sh) - 1;\n" \
    "    if (sw == w && sh == h) return saturate(src.Load(int3(min(p, last), 0)).rgb);\n" \
    "    const float2 at = clamp((p + 0.5) * float2(sw, sh) / float2(w, h) - 0.5, 0, last);\n" \
    "    const int2 a = int2(at), b = min(a + 1, last);\n" \
    "    const float2 f = at - a;\n" \
    "    return saturate(lerp(lerp(src.Load(int3(a, 0)).rgb, src.Load(int3(b.x, a.y, 0)).rgb, f.x), lerp(src.Load(int3(a.x, b.y, 0)).rgb, src.Load(int3(b, 0)).rgb, f.x), f.y));\n" \
    "}\n"

