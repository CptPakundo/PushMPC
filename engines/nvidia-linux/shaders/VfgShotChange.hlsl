// SPDX-License-Identifier: GPL-3.0-only
// Shot-change test for one frame-generation input pair. It replaces the VFG
// SDK's AutomaticShotChangeDetection, which synchronised the CPU with every Run
// and was evaluated again for every subframe of the same pair.
//
// The fixed step has the measures and thresholds of core::SceneCadenceAnalyzer on the CPU path:
// 64x36 luma samples, 256-bin histogram distance (L1 / 2) and normalised SAD;
// a flash (large SAD, near-identical histogram) is not a cut. The samples come
// from the encoded A/B buffers the generator itself reads, so every source kind
// (capture, software and hardware decode, streaming) is covered without a CPU
// readback.
//
// PushMPC (local addition, not upstream). The same shader serves VFG (VfgBackend's own input buffers) and every other
// backend (PushMpcCutGuard: DLSS-G, PushFlow, FSR FG, AMD FRC). A pair is a cut by the fixed step, or by one of two rules:
//  - Bars, every frame: the letterbox / pillarbox bars of each real frame from per-column and per-row maxima; a symmetric
//    change of at least barChangeBins bins between A and B, where the band is black in one frame and clearly picture
//    (>= barPicture) in the other, is a cut (bars appearing or going are never interpolated: IMAX / non-IMAX switches, a
//    windowed insert taking the frame). The other measures are taken inside the picture only: that area follows the bars
//    with hysteresis, a new geometry is taken after barPersist frames, at once after such a cut.
//  - The scene score: what the two pictures share, in five measures. How little of one maps onto the other by the best zoom
//    and shift, the distances of their colours, their 16 steps of light and their edge directions, and their likeness, the
//    share of blocks with a drawing in both that match up to their own light. Each counts by itself and by how far it
//    leaves what the last pairs of the shot had: at a cut likeness falls from high to nearly nothing, in lasting fast
//    motion it is low and stays there. With them go the 256-step histogram distance, the mean-removed difference against
//    the shot's running level and the best local matches. One logistic fit weighs them (kScoreW).
// Neither cuts a pair that is held (animation on twos) or a flash.
//  - The same shot in another light (the user's decision 2026-12-03 "interpolate onsets too", used while Flash protection is
//    not On): the jump into a flash, lightning or a muzzle flash moves the histogram, though the drawing is the same. Such
//    a pair is NOT a cut when the picture mean steps by >= kSameShotStep and its likeness is >= kSameShotShare. A bar
//    change is always a cut. Such a pair updates nothing the guard remembers of normal pairs; the trace marks it 'E'.
//    Where the film was read ahead of the player (ahead), kSameShotRead is enough, and a pair which that reading is sure
//    of is a cut all the same. Its word comes last: what the guard remembers follows its own rules, as if there were none.
// State lives in the result buffer, so nothing is read back. Layout (bytes):
//   0 / 8      64-bit cut flag per parity (predication)
//   16 / 32    last SAD, histogram, compare per parity (upstream diagnostics)
//   48         cut count            52  pair count
//   64         the running level of the mean-removed difference, initialised
//   80         bars: geometry in use (l | r << 8 | t << 16 | b << 24, bins), valid, candidate, its count
//   96         the previous real frame's bar geometry, valid
//   128        its per-column maximum luma (128 uint)   640  per-row maximum (72 uint)
//   928        trace record of the last pair (28 x 32-bit, see the end of main)
//   1152       memory: kMemory entries of 32 bytes (the five measures), then count, head, 2 words with a bit per entry for
//              cuts (see "remembers" in main); buffer 1360 bytes
//
// flags[parity] (64-bit, offset parity*8) = 1 when the pair crosses a cut; the
// subframe copies of that pair are predicated on it and show the pair's first
// real frame A held (PushMPC; upstream shows the current input B).

cbuffer Constants : register(b0)
{
    uint width;
    uint height;
    uint pitch;      // bytes per row of both buffers
    uint tenBit;     // 1: R10G10B10A2, 0: R8G8B8A8
    uint parity;
    uint compare;    // 0 when the pair has no valid A (reset): never a cut
    float cutSad;    // SceneCadenceAnalyzer::Config::sceneCutSadThreshold
    float cutHistogram;
    float replacementSad;
    float replacementHistogram;
    float flashSad;
    float flashHistogram;
    // PushMPC: the running level of the mean-removed difference
    float baselineAttack;     // EMA weight when the pair differs more than the level
    float baselineRelease;    // EMA weight when it differs less
    float holdSad;            // SAD and mean-removed SAD below this: a held frame (no update)
    // PushMPC active area
    float barLuma;            // a bar bin's maximum luma (0..1) is at most this
    uint barTaps;             // a bar bin has at most this many of its 32 taps brighter than barLuma (a watermark in a bar)
    uint features;            // bit 0 bars, bit 1 a bar change is a cut, bit 2 the scene score, bit 3 the same shot in another light
    float areaX0;             // fixed active area (fractions); areaX1 <= areaX0 = detect
    float areaY0;
    float areaX1;
    float areaY1;
    // PushMPC bar geometry
    float barChangeBins;      // a bar edge moving by at least this many bins (of 72 rows / 128 columns)
    float barPicture;         // ... where the band is at least this bright (0..1) in the frame showing picture
    uint barPersist;          // frames a new bar geometry must last before the measures follow it
    float scoreThreshold;     // the scene score above this: a cut
    uint ahead;               // what reading the film ahead says of this pair: 0 nothing, 1 read and not surely a cut, 2 surely a cut
};

ByteAddressBuffer previousFrame : register(t0);
ByteAddressBuffer currentFrame : register(t1);
RWByteAddressBuffer flags : register(u0);

static const uint kColumns = 64;
static const uint kRows = 36;
static const uint kSamples = kColumns * kRows;    // 9 per thread
static const uint kPerThread = kSamples / 256;
static const float kInitialBaseline = 0.02;       // a quiet shot (typical pair mean-removed SAD 0.01-0.03)
static const uint kStateOffset = 64;
static const uint kBarsOffset = 80;
static const uint kLastBarsOffset = 96;
static const uint kColMaxOffset = 128;
static const uint kRowMaxOffset = 640;
static const uint kTraceOffset = 928;
static const uint kMemoryOffset = 1152;
static const uint kMemory = 6;                    // pairs that moved
static const uint kMemoryStride = 32;
static const uint kMemoryCount = kMemoryOffset + kMemory * kMemoryStride;   // count, head
static const uint kMemoryCuts = kMemoryCount + 8;   // bit per entry: a cut its shot has moved on from; the next word: a cut with nothing after it yet
// The score's weights: the five measures (zoom residual, colours, 16 steps of light, edges, likeness), how far each leaves the
// remembered pairs (likeness: how far it falls), the 256-step histogram, the difference against the running level, the local
// match, a pair without a likeness; then the bias. Logistic fit on 41 stretches of film (202 min, live and drawn; CUT-4) with 3809 cuts: 1677 judged
// by eye, the others held by the rules before and not looked at one by one (of 200 of them 197 are cuts). The mark of a pair without a likeness
// stands 1.5 above the fit: 4 cuts into or out of black more, and 4 pairs that are none
static const uint kMeasures = 5, kInputs = 14;
static const float kScoreW[kInputs + 1] = { 3.0734, 1.5953, -1.1309, 2.3216, -13.6269, 1.0792, 2.3262, 2.1120, 2.1663, 5.0742, 3.7217, 1.5844, 2.1242, -1.1533, -8.0999 };
// The likeness a shot is taken to have before any of its pairs is remembered (the first pair after a seek, the source repair's single pairs). Ordinary pairs have 0.88,
// but with that every pair of lasting fast motion is a cut there; at 0.2 the same 41 stretches, each pair by itself, give 167 false cuts (the rules before: 137) and 418 cuts more
static const float kFirstLikeness = 0.2;
// Below this mean-removed difference the score cuts nothing: the last step of a fade into black takes every colour and step of light with it and scores as a cut. Of 3590 held cuts one lies under it
static const float kScoreStep = 0.01;
static const uint kLowW = 96, kLowH = 54, kLowTexels = kLowW * kLowH;   // block matching image (box-filtered)
static const uint kBlockW = 8, kBlockH = 6, kBlocksX = 12, kBlocksY = 9, kBlocks = kBlocksX * kBlocksY;
static const uint kProfX = 128;                   // column bins of the bar search
static const uint kProfY = 72;                    // row bins
static const uint kProfTaps = 32;                 // samples per bin

groupshared uint histogramPrevious[256];
groupshared uint histogramCurrent[256];
groupshared uint sadSum;
groupshared uint histogramL1;
groupshared uint histogram16L1;
groupshared uint sumPrevious;
groupshared uint sumCurrent;
groupshared uint centredSadSum;   // sum of |(b - a) - (meanB - meanA)| in 1/16 code values
groupshared uint colMaxB[kProfX];
groupshared uint rowMaxB[kProfY];
groupshared uint rect[4];         // active area x0, x1, y0, y1 (pixels, exclusive end)
groupshared uint lowA[kLowTexels / 2];   // two 16-bit texels per uint (sums of 4 luma samples)
groupshared uint lowB[kLowTexels / 2];
// chroma histograms (8 x 8 bins of B-Y / R-Y) of the 64x36 grid, orientation histograms
// (2 x 2 quadrants x 8 orientations, log luma, magnitude weighted) of the 96x54 image, the zoom-aware fit
groupshared uint chromaA[64];
groupshared uint chromaB[64];
groupshared uint chromaL1;
groupshared uint edgeHA[32];
groupshared uint edgeHB[32];
groupshared uint zoomCoarse;
groupshared uint zoomFine;
groupshared uint zoomSum;
groupshared uint zoomN;
groupshared uint zoomZeroSum;
groupshared uint zoomDevSum;
groupshared uint zoomDevSumA;
// local match: per block of B the best match in A around the zoom fit's prediction or in place (+-4 / +-3 texels),
// over the block's own mean deviation; a cut leaves no textured block matching, motion and effects leave some
groupshared uint lmMin[kBlocks];
groupshared uint lmDev[kBlocks];
// likeness: per block the best normalised cross-correlation ((ncc + 1) x 32767) and the in-place
// deviations of A | B << 16 (codes x 16)
static const uint kGmX = 7, kGmY = 5, kGmCandidates = kGmX * kGmY;   // in place and +-3 / +-2 texels
static const float kGmNcc = 0.8;          // a block matches at this correlation
static const float kGmDev = 3.0;          // a textured block: deviation (codes) >= this in A or B ...
static const float kGmDevMin = 1.0;       // ... and >= this in both (a block black in one frame proves nothing)
static const uint kGmMinTex = 8;          // fewer textured blocks: the pair has no likeness
static const float kSameShotStep = 0.03;  // the picture-mean step (0..1, ~8 codes) of a brightness step
static const float kSameShotShare = 0.40; // likeness at or above this: the same shot
static const float kSameShotRead = 0.30;  // the same where the film was read ahead: the cuts among them are named then
static const float kWordShare = 2.0;      // the word counts below this likeness: everywhere
groupshared uint gmBest[kBlocks];
groupshared uint gmDev[kBlocks];

static const uint kZs = 11, kZx = 13, kZy = 9, kZoomCoarse = kZs * kZx * kZy;    // scales 1/1.8..1.8, shifts +-24 / +-16 texels
static const uint kLmX = 5, kLmY = 5, kLmCandidates = kLmX * kLmY + 9;   // around the zoom fit (+-2), in place (+-1)
static const uint kZoomFine = 125;                                                 // 5 scales x 5 x 5 shifts around the best
static const float kZoomStep = 4.0;                                                // texels between coarse shifts

// Integer luma weights of the CPU sampler (packedIngressLuma): 8-bit
// (54R+183G+19B+128)>>8, 10-bit min(255,(54R+183G+19B+512)>>10).
uint lumaAt(ByteAddressBuffer frame, uint x, uint y)
{
    const uint word = frame.Load(y * pitch + x * 4);
    if (tenBit != 0) {
        const uint r = word & 1023u, g = (word >> 10) & 1023u, b = (word >> 20) & 1023u;
        return min(255u, (54u * r + 183u * g + 19u * b + 512u) >> 10);
    }
    const uint r = word & 255u, g = (word >> 8) & 255u, b = (word >> 16) & 255u;
    return (54u * r + 183u * g + 19u * b + 128u) >> 8;
}
uint lowAt(uint which, uint t) { const uint w = which == 0 ? lowA[t >> 1] : lowB[t >> 1]; return (w >> ((t & 1u) * 16u)) & 0xFFFFu; }
uint packGeom(uint4 g) { return g.x | (g.y << 8) | (g.z << 16) | (g.w << 24); }
uint4 unpackGeom(uint p) { return uint4(p & 255u, (p >> 8) & 255u, (p >> 16) & 255u, p >> 24); }
bool nearGeom(uint4 a, uint4 b) { return all(uint4(abs(int4(a) - int4(b))) <= uint4(1, 1, 1, 1)); }
uint zoomKey(float err, uint candidate) { return (min(uint(saturate(err) * 524287.0), 524287u) << 12) | candidate; }
// B-Y / R-Y of one pixel in 8 x 8 bins of 24 code values (+-96)
uint chromaBin(ByteAddressBuffer frame, uint x, uint y)
{
    const uint word = frame.Load(y * pitch + x * 4);
    int r, g, b;
    if (tenBit != 0) { r = int(word & 1023u) >> 2; g = int((word >> 10) & 1023u) >> 2; b = int((word >> 20) & 1023u) >> 2; }
    else { r = int(word & 255u); g = int((word >> 8) & 255u); b = int((word >> 16) & 255u); }
    const int yy = (54 * r + 183 * g + 19 * b + 128) >> 8;
    return uint(clamp((b - yy + 96) / 24, 0, 7) * 8 + clamp((r - yy + 96) / 24, 0, 7));
}
float lowLog(uint which, uint t) { return log2(float(lowAt(which, t)) + 16.0); }
// A's 96x54 image at a fractional texel (bilinear)
float lowA2(float x, float y)
{
    const uint x0 = min(uint(x), kLowW - 2), y0 = min(uint(y), kLowH - 2);
    const float fx = x - float(x0), fy = y - float(y0);
    const uint t0 = y0 * kLowW + x0;
    return lerp(lerp(float(lowAt(0, t0)), float(lowAt(0, t0 + 1)), fx), lerp(float(lowAt(0, t0 + kLowW)), float(lowAt(0, t0 + kLowW + 1)), fx), fy);
}
float zoomScaleAt(float i) { return exp2((i - 0.5 * float(kZs - 1)) * (log2(1.8) / (0.5 * float(kZs - 1)))); }   // 1/1.8 .. 1.8, 1 exact
// mean-removed difference of B against A mapped by scale s about the image centre and shift (tx, ty), on every
// step-th texel; at least 55 % of the points must land inside A (else 1e9). Texel units (sums of 4 samples).
float zoomError(float s, float tx, float ty, uint step, uint offset, float shift4)
{
    const float cx = 0.5 * float(kLowW - 1), cy = 0.5 * float(kLowH - 1);
    float sum = 0.0; uint n = 0, total = 0;
    for (uint y = offset; y < kLowH; y += step)
        for (uint x = offset; x < kLowW; x += step) {
            ++total;
            const float xa = cx + s * (float(x) - cx) + tx, ya = cy + s * (float(y) - cy) + ty;
            if (xa < 0.0 || ya < 0.0 || xa > float(kLowW - 1) || ya > float(kLowH - 1)) continue;
            sum += abs(float(lowAt(1, y * kLowW + x)) - lowA2(xa, ya) - shift4);
            ++n;
        }
    return n * 20 >= total * 11 ? sum / float(n) : 1e9;
}

[numthreads(256, 1, 1)]
void main(uint index : SV_GroupIndex)
{
    histogramPrevious[index] = 0;
    histogramCurrent[index] = 0;
    if (index < kProfX) colMaxB[index] = 0;
    if (index < kProfY) rowMaxB[index] = 0;
    if (index < 64) { chromaA[index] = 0; chromaB[index] = 0; }
    if (index < 32) { edgeHA[index] = 0; edgeHB[index] = 0; }
    if (index < kBlocks) { gmBest[index] = 0; gmDev[index] = 0; lmMin[index] = 0xFFFFFFFFu; lmDev[index] = 0; }
    const bool barsOn = (features & 1u) != 0, barCutOn = (features & 2u) != 0, scoreOn = (features & 4u) != 0 && compare != 0, sameShotOn = (features & 8u) != 0;
    const bool likeOn = scoreOn || (sameShotOn && compare != 0);
    if (index == 0) {
        sadSum = 0; histogramL1 = 0; histogram16L1 = 0; sumPrevious = 0; sumCurrent = 0; centredSadSum = 0;
        chromaL1 = 0; zoomCoarse = 0xFFFFFFFFu; zoomFine = 0xFFFFFFFFu; zoomSum = 0; zoomN = 0; zoomZeroSum = 0; zoomDevSum = 0; zoomDevSumA = 0;
        // the active area: fixed by the caller, or the bar geometry in use (the whole frame until bars are found)
        uint x0 = 0, x1 = width, y0 = 0, y1 = height;
        if (areaX1 > areaX0 && areaY1 > areaY0) {
            x0 = uint(saturate(areaX0) * width); x1 = max(x0 + 64, uint(saturate(areaX1) * width));
            y0 = uint(saturate(areaY0) * height); y1 = max(y0 + 36, uint(saturate(areaY1) * height));
        } else if (barsOn && flags.Load(kBarsOffset + 4) != 0) {
            // a bin partly in the picture counts as bar: keep a bin's margin inside the picture
            const uint4 g = unpackGeom(flags.Load(kBarsOffset));
            const uint4 r = uint4(((g.x + (g.x ? 1u : 0u)) * width) / kProfX, width - ((g.y + (g.y ? 1u : 0u)) * width) / kProfX,
                                  ((g.z + (g.z ? 1u : 0u)) * height) / kProfY, height - ((g.w + (g.w ? 1u : 0u)) * height) / kProfY);
            if (r.y > r.x + width / 4 && r.w > r.z + height / 4) { x0 = r.x; x1 = r.y; y0 = r.z; y1 = r.w; }
        }
        rect[0] = x0; rect[1] = min(x1, width); rect[2] = y0; rect[3] = min(y1, height);
    }
    GroupMemoryBarrierWithGroupSync();
    const uint rx0 = rect[0], rw = rect[1] - rect[0], ry0 = rect[2], rh = rect[3] - rect[2];

    // --- pass 1: the 64x36 grid (histograms, sums) and the bar maxima
    uint a[kPerThread], b[kPerThread];
    uint count = 0;
    if (compare != 0) {
        for (uint i = index; i < kSamples; i += 256) {
            const uint x = rx0 + (((i % kColumns) * 2u + 1u) * rw) / (2u * kColumns);
            const uint y = ry0 + (((i / kColumns) * 2u + 1u) * rh) / (2u * kRows);
            const uint pa = lumaAt(previousFrame, x, y);
            const uint pb = lumaAt(currentFrame, x, y);
            a[count] = pa;
            b[count] = pb;
            InterlockedAdd(histogramPrevious[pa], 1);
            InterlockedAdd(histogramCurrent[pb], 1);
            InterlockedAdd(sadSum, pa > pb ? pa - pb : pb - pa);
            InterlockedAdd(sumPrevious, pa);
            InterlockedAdd(sumCurrent, pb);
            if (scoreOn) { InterlockedAdd(chromaA[chromaBin(previousFrame, x, y)], 1); InterlockedAdd(chromaB[chromaBin(currentFrame, x, y)], 1); }
            ++count;
        }
    }
    // the bar maxima of B over the whole frame (every frame)
    const bool findBars = barsOn && !(areaX1 > areaX0);
    // the block-matching image of both frames inside the active area (each texel = 4 samples of its cell)
    if (likeOn) {
        for (uint k = index; k < kLowTexels / 2; k += 256) {
            uint pa = 0, pb = 0;
            [unroll] for (uint h = 0; h < 2; ++h) {
                const uint tx = (2u * k + h) % kLowW, ty = (2u * k + h) / kLowW;
                const uint xa = rx0 + ((4u * tx + 1u) * rw) / (4u * kLowW), xb = rx0 + ((4u * tx + 3u) * rw) / (4u * kLowW);
                const uint ya = ry0 + ((4u * ty + 1u) * rh) / (4u * kLowH), yb = ry0 + ((4u * ty + 3u) * rh) / (4u * kLowH);
                const uint sa = lumaAt(previousFrame, xa, ya) + lumaAt(previousFrame, xb, ya) + lumaAt(previousFrame, xa, yb) + lumaAt(previousFrame, xb, yb);
                const uint sb = lumaAt(currentFrame, xa, ya) + lumaAt(currentFrame, xb, ya) + lumaAt(currentFrame, xa, yb) + lumaAt(currentFrame, xb, yb);
                pa |= sa << (16u * h); pb |= sb << (16u * h);
            }
            lowA[k] = pa; lowB[k] = pb;
        }
    }
    if (findBars && index < kProfX) {
        uint m = 0, n = 0;
        const uint fx = ((index * 2u + 1u) * width) / (2u * kProfX);
            for (uint k = 0; k < kProfTaps; ++k) { const uint v = lumaAt(currentFrame, fx, ((k * 2u + 1u) * height) / (2u * kProfTaps)); m = max(m, v); n += v > uint(barLuma * 255.0) ? 1u : 0u; }
            colMaxB[index] = m | (n << 16);
    } else if (findBars && index < kProfX + kProfY) {
        const uint r = index - kProfX;
        uint m = 0, n = 0;
        const uint fy = ((r * 2u + 1u) * height) / (2u * kProfY);
            for (uint k = 0; k < kProfTaps; ++k) { const uint v = lumaAt(currentFrame, ((k * 2u + 1u) * width) / (2u * kProfTaps), fy); m = max(m, v); n += v > uint(barLuma * 255.0) ? 1u : 0u; }
            rowMaxB[r] = m | (n << 16);
    }
    GroupMemoryBarrierWithGroupSync();

    // --- pass 2: histogram distances
    if (scoreOn && index < 64) { const uint ca = chromaA[index], cb = chromaB[index]; InterlockedAdd(chromaL1, ca > cb ? ca - cb : cb - ca); }
    if (scoreOn) {
        for (uint ti = index; ti < kLowTexels / 4; ti += 256) {   // every other texel in x and y
            const uint ex = (ti % (kLowW / 2)) * 2 + 1, ey = (ti / (kLowW / 2)) * 2 + 1, te = ey * kLowW + ex;
            if (ex == 0 || ey == 0 || ex == kLowW - 1 || ey == kLowH - 1) continue;
            const uint q = (ex >= kLowW / 2 ? 8u : 0u) + (ey >= kLowH / 2 ? 16u : 0u);
            {
                const float gx = lowLog(0, te + 1) - lowLog(0, te - 1), gy = lowLog(0, te + kLowW) - lowLog(0, te - kLowW), m = abs(gx) + abs(gy);
                if (m >= 0.05) { float ang = atan2(gy, gx); if (ang < 0.0) ang += 3.14159265; InterlockedAdd(edgeHA[q + min(uint(ang * (8.0 / 3.14159265)), 7u)], uint(m * 64.0 + 0.5)); }
            }
            {
                const float gx = lowLog(1, te + 1) - lowLog(1, te - 1), gy = lowLog(1, te + kLowW) - lowLog(1, te - kLowW), m = abs(gx) + abs(gy);
                if (m >= 0.05) { float ang = atan2(gy, gx); if (ang < 0.0) ang += 3.14159265; InterlockedAdd(edgeHB[q + min(uint(ang * (8.0 / 3.14159265)), 7u)], uint(m * 64.0 + 0.5)); }
            }
        }
    }
    const uint p = histogramPrevious[index], c = histogramCurrent[index];
    InterlockedAdd(histogramL1, p > c ? p - c : c - p);
    if (index < 16) {
        uint p16 = 0, c16 = 0;
        for (uint k = 0; k < 16; ++k) { p16 += histogramPrevious[index * 16 + k]; c16 += histogramCurrent[index * 16 + k]; }
        InterlockedAdd(histogram16L1, p16 > c16 ? p16 - c16 : c16 - p16);
    }
    GroupMemoryBarrierWithGroupSync();

    // --- pass 3: mean-removed SAD, the zoom fit
    const float meanA = float(sumPrevious) / float(kSamples), meanB = float(sumCurrent) / float(kSamples), meanShift = meanB - meanA;
    const float shift4 = meanShift * 4.0;   // texels are sums of 4 samples
    {
        uint centred = 0;
        for (uint j = 0; j < count; ++j) centred += uint(abs(float(b[j]) - float(a[j]) - meanShift) * 16.0 + 0.5);
        InterlockedAdd(centredSadSum, centred);
    }
    if (scoreOn) {
        for (uint cand = index; cand < kZoomCoarse; cand += 256) {
            const uint si = cand / (kZx * kZy), r = cand % (kZx * kZy);
            const float e = zoomError(zoomScaleAt(float(si)), (float(r / kZy) - 0.5 * float(kZx - 1)) * kZoomStep, (float(r % kZy) - 0.5 * float(kZy - 1)) * kZoomStep, 6, 3, shift4);
            InterlockedMin(zoomCoarse, zoomKey(e / 1020.0, cand));
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (scoreOn && zoomCoarse != 0xFFFFFFFFu) {
        const uint c0 = zoomCoarse & 4095u, si = c0 / (kZx * kZy), r = c0 % (kZx * kZy);
        const float tx0 = (float(r / kZy) - 0.5 * float(kZx - 1)) * kZoomStep, ty0 = (float(r % kZy) - 0.5 * float(kZy - 1)) * kZoomStep;
        for (uint cand = index; cand < kZoomFine; cand += 256) {
            const float s = zoomScaleAt(float(si) + (float(cand / 25) - 2.0) * 0.25);
            const float e = zoomError(s, tx0 + (float((cand / 5) % 5) - 2.0) * 0.375 * kZoomStep, ty0 + (float(cand % 5) - 2.0) * 0.375 * kZoomStep, 3, 1, shift4);
            InterlockedMin(zoomFine, zoomKey(e / 1020.0, cand));
        }
    }
    GroupMemoryBarrierWithGroupSync();

    // --- pass 4: the zoom fit's residual, the local match around it, likeness
    float zS = 1.0, zTx = 0.0, zTy = 0.0;
    if (scoreOn && zoomFine != 0xFFFFFFFFu) {
        const uint c0 = zoomCoarse & 4095u, si = c0 / (kZx * kZy), r = c0 % (kZx * kZy), cf = zoomFine & 4095u;
        zS = zoomScaleAt(float(si) + (float(cf / 25) - 2.0) * 0.25);
        zTx = (float(r / kZy) - 0.5 * float(kZx - 1)) * kZoomStep + (float((cf / 5) % 5) - 2.0) * 0.375 * kZoomStep;
        zTy = (float(r % kZy) - 0.5 * float(kZy - 1)) * kZoomStep + (float(cf % 5) - 2.0) * 0.375 * kZoomStep;
        const float cx = 0.5 * float(kLowW - 1), cy = 0.5 * float(kLowH - 1), meanB4 = meanB * 4.0, meanA4 = meanA * 4.0;
        uint zs = 0, zn = 0, z0 = 0, dv = 0, dva = 0;
        for (uint tz = index; tz < kLowTexels; tz += 256) {
            const float x = float(tz % kLowW), y = float(tz / kLowW), bz = float(lowAt(1, tz));
            z0 += uint(abs(bz - float(lowAt(0, tz)) - shift4) + 0.5);
            dv += uint(abs(bz - meanB4) + 0.5);
            dva += uint(abs(float(lowAt(0, tz)) - meanA4) + 0.5);
            const float xa = cx + zS * (x - cx) + zTx, ya = cy + zS * (y - cy) + zTy;
            if (xa < 0.0 || ya < 0.0 || xa > float(kLowW - 1) || ya > float(kLowH - 1)) continue;
            zs += uint(abs(bz - lowA2(xa, ya) - shift4) + 0.5);
            ++zn;
        }
        InterlockedAdd(zoomSum, zs); InterlockedAdd(zoomN, zn); InterlockedAdd(zoomZeroSum, z0); InterlockedAdd(zoomDevSum, dv); InterlockedAdd(zoomDevSumA, dva);
        for (uint w = index; w < kBlocks * kLmCandidates; w += 256) {
            const uint blk = w / kLmCandidates, cand = w % kLmCandidates;
            const bool viaZoom = cand < kLmX * kLmY;
            const uint cc = viaZoom ? cand : cand - kLmX * kLmY;
            const float dx = viaZoom ? float(int(cc % kLmX) - int(kLmX / 2)) : float(int(cc % 3) - 1);
            const float dy = viaZoom ? float(int(cc / kLmX) - int(kLmY / 2)) : float(int(cc / 3) - 1);
            const uint bx = (blk % kBlocksX) * kBlockW, by = (blk / kBlocksX) * kBlockH;
            const float s = viaZoom ? zS : 1.0, ox = viaZoom ? zTx : 0.0, oy = viaZoom ? zTy : 0.0;
            float sum = 0.0; bool inside = true;
            for (uint y = 0; y < kBlockH && inside; ++y)
                for (uint x = 0; x < kBlockW; x += 2) {
                    const float xb = float(bx + x), yb = float(by + y);
                    const float xa = cx + s * (xb - cx) + ox + dx, ya = cy + s * (yb - cy) + oy + dy;
                    if (xa < 0.0 || ya < 0.0 || xa > float(kLowW - 1) || ya > float(kLowH - 1)) { inside = false; break; }
                    sum += abs(float(lowAt(1, (by + y) * kLowW + bx + x)) - lowA2(xa, ya) - shift4);
                }
            if (inside) InterlockedMin(lmMin[blk], uint(sum + 0.5));
        }
        if (index < kBlocks) {
            const uint bx = (index % kBlocksX) * kBlockW, by = (index / kBlocksX) * kBlockH;
            float m = 0.0;
            for (uint y = 0; y < kBlockH; ++y) for (uint x = 0; x < kBlockW; ++x) m += float(lowAt(1, (by + y) * kLowW + bx + x));
            m /= float(kBlockW * kBlockH);
            float d = 0.0;
            for (uint y = 0; y < kBlockH; ++y) for (uint x = 0; x < kBlockW; x += 2) d += abs(float(lowAt(1, (by + y) * kLowW + bx + x)) - m);
            lmDev[index] = uint(d + 0.5);
        }
    }
    if (likeOn) {
        // per block of B its best normalised cross-correlation with A, in place or shifted (+-3 / +-2 texels);
        // each block's own mean and deviation are removed, so a gain and offset (a light) leave the match unchanged
        for (uint w = index; w < kBlocks * kGmCandidates; w += 256) {
            const uint blk = w / kGmCandidates, cand = w % kGmCandidates;
            const int dx = int(cand % kGmX) - int(kGmX / 2), dy = int(cand / kGmX) - int(kGmY / 2);
            const int bx = int((blk % kBlocksX) * kBlockW), by = int((blk / kBlocksX) * kBlockH);
            const int ax = bx + dx, ay = by + dy;
            if (ax < 0 || ay < 0 || ax + int(kBlockW) > int(kLowW) || ay + int(kBlockH) > int(kLowH)) continue;
            float sa = 0.0, sb = 0.0, saa = 0.0, sbb = 0.0, sab = 0.0;
            for (uint y = 0; y < kBlockH; ++y)
                for (uint x = 0; x < kBlockW; ++x) {
                    const float va = float(lowAt(0, uint(ay + int(y)) * kLowW + uint(ax) + x)), vb = float(lowAt(1, uint(by + int(y)) * kLowW + uint(bx) + x));
                    sa += va; sb += vb; saa += va * va; sbb += vb * vb; sab += va * vb;
                }
            const float n = float(kBlockW * kBlockH);
            const float va2 = max(0.0, saa - sa * sa / n), vb2 = max(0.0, sbb - sb * sb / n), cov = sab - sa * sb / n;
            const float ncc = va2 > 0.0 && vb2 > 0.0 ? clamp(cov / sqrt(va2 * vb2), -1.0, 1.0) : -1.0;
            InterlockedMax(gmBest[blk], uint((ncc + 1.0) * 32767.0 + 0.5));
            // in place: the block's deviations (texels are sums of 4 samples: / 4 = codes; stored x 16)
            if (dx == 0 && dy == 0) gmDev[blk] = min(uint(sqrt(va2 / n) * 4.0 + 0.5), 65535u) | (min(uint(sqrt(vb2 / n) * 4.0 + 0.5), 65535u) << 16);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    DeviceMemoryBarrierWithGroupSync();

    if (index == 0) {
        const float sad = float(sadSum) / (255.0 * kSamples);
        const float histogram = float(histogramL1) / (2.0 * kSamples);
        const float histogram16 = float(histogram16L1) / (2.0 * kSamples);
        const float centredSad = float(centredSadSum) / (16.0 * 255.0 * kSamples);
        const bool flash = sad > flashSad && histogram < flashHistogram;
        const bool fixedRule = (sad > cutSad && histogram > cutHistogram) ||
                               (sad > replacementSad && histogram > replacementHistogram);
        const bool hold = sad < holdSad && centredSad < holdSad;
        float baseline = flags.Load(kStateOffset + 4) != 0 ? asfloat(flags.Load(kStateOffset)) : kInitialBaseline;
        if (!(baseline >= 0.0 && baseline < 1.0)) baseline = kInitialBaseline;   // NaN guard
        // likeness: the blocks with a drawing in both pictures, and how many of them match up to their own gain and offset; -1 = too few to say
        uint gmTex = 0, gmGood = 0;
        for (uint q = 0; q < kBlocks; ++q) {
            const float da = float(gmDev[q] & 0xFFFFu) / 16.0, db = float(gmDev[q] >> 16) / 16.0;
            if (max(da, db) < kGmDev || min(da, db) < kGmDevMin || gmBest[q] == 0) continue;
            ++gmTex; gmGood += float(gmBest[q]) / 32767.0 - 1.0 >= kGmNcc ? 1u : 0u;
        }
        const float like = gmTex >= kGmMinTex ? float(gmGood) / float(gmTex) : -1.0;
        // the chroma histogram distance, the orientation histogram distance (normalised) and the zoom-aware residual (best similarity fit) over the mean deviation of both
        float chromaHist = 0.0, edgeHist = 0.0, zoomRes = 0.0, lmQ25 = 0.0; uint lmTex = 0;
        if (scoreOn) {
            // the lower quartile of best local residual / deviation; textured blocks: mean deviation >= 3 code values (x4 texel sums, x48 texels); fewer than 8: too flat to say
            uint hist[16];
            uint k = 0;
            for (k = 0; k < 16; ++k) hist[k] = 0;
            for (k = 0; k < kBlocks; ++k) {
                if (lmDev[k] < 288u || lmMin[k] == 0xFFFFFFFFu) continue;
                ++lmTex; ++hist[min(uint(float(lmMin[k]) / float(lmDev[k]) * 8.0), 15u)];
            }
            if (lmTex >= 8) {
                uint acc = 0;
                for (k = 0; k < 16; ++k) { acc += hist[k]; if (acc * 4 >= lmTex) break; }
                lmQ25 = (float(k) + 0.5) / 8.0;
            }
            chromaHist = float(chromaL1) / (2.0 * kSamples);
            float ta = 0.0, tb = 0.0, l1 = 0.0;
            for (k = 0; k < 32; ++k) { ta += float(edgeHA[k]); tb += float(edgeHB[k]); }
            for (k = 0; k < 32; ++k) l1 += abs(float(edgeHA[k]) / max(ta, 1.0) - float(edgeHB[k]) / max(tb, 1.0));
            edgeHist = ta > 64.0 && tb > 64.0 ? 0.5 * l1 : (ta > 64.0 || tb > 64.0 ? 1.0 : 0.0);
            const float devAB = max(0.5 * float(zoomDevSum + zoomDevSumA) / float(kLowTexels), 4.0), inPlace = float(zoomZeroSum) / float(kLowTexels) / devAB;
            zoomRes = zoomN * 20 >= kLowTexels * 11 ? min(inPlace, float(zoomSum) / float(zoomN) / devAB) : inPlace;
        }
        // bar geometry of B (this frame) and A (the previous real frame, stored by the last pair)
        // bar: at most barTaps of 32 taps above barLuma; picture: at least a quarter of them, the brightest at barPicture
        const uint picture = uint(barPicture * 255.0);
        uint4 gB = uint4(0, 0, 0, 0); bool darkB = true, validA = false, darkA = true; uint4 gA = uint4(0, 0, 0, 0);
        bool barCut = false;
        if (findBars) {
            while (gB.x < kProfX / 2 && (colMaxB[gB.x] >> 16) <= barTaps) ++gB.x;
            while (gB.y < kProfX / 2 && (colMaxB[kProfX - 1 - gB.y] >> 16) <= barTaps) ++gB.y;
            while (gB.z < kProfY / 2 && (rowMaxB[gB.z] >> 16) <= barTaps) ++gB.z;
            while (gB.w < kProfY / 2 && (rowMaxB[kProfY - 1 - gB.w] >> 16) <= barTaps) ++gB.w;
            darkB = gB.x >= kProfX / 2 || gB.z >= kProfY / 2;
            // a bar needs a partner of about the same width (letterbox, pillarbox, a centred windowed insert)
            if (max(gB.x, gB.y) - min(gB.x, gB.y) > 2) { gB.x = 0; gB.y = 0; }
            if (max(gB.z, gB.w) - min(gB.z, gB.w) > 2) { gB.z = 0; gB.w = 0; }
            validA = flags.Load(kLastBarsOffset + 4) != 0;
            const uint pA = flags.Load(kLastBarsOffset);
            darkA = (pA & 0x80808080u) != 0; gA = unpackGeom(pA & 0x7F7F7F7Fu);
            const bool establishedA = flags.Load(kBarsOffset + 4) != 0 && nearGeom(gA, unpackGeom(flags.Load(kBarsOffset)));
            if (barCutOn && compare != 0 && validA && !darkA && !darkB && establishedA) {
                // the bar side of a real letterbox is black: most band bins stay under half of barLuma
                const uint black0 = uint(barLuma * 127.5);
                // a band that is bar in one frame and clearly picture in the other, on both opposite edges
                const uint step = uint(barChangeBins);
                bool rows = abs(int(gA.z) - int(gB.z)) >= int(step) && abs(int(gA.w) - int(gB.w)) >= int(step);
                bool cols = abs(int(gA.x) - int(gB.x)) >= int(step) && abs(int(gA.y) - int(gB.y)) >= int(step);
                if (rows) {
                    uint n = 0, bright = 0, black = 0;
                    for (uint k = min(gA.z, gB.z); k < max(gA.z, gB.z); ++k) { const uint v = gA.z > gB.z ? rowMaxB[k] : flags.Load(kRowMaxOffset + k * 4); const uint u = gA.z > gB.z ? flags.Load(kRowMaxOffset + k * 4) : rowMaxB[k]; ++n; bright += ((v >> 16) >= kProfTaps / 4 && (v & 0xFFFFu) >= picture) ? 1u : 0u; black += (u & 0xFFFFu) <= black0 ? 1u : 0u; }
                    for (uint k = min(gA.w, gB.w); k < max(gA.w, gB.w); ++k) { const uint r2 = kProfY - 1 - k; const uint v = gA.w > gB.w ? rowMaxB[r2] : flags.Load(kRowMaxOffset + r2 * 4); const uint u = gA.w > gB.w ? flags.Load(kRowMaxOffset + r2 * 4) : rowMaxB[r2]; ++n; bright += ((v >> 16) >= kProfTaps / 4 && (v & 0xFFFFu) >= picture) ? 1u : 0u; black += (u & 0xFFFFu) <= black0 ? 1u : 0u; }
                    rows = bright * 2 >= n && black * 4 >= n * 3;
                }
                if (cols) {
                    uint n = 0, bright = 0, black = 0;
                    for (uint k = min(gA.x, gB.x); k < max(gA.x, gB.x); ++k) { const uint v = gA.x > gB.x ? colMaxB[k] : flags.Load(kColMaxOffset + k * 4); const uint u = gA.x > gB.x ? flags.Load(kColMaxOffset + k * 4) : colMaxB[k]; ++n; bright += ((v >> 16) >= kProfTaps / 4 && (v & 0xFFFFu) >= picture) ? 1u : 0u; black += (u & 0xFFFFu) <= black0 ? 1u : 0u; }
                    for (uint k = min(gA.y, gB.y); k < max(gA.y, gB.y); ++k) { const uint c2 = kProfX - 1 - k; const uint v = gA.y > gB.y ? colMaxB[c2] : flags.Load(kColMaxOffset + c2 * 4); const uint u = gA.y > gB.y ? flags.Load(kColMaxOffset + c2 * 4) : colMaxB[c2]; ++n; bright += ((v >> 16) >= kProfTaps / 4 && (v & 0xFFFFu) >= picture) ? 1u : 0u; black += (u & 0xFFFFu) <= black0 ? 1u : 0u; }
                    cols = bright * 2 >= n && black * 4 >= n * 3;
                }
                barCut = rows || cols;
            }
        }
        // what the guard remembers: the last kMemory pairs that moved, and which of them were cuts. A cut is no measure of what is normal: once its shot has shown a pair
        // that is none, moving or held, a pair with a likeness of its own reads past it. Until then the cut counts: nothing is known of the new shot yet, and a false cut
        // must not make the next one. A pair without a likeness (a fade out of white) always reads it
        const uint seen = min(flags.Load(kMemoryCount), kMemory), head = flags.Load(kMemoryCount + 4) % kMemory;
        uint2 cuts = flags.Load2(kMemoryCuts);
        const float now[kMeasures] = { zoomRes, chromaHist, histogram16, edgeHist, like };
        float sceneScore = -100.0;
        if (scoreOn && !hold) {
            const uint passed = like >= 0.0 ? cuts.x : 0u;
            float4 most = float4(0.0, 0.0, 0.0, 0.0); float least = 2.0; bool known = false;
            for (uint e = 0; e < seen; ++e) {
                if (((passed >> e) & 1u) != 0) continue;
                const float was = asfloat(flags.Load(kMemoryOffset + e * kMemoryStride + 16));
                most = max(most, asfloat(flags.Load4(kMemoryOffset + e * kMemoryStride))); known = true;
                if (was >= 0.0) least = min(least, was);
            }
            if (!known) most = float4(0.3, 0.05, 0.05, 0.05);   // an ordinary moving pair
            if (least > 1.0) least = kFirstLikeness;
            const float level = baseline + (centredSad > baseline ? baselineAttack : baselineRelease) * (centredSad - baseline);
            const float x[kInputs] = { now[0], now[1], now[2], now[3], max(like, 0.0), now[0] - most.x, now[1] - most.y, now[2] - most.z, now[3] - most.w, like >= 0.0 ? least - like : 0.0,
                                       histogram, log(max(centredSad, 0.002) / max(level, 0.01)), lmQ25, like >= 0.0 ? 0.0 : 1.0 };
            sceneScore = kScoreW[kInputs];
            for (uint i = 0; i < kInputs; ++i) sceneScore += kScoreW[i] * x[i];
        }
        const bool scoreCut = sceneScore > scoreThreshold && centredSad >= kScoreStep;
        // the rules' verdict; a brightness step inside the same shot is then taken out of it
        const bool cutRules = compare != 0 && (barCut || (!flash && !hold && (fixedRule || scoreCut)));
        const bool sameShot = sameShotOn && cutRules && !barCut && abs(meanShift) >= kSameShotStep * 255.0 && like >= (ahead != 0 ? kSameShotRead : kSameShotShare);
        const bool byWord = ahead == 2 && sameShot && like < kWordShare;   // the one place where the word decides
        const bool cut = (cutRules && !sameShot) || byWord;
        if (scoreOn) {
            if (!cutRules) cuts = uint2(cuts.x | cuts.y, 0u);
            if (!hold) {
                const uint entry = 1u << head;
                for (uint i = 0; i < kMeasures; ++i) flags.Store(kMemoryOffset + head * kMemoryStride + i * 4, asuint(now[i]));
                flags.Store2(kMemoryCount, uint2(min(seen + 1, kMemory), (head + 1) % kMemory));
                cuts = uint2(cuts.x & ~entry, cutRules ? cuts.y | entry : 0u);
            }
            flags.Store2(kMemoryCuts, cuts);
        } else if (compare == 0) flags.Store4(kMemoryCount, uint4(0u, 0u, 0u, 0u));
        flags.Store2(parity * 8, uint2(cut ? 1u : 0u, 0u));
        // Diagnostics for tests: last scores per parity and a running cut count.
        flags.Store3(16 + parity * 16, uint3(asuint(sad), asuint(histogram), compare));
        uint previousCount;
        if (cut) flags.InterlockedAdd(48, 1, previousCount);
        flags.InterlockedAdd(52, 1, previousCount);
        if (compare != 0 && !cutRules && !hold)   // a cut, and a pair taken out of it, updates nothing: later pairs are tested as before
            flags.Store2(kStateOffset, uint2(asuint(baseline + (centredSad > baseline ? baselineAttack : baselineRelease) * (centredSad - baseline)), 1u));
        // the bar geometry the measures use, with hysteresis: a new geometry is taken when it has lasted barPersist
        // frames (a dark frame proves nothing and is skipped), at once after a bar-change cut; then this frame's
        // maxima and geometry become A's for the next pair
        if (findBars) {
            if (!darkB) {
                const bool have = flags.Load(kBarsOffset + 4) != 0;
                const uint4 g = unpackGeom(flags.Load(kBarsOffset)), cand = unpackGeom(flags.Load(kBarsOffset + 8));
                uint n = flags.Load(kBarsOffset + 12);
                if (!have || barCut) { flags.Store2(kBarsOffset, uint2(packGeom(gB), 1u)); n = 0; }
                else if (nearGeom(gB, g)) n = 0;
                else if (nearGeom(gB, cand)) { if (++n >= barPersist) { flags.Store(kBarsOffset, packGeom(gB)); n = 0; } }
                else { flags.Store(kBarsOffset + 8, packGeom(gB)); n = 1; }
                flags.Store(kBarsOffset + 12, n);
            }
            for (uint k = 0; k < kProfX; ++k) flags.Store(kColMaxOffset + k * 4, colMaxB[k]);
            for (uint k = 0; k < kProfY; ++k) flags.Store(kRowMaxOffset + k * 4, rowMaxB[k]);
            flags.Store2(kLastBarsOffset, uint2(packGeom(gB) | (darkB ? 0x80808080u : 0u), 1u));
        }
        // trace record (PushMpcCutGuard reads it back; logged when PUSHMPC_CUT_TRACE is set)
        const uint rules = (fixedRule ? 1u : 0u) | (flash ? 2u : 0u) | (hold ? 4u : 0u) | (barCut ? 8u : 0u) | (scoreCut ? 16u : 0u) | (sameShot ? 32u : 0u) | (byWord ? 64u : 0u);
        flags.Store4(kTraceOffset, uint4(flags.Load(52), compare, cut ? 1u : 0u, rules));
        flags.Store4(kTraceOffset + 16, uint4(asuint(sad), asuint(histogram), asuint(histogram16), asuint(centredSad)));
        flags.Store4(kTraceOffset + 32, uint4(asuint(baseline), asuint(meanA / 255.0), asuint(meanB / 255.0), asuint(sceneScore)));
        flags.Store4(kTraceOffset + 48, uint4(asuint(zoomRes), asuint(zS), asuint(zTx), asuint(zTy)));
        flags.Store4(kTraceOffset + 64, uint4(asuint(chromaHist), asuint(edgeHist), asuint(lmQ25), lmTex));
        flags.Store4(kTraceOffset + 80, uint4(asuint(like), gmTex, gmGood, packGeom(gA)));
        flags.Store4(kTraceOffset + 96, uint4(packGeom(gB) | (darkB ? 0x80808080u : 0u), rect[0] | (rect[1] << 16), rect[2] | (rect[3] << 16), ahead));
    }
}
