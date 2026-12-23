// method_abi.h: the one interface between the engine's base (pushcore.dll) and its parts: DLLs that each hold the methods driven by
// one maker's runtime (core-pushflow, core-nvidia-vfx, core-dml, core-amd, core-amd-nr). Plain C: no C++ type, no allocation and no
// exception crosses. Windows, Direct3D 12 only (the portable engines have routes/mpv/include/pmeng.h).
//
// For ever after 1.0: the exported name PM_PART_EXPORT, and the first 8 bytes of every struct here. Tables start with size, now,
// oldest; structs handed over per call start with size, flags. Structs grow at the end only, and whoever reads one reads no more than
// its size (pmTake) and writes no more than its size (pmGive); what a shorter struct lacks reads as 0.
// Versions are ranges: a side speaks every number from `oldest` to `now`; the lower `now` is spoken when both sides can, else the part
// is not used (pmAgree). `now` goes up by one with every addition, `oldest` only when something is taken away or changes meaning.
// A null function = the method has no such step. Required: probe, open, close, recordOut, state.
//
// Who owns what: device, queue, lists, fences and pictures are the host's; a part holds its own reference on device and queue from open
// to close, pictures only for the one call. The host does every transition, from the states the table names. Every call on one open
// method comes from one thread at a time; report() and probe() may come from any. A part's DLL stays loaded until the process ends.
#pragma once
#include <d3d12.h>
#include <stdint.h>
#include "abi_rules.h"   // pmAgree, pmTake, pmGive: the ranges and the sizes

#ifdef __cplusplus
extern "C" {
#endif

#define PM_METHOD_NOW 2u      // 2: recordBox with PmStep.box, PM_IN_HUD_LAYOUT
#define PM_METHOD_OLDEST 1u
#define PM_PART_EXPORT "pm_part_methods"

// what a step answers; text for people is in state (why) and in the log
enum { PM_FAILED = -1, PM_PENDING = 0, PM_DONE = 1 };

// ---- the host's services, the same for every part; valid until the process ends --------------------------------------------------
enum { PM_LOG_TRACE = 0, PM_LOG_INFO = 1, PM_LOG_WARN = 2, PM_LOG_ERROR = 3 };
enum {   // path(): which folder or file
    PM_PATH_PART = 0,          // the part's own folder
    PM_PATH_SHADERS = 1,       // the part's own compiled shaders
    PM_PATH_APP_ROOT = 2, PM_PATH_RUNTIME = 3, PM_PATH_LOCAL_DATA = 4, PM_PATH_USER_DATA = 5, PM_PATH_LOGS = 6,
    PM_PATH_HIP_PREFLIGHT = 7  // the base's helper program that tries AMD's HIP in a process of its own; empty = none
};
enum {   // fact(): a number the host knows now
    PM_FACT_VERBOSE_FRAMES = 0,     // 1 = per-frame log lines are wanted
    PM_FACT_FSR4_ON_WINDOWS_10 = 1, // 1 = the user opted in
    PM_FACT_GPU_PRIORITY = 2        // the process's GPU scheduling class in use, -1 = cannot be read
};
enum { PM_TELL_GPU_PRIORITY_CAP = 0 };   // tell(): the highest class a compute runtime of this part survives
typedef struct PmHost {
    uint32_t size; uint16_t now, oldest;
    void* user;                              // handed back in every call below
    void (*log)(void* user, uint32_t level, const char* component, const char* utf8);
    uint32_t (*path)(void* user, uint32_t which, wchar_t* out, uint32_t chars);   // the length without the 0; >= chars = nothing written
    int64_t (*fact)(void* user, uint32_t which);
    void (*tell)(void* user, uint32_t which, int64_t value);
    int32_t (*videoMemory)(void* user, ID3D12Device* device, uint64_t* budget, uint64_t* usage);
    // the base's cut test on two byte buffers of the part (NON_PIXEL_SHADER_RESOURCE): one test per open method. pairRecord leaves the
    // result in PREDICATION; compare 0 = there is no valid earlier picture. pairResult is borrowed until pairClose.
    void* (*pairOpen)(void* user, ID3D12Device* device, uint32_t width, uint32_t height, DXGI_FORMAT format, const char* who);
    void (*pairRecord)(void* user, void* test, ID3D12GraphicsCommandList* list, ID3D12Resource* previous, ID3D12Resource* current,
                       uint32_t rowPitch, uint32_t parity, int32_t compare);
    ID3D12Resource* (*pairResult)(void* user, void* test);
    void (*pairClose)(void* user, void* test);
} PmHost;

// ---- what a method is asked to be -------------------------------------------------------------------------------------------------
enum {   // PmOpen.flags; the methods that read each one
    PM_OPEN_ASYNC = 1 << 0,            // run() answers with a ticket before the work is done (NVIDIA VFG)
    PM_OPEN_SECOND_MODEL = 1 << 1,     // a faster second model is kept ready (NVIDIA VFG)
    PM_OPEN_LOW_POWER = 1 << 2,        // AMD FRC
    PM_OPEN_PERFORMANCE = 1 << 3,      // Neural Rendering
    PM_OPEN_NEEDS_ML = 1 << 4,         // FSR frame generation: the network or nothing
    PM_OPEN_HDR = 1 << 5,              // FSR upscaling
    PM_OPEN_LINEAR_TO_SRGB = 1 << 6,   // AMD's video upscaler
    PM_OPEN_NO_NATIVE = 1 << 7,        // the maker's own route cannot run on this card (DirectML VFG)
    PM_OPEN_ENCODER_CACHE = 1 << 8, PM_OPEN_GUARD = 1 << 9, PM_OPEN_PREDICT = 1 << 10,   // PushFlow 2
    PM_OPEN_MAY_WAIT = 1 << 11,        // open may hand out a handle that is still preparing: poll() says when it is ready
    PM_OPEN_TEST = 1 << 12             // a test card or software adapter is allowed (DirectML VFG's test knobs)
};
enum { PM_ENCODED = 0, PM_LINEAR_SDR = 1, PM_SCRGB_HDR = 2 };   // PmOpen.encoding
typedef struct PmOpen {
    uint32_t size, flags;
    ID3D12Device* device; ID3D12CommandQueue* queue;   // probe: may be null
    const wchar_t* runtimeDir;                          // the folder of the maker's runtime this call is about
    uint32_t vendorId, deviceId;
    uint32_t width, height, outWidth, outHeight;        // an upscaler's largest sizes; out = 0: the same size
    DXGI_FORMAT format;
    uint32_t encoding, quality, variant;                // variant: the maker's own version or engine number (FSR, AMD's video upscaler)
    uint32_t multiplier;                                // the largest one wanted
    uint32_t motionHeight;                              // 0 = the quality's own
    uint32_t flowMedium, flowHigh;                      // NVIDIA VFG's flow sizes by quality; DirectML VFG reads flowHigh
    int32_t (*cancelled)(void* user); void* cancelUser; // asked while open waits; null = never cancelled
} PmOpen;

enum {   // PmProbe.flags
    PM_PROBE_RUNS = 1 << 0,       // this method can be opened with these files
    PM_PROBE_BUILT = 1 << 1,      // the part was built with the headers it needs
    PM_PROBE_RUNTIME = 1 << 2, PM_PROBE_MODEL = 1 << 3, PM_PROBE_SHADERS = 1 << 4,   // each kind of file, on its own
    PM_PROBE_MEDIUM = 1 << 5,     // the middle quality too (DirectML VFG)
    PM_PROBE_POISONED = 1 << 6,   // its runtime failed for good in this process (CUDA)
    PM_PROBE_HIP = 1 << 7         // AMD's HIP runtime is there (AMD Neural Rendering on RX 7000)
};
typedef struct PmProbe {
    uint32_t size, flags;
    uint64_t videoBytes;   // what the asked-for size would take; 0 = not known
    char why[256];         // UTF-8, empty when it runs
} PmProbe;

// ---- one step ---------------------------------------------------------------------------------------------------------------------
enum {   // PmStep.flags
    PM_STEP_RESET = 1 << 0,         // no history before this picture
    PM_STEP_HISTORY_ONLY = 1 << 1,  // take the picture in, test no pair
    PM_STEP_TIME_ONLY = 1 << 2,     // the same pair as the last step, another time
    PM_STEP_ANY_TIME = 1 << 3,      // make the frame at t, not at sub / multiplier
    PM_STEP_FROM_MOTION = 1 << 4,   // recordOut: rebuild the frame at t from the motion found at tFound, no network run
    PM_STEP_FORECAST = 1 << 5,      // recordOut: a frame t of an interval after the current picture
    PM_STEP_SECOND_MODEL = 1 << 6, PM_STEP_MIXED = 1 << 7,   // the faster second model; a group that mixes both
    PM_STEP_CONTINUES = 1 << 8      // the pair follows the last one (FSR frame generation on two pictures)
};
enum { PM_IN_PREVIOUS = 0, PM_IN_CURRENT = 1, PM_IN_MOTION = 2, PM_IN_DEPTH = 3, PM_IN_TEST = 4,   // one picture = CURRENT
       PM_IN_HUD_LAYOUT = 5,        // recordOut: where the pair's fixed HUD lies (HudLock.h vfgLayout), NON_PIXEL_SHADER_RESOURCE; null = no HUD lock (DirectML VFG)
       PM_IN_COUNT = 8 };
typedef struct PmStep {
    uint32_t size, flags;
    ID3D12GraphicsCommandList* list;             // recordIn, recordOut
    ID3D12Resource* in[PM_IN_COUNT]; ID3D12Resource* out;
    uint32_t inWidth, inHeight, outWidth, outHeight;   // of this step, where smaller than the opened sizes
    uint32_t motionWidth, motionHeight;
    float t, tFound;                             // 0..1 within the pair
    uint32_t parity, sub, multiplier;
    float strength;                              // sharpness, or Neural Rendering's intensity
    uint64_t id[2];                              // which real frames these are (previous, current); 0 = not known
    int64_t pts100ns; double intervalSeconds; float frameMs;
    uint32_t slot;                               // recordOut: the output of that slot, as slotState() counts them (NVIDIA VFG)
    ID3D12CommandQueue* queue;                   // run: the queue recordIn's list went to; null = the one given at open
    void (*checkpoint)(void* user); void* checkpointUser;   // may be called inside run(), on the caller's thread; null = not wanted
    D3D12_BOX box;                               // recordBox: the part of the picture
} PmStep;

enum {   // PmState.flags
    PM_STATE_READY = 1 << 0, PM_STATE_PREPARING = 1 << 1, PM_STATE_FAILED = 1 << 2,
    PM_STATE_LOST = 1 << 3,             // it gave up on its own: take the plain way from this frame on, no graph failure
    PM_STATE_IDLE = 1 << 4,             // no step is under way: the open method may be kept for the next graph
    PM_STATE_HAS_PAIR = 1 << 5, PM_STATE_WARMING_UP = 1 << 6, PM_STATE_SECOND_MODEL = 1 << 7, PM_STATE_MEMORY_FAULT = 1 << 8,
    PM_STATE_REBUILD = 1 << 9, PM_STATE_MOTION = 1 << 10,   // FROM_MOTION works
    PM_STATE_ENCODER_CACHE = 1 << 11, PM_STATE_GUARD = 1 << 12, PM_STATE_PREDICT = 1 << 13   // FORECAST works
};
typedef struct PmState {
    uint32_t size, flags;
    uint32_t multiplier;                        // the largest one it makes
    int32_t code;                               // the maker's last status
    uint32_t modelWidth, modelHeight;
    int64_t runStart100ns;                      // when the last run() began on the maker's own queue, 0 = not known
    ID3D12Resource* pairResult;                 // where the pair test left its answer, borrowed; null = no test of its own
    void* pairTest;                             // the host's own test this method opened with pairOpen, for the base's use; null = none
    char version[64];                           // the maker's runtime as it names itself
    char why[256];                              // UTF-8, why it is not ready
} PmState;

typedef struct PmItem { char key[32]; double number; char text[96]; } PmItem;   // one named value: a number or a text. Never grows

// ---- one method ------------------------------------------------------------------------------------------------------------------
typedef struct PmMethod {
    uint32_t size; uint16_t now, oldest;
    const char* id;                                      // an impl id of schema/auto/types.json
    D3D12_RESOURCE_STATES inState, outState;             // what recordIn / recordOut want the pictures in, and leave them in
    int32_t (*probe)(const PmOpen* what, PmProbe* out);  // files, driver and the size question; opens nothing
    int32_t (*open)(const PmOpen* what, void** handle);  // PENDING only with MAY_WAIT; FAILED gives no handle, the reason is in the log
    void (*close)(void* handle, int32_t abandon);        // abandon: the device is gone, wait for nothing. Closing a preparing one cancels it
    int32_t (*poll)(void* handle, uint32_t waitMs);      // of a handle still preparing
    int32_t (*admits)(void* handle, uint32_t width, uint32_t height);
    int32_t (*set)(void* handle, uint32_t what, double value);   // PM_SET_*; state.code holds the maker's answer
    int32_t (*recordIn)(void* handle, const PmStep* step);
    int32_t (*run)(void* handle, const PmStep* step, uint64_t* ticket);   // after recordIn's list went to the queue; ticket null = wait for it
    int32_t (*join)(void* handle, uint64_t ticket);
    int32_t (*slotState)(void* handle, uint32_t slot);   // of the frame whose picture slot this is
    int32_t (*recordOut)(void* handle, const PmStep* step);
    int32_t (*submitted)(void* handle);                  // recordOut's list went to the queue
    int32_t (*reset)(void* handle);                      // drop the history
    int32_t (*state)(void* handle, PmState* out);
    uint32_t (*report)(void* handle, PmItem* out, uint32_t count);   // the method's own values by name; the number there are
    int32_t (*recordBox)(void* handle, const PmStep* step);   // the box of a picture recordIn took before (CURRENT, parity), changed since: before the next recordIn
} PmMethod;
enum { PM_SET_PAIR_TEST = 0, PM_SET_STRENGTH = 1 };   // its own test of the pair on or off; the strength between runs

// ---- one part --------------------------------------------------------------------------------------------------------------------
enum { PM_PART_SHADERS = 1 << 0 };   // PmPart.needs: it brings shaders of its own (PM_PATH_SHADERS)
typedef struct PmPart {
    uint32_t size; uint16_t now, oldest;
    const char* id; const char* version;                 // the part's id; "" (a version in the file would make every part a new one; the install record has it)
    uint32_t needs, count;
    const PmMethod* const* methods;                      // pointers, so a longer PmMethod moves no neighbour
} PmPart;
// PM_PART_EXPORT. Answers with its table whatever the host speaks: the host judges the ranges.
typedef const PmPart* (*PmPartMethods)(const PmHost* host);

#ifdef __cplusplus
}
#endif
