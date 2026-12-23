set -eu
export PUSHMPC_VS_PLUGIN=$PWD/routes/vapoursynth/bin/pushmpc_vs.so
/opt/python/cp312-cp312/bin/python - <<'PY'
import os, struct, vapoursynth as vs
core = vs.core
core.std.LoadPlugin(os.environ["PUSHMPC_VS_PLUGIN"])
assert struct.calcsize("P") == 8
def blob(w, h, prim, trc, sys, levels):
    b = bytearray(400)                                   # struct mp_image on a 64-bit process (mp_params.h)
    struct.pack_into("<ii", b, 0, w, h)                  # mp_image w, h
    struct.pack_into("<i", b, 8, 1000)                   # params.imgfmt; imgfmt_name at 16, hw_subfmt at 24
    struct.pack_into("<iiii", b, 28, w, h, 1, 1)         # params w, h, p_w, p_h: the anchor at 28
    struct.pack_into("<ii", b, 48, prim, trc)            # color.primaries, color.transfer (anchor + 20, + 24)
    struct.pack_into("<ii", b, 208, sys, levels)         # repr.sys, repr.levels (round_up(anchor + 176, 8))
    return bytes(b)
def run(cs, cr, prim, trc, sys, levels, ver="0.42.0", w=1920, h=1080):
    c = core.std.BlankClip(format=vs.YUV420P10, width=w, height=h, length=134217727, fpsnum=24, fpsden=1)
    c = core.std.SetFrameProps(c, _SARNum=1, _SARDen=1, _ColorSpace=cs, _ColorRange=cr, _MP_IMAGE=blob(w, h, prim, trc, sys, levels))
    return core.pushmpc.MpvColour(c, mpvver=ver)
r = run(9, 1, 6, 12, 4, 1); print("HDR10:", dict(r)); assert r["ok"] == 1 and (r["matrix"], r["transfer"], r["primaries"], r["range"]) == (9, 16, 9, 1)
r = run(9, 1, 6, 13, 4, 1); print("HLG:", dict(r)); assert r["ok"] == 1 and r["transfer"] == 18
r = run(1, 1, 3, 1, 2, 1, w=3840, h=2160); print("UHD SDR:", dict(r)); assert r["ok"] == 1 and (r["matrix"], r["transfer"], r["primaries"]) == (1, 1, 1)
r = run(1, 1, 6, 12, 4, 1); print("system disagrees:", dict(r)); assert r["ok"] == 0
r = run(9, 1, 6, 12, 4, 1, ver="0.38.0"); print("mpv 0.38:", dict(r)); assert r["ok"] == 0
print("pushmpc.MpvColour: 5 cases as expected")
PY
echo "::notice title=MpvColour synthetic::PASS (5 cases)"
