// A finished picture's values as light and back, for the passes over one (grain_back.hlsl): the one text of it. how: logic/picture/light.h. Needs the PQ of sdr_curve.hlsli, which its user
// includes before it (some take both as text and join them).
#define LIGHT_SDR 0u
#define LIGHT_PQ 1u
#define LIGHT_HLG 2u
#define LIGHT_LINEAR 3u
static const float SCRGB_ONE = 80.0f, PQ_ONE = 10000.0f;   // cd/m2 at 1.0
static const float SDR_ONE = 203.0f, SDR_POWER = 2.2f;   // logic/hdr/sdr_curve.h: ITU-R BT.2408's reference white, the decode power
float3 ToLight(float3 v, uint how) { return how == LIGHT_LINEAR ? v * SCRGB_ONE : how == LIGHT_PQ ? PqEotf(v) * PQ_ONE : pow(max(v, 0.0f), SDR_POWER) * SDR_ONE; }
float3 ToShown(float3 l, uint how) { return how == LIGHT_LINEAR ? l / SCRGB_ONE : how == LIGHT_PQ ? PqOetf(l / PQ_ONE) : pow(max(l, 0.0f) / SDR_ONE, 1.0f / SDR_POWER); }
