// box_scene.h: the engine tests' synthetic scene (kodi_cadence_test.cpp, vlc_engine_test.cpp): a 48x48 box of luma lum at
// x0 on a faint checkerboard, two source frames and one output frame of 4:2:0 planes; BoxCentre finds the box's x centre
#pragma once
#include <cstring>

enum { W = 320, H = 192 };
static unsigned char Y[2][W * H], U[2][W * H / 4], V[2][W * H / 4], OY[W * H], OU[W * H / 4], OV[W * H / 4];
static void Frame(int f, int x0, int lum)
{
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            Y[f & 1][y * W + x] = (unsigned char)((x >= x0 && x < x0 + 48 && y >= 64 && y < 112) ? lum : 40 + ((x / 8 + y / 8) & 1) * 4);
    std::memset(U[f & 1], 128, sizeof(U[0]));
    std::memset(V[f & 1], 128, sizeof(V[0]));
}
static double BoxCentre(const unsigned char* p)
{
    long sx = 0, n = 0;
    for (int y = 64; y < 112; y++)
        for (int x = 0; x < W; x++)
            if (p[y * W + x] > 150) { sx += x; n++; }
    return n ? double(sx) / n : -1;
}
