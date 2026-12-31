/* vlc_stand.h: VLC's filter without VLC: the module's own sources (routes/vlc/src) between a decoder and a screen that a test plays, on stand-ins for what they
 * call of libvlccore. One stream at a time. Its two filters run as VLC 3 runs them: "postproc" gives a list of pictures for each decoded one, "pushmpc_out" hands
 * each of them on. */
#ifndef PM_VLC_STAND_H
#define PM_VLC_STAND_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* where a film's pictures lie: in normal memory, or on a D3D11 device as VLC's hardware decoder hands them over (slices of one texture), Windows' software one or the PC's card */
enum { VLC_STAND_MEMORY, VLC_STAND_WARP, VLC_STAND_CARD };
/* a picture as it goes to the screen, planar 4:2:0: made = the module's own (else the decoder's, handed on) */
typedef void (*vlc_shown)(void *user, int64_t date_us, int made, const uint8_t *const plane[3], const int pitch[3]);
typedef struct {
    int width, height, bits;    /* 8 or 10 */
    double fps;
    int smoother, engine;       /* VLC's options pushmpc-smoother (0 = Auto, 1 = Off, n = xn) and pushmpc-engine (1 = the processor's, 2 = PushMPC's core, on WARP, 3 = Vulkan) */
    int out_stage;              /* pushmpc_out behind postproc, as the installer sets it */
    int refuse;                 /* the picture (from 1) whose hand-over to the engine fails; 0 = none */
    int fails;                  /* from this picture on (from 1) the engine takes none; 0 = it takes all */
    int fail_times;             /* so many pictures in all are not taken so; 0 = every one */
    int written;                /* VLC writes the film to a file (sout): nobody watches */
    int slow_ms;                /* so much longer each made picture takes */
    int clock;                  /* the module's clock runs so many times slower than the real one (0, 1: as fast): a full PC is no reason to be late then */
    int held_ms;                /* every twelfth picture its engine takes so much longer to take: threads of it that get no turn */
    int starved;                /* the module's own threads get the processor only while the player waits for them, as at worst on a full PC */
    int on;                     /* VLC_STAND_*: the user's option for zero copy stays on; planes go in and come out here all the same */
    int pool_only;              /* VLC's option pushmpc-zerocopy-ring off: made pictures come from VLC's own pool */
    int hdr;                    /* HDR10 */
    vlc_shown shown; void *user;
    void (*texture)(void *user, void *device_context, void *texture);   /* before shown, a picture on the device: as an output sees it, under VLC's lock; NULL: nobody looks */
} vlc_stand_cfg;
int vlc_stand_open(const vlc_stand_cfg *c);      /* 0 = ok */
int vlc_stand_put(const uint8_t *const plane[3], const int pitch[3], int64_t date_us);   /* a decoded picture; how many pictures came for it */
void vlc_stand_flush(void);                      /* a seek */
void *vlc_stand_device(void);                    /* the ID3D11Device of a film that lies on one */
void vlc_stand_close(void);
int64_t vlc_stand_now(void);                     /* VLC's clock */
int vlc_stand_alive(void);                       /* pictures nobody gave back */
int vlc_stand_owed(void);                        /* pieces of VLC's memory it did not get back by its own call, and palettes of its formats the module took */
int vlc_stand_waits(void);                       /* how often the player's thread has waited for the module's own */
uint64_t vlc_stand_pairs(void);                  /* how many pairs of pictures the engine that made one last has searched motion for; only while the stream is open */
const char *vlc_stand_register(void);            /* the register of made pictures, tried by itself with no stream open: what is wrong with it, NULL = nothing */
int vlc_stand_failed(void);                      /* how many pictures it did not take so (fails) */
const char *vlc_stand_log(void);                 /* the lines since the open */
#ifdef __cplusplus
}
#endif
#endif
