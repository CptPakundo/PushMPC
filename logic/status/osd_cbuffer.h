#pragma once
// The on-screen status cbuffer's two sizes, for C++ (logic/status/osd_text.h) and HLSL (engine/shaders/filter_output.hlsl): #defines only.
// Lines = the headline + the body rows (Video, PushMPC GPU, Auto now, Picture, HDR, Display, Versions) + the stats rows (Delivery, Frames,
// Renderer) + the change row: a new row changes one number here.
#define OSD_BODY_ROWS 7
#define OSD_STATS_ROWS 3
#define OSD_CB_LINES (1 + OSD_BODY_ROWS + OSD_STATS_ROWS + 1)
#define OSD_LINE_CHARS 160
