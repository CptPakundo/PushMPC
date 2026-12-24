# The Direct3D 11 output fork: what comes from VLC

The fork is built from VideoLAN's VLC **3.0.24** release (https://download.videolan.org/pub/videolan/vlc/3.0.24/,
LGPL-2.1-or-later). Its sources are not kept in this repository: `fetch-vlc-sources.sh` downloads the release tarball
(SHA-256 checked), extracts the files the output needs below `modules/` at their upstream paths, and applies
`pushmpc-vlc-3.0.24.patch`.

PushMPC's changes (the patch, marked "PushMPC" in the code):
- `video_output/win32/direct3d11.c`: module name `pushmpc_d3d11` (score 0, chosen with `vout=pushmpc_d3d11`), its own
  option names (`pushmpc-d3d11-*`), upscale modes `nis`, `anime` (pushcore's upscaler for every picture, NIS while
  pushcore is busy) and `auto` (the driver's Super Resolution where a test picture shows that it draws, else NIS, with pushcore's anime upscaler while the picture
  is measured as drawn animation); `Prepare` hands each picture to pushcore before it takes the context lock.
- `video_output/win32/direct3d11.c`, `d3d11_shaders.{c,h}`, `d3d11_quad.c`: an SDR video on an HDR screen goes through PushMPC's curve in VLC's own
  pixel shader (option `pushmpc-d3d11-hdr` on `auto`; any other word keeps VLC's behaviour). `PushHdrAgain` switches it in the running output when
  the screen's HDR, the window's screen or a setting changed; the open and it share `SwapChainFormat`, `SetupHdrStage` (RTX Video HDR),
  `CreatePixelShaders` and `SetupPicQuad`. `Prepare` gives the device lock back where the scaler or RTX Video HDR fails (VLC's own keeps it).
- `video_output/win32/d3d11_scaler.{cpp,h}`: a NIS path next to the video processor's (RGB10A2 output for 10-bit
  sources), and pushcore's picture drawn into either scaler's output.

PushMPC's own files (GPL-3.0-or-later):
- `modules/video_output/win32/pm_nis_d3d11.{cpp,h}`: NVIDIA Image Scaling 1.0.3 (MIT, `routes/vapoursynth/third_party/nis`) on the
  decoder's textures, in compute shaders.
- `modules/video_output/win32/pm_pcsr_d3d11.{cpp,h}`: pushcore's upscaler through `pm_pushcore.dll` (loaded at run time
  from the plugin's folder): the decoder's texture slices in on the output's own device, pushcore's picture at the
  screen size out, drawn into the scaler's window-size texture at its own bit depth. Its decisions are in
  `routes/vlc/pushcore_bridge/pm_pcsr_core.h`: Auto measures the picture (ContentDetect, without pushcore) and runs the
  anime upscaler only on drawn animation, switched at most once per 30 s as in the Kodi add-on; pushcore is shared with
  PushMPC's frame generation filter (which wins it whenever it generates frames), opened only while it is free and
  tried again later when it was taken. The scaler draws every picture pushcore does not deliver in time. Not used for
  SD (BT.601) sources, nor for HDR sources in Auto.
- `modules/video_output/win32/pm_hdr_d3d11.{cpp,h}`: SDR to HDR: asks the bridge (`pm_pc_hdr`) for the decision and the curve's numbers and
  hands the core's curve text (`engine/shaders/sdr_curve.hlsli`) to VLC's shader builder; watches the settings and the screen while a film plays,
  and says what the screen is told of the light (HDR10's static metadata, as in MPC-HC).
- `modules/video_output/win32/pm_yuv_d3d11.{cpp,h}`: the film's matrix and range, and their numbers (`logic/picture/out_yuv.h`), for VLC's quad (its own
  tables are gone: BT.2020's green was wrong, full range was taken for limited, 10 bit was scaled as 8), NIS, the driver's scaler and what the bridge is told. A film whose
  colours the driver cannot be told (BT.2020 in the full range) goes through NIS or VLC's quad.
- `modules/video_output/win32/pm_bridge_d3d11.h`: the load of `pm_pushcore.dll` and what both users tell it of the stream and the screen.

## The OpenGL output fork (Linux)

Built from the same VLC 3.0.24 tarball (`modules/video_output/opengl/`), with `pushmpc-vlc-3.0.24-gl.patch`:
- `display.c`: module name `pushmpc_gl` (score 0, chosen with `vout=pushmpc_gl`); it declares only `pushmpc-gl-upscale`
  (`fsr`, default, or `off`) and `pushmpc-gl-sharpness`, and reads VLC's own `gl`, `glconv` and colour options.
- `vout_helper.c`: flat 2D pictures that are upscaled are drawn by VLC's shaders into a source-size texture, then go
  through `pm_glscale` into the window. 360°, stereo and rotated pictures, and downscaling, keep VLC's path.

PushMPC's own files (GPL-3.0-or-later): `modules/video_output/opengl/pm_glscale.{c,h}`: AMD FidelityFX Super Resolution 1
(EASU + RCAS, after AMD's MIT-licensed reference) as GLSL 1.20 / ES 1.00 fragment shaders.
