# The Direct3D 11 output fork: what comes from VLC

The fork is built from VideoLAN's VLC **3.0.24** release (https://download.videolan.org/pub/videolan/vlc/3.0.24/,
LGPL-2.1-or-later). Its sources are not kept in this repository: `fetch-vlc-sources.sh` downloads the release tarball
(SHA-256 checked), extracts the files the output needs below `modules/` at their upstream paths, and applies
`pushmpc-vlc-3.0.24.patch`.

PushMPC's changes (the patch, marked "PushMPC" in the code):
- `video_output/win32/direct3d11.c`: module name `pushmpc_d3d11` (score 0, chosen with `vout=pushmpc_d3d11`), its own
  option names (`pushmpc-d3d11-*`), upscale modes `nis`, `anime` (pushcore's upscaler for every picture, NIS for
  one it does not bring in time) and `auto` (the driver's Super Resolution where a test picture shows that it draws, else NIS, with pushcore's anime upscaler while the picture
  is measured as drawn animation), all three left out while Upscaling, or PushMPC as a whole, stands on Off in PushMPC's settings (`PushUpscaleMode`); `Prepare` hands each picture to pushcore before it takes the context lock.
- `video_output/win32/direct3d11.c`, `d3d11_shaders.{c,h}`, `d3d11_quad.c`: an SDR video on an HDR screen goes through PushMPC's curve in VLC's own
  pixel shader (option `pushmpc-d3d11-hdr` on `auto`; any other word keeps VLC's behaviour). `PushAgain` switches it in the running output when
  the screen's HDR, the window's screen or a setting changed; the open and it share `SwapChainFormat`, `SetupHdrStage` (RTX Video HDR),
  `CreatePixelShaders` and `SetupPicQuad`, and `InitScaleProcessor` where the scaler has to be another one. VLC keeps this output for the next film of the
  same size and chroma and tells it none of that film's colours: `PushFilm` asks the decoder for them before each new picture (`PM_FilmOf`) and has the
  output switched. A scaler that fails at three pictures in a row gives way: the driver's to NIS, NIS to none (`PushScalerFailed`). `Prepare` gives the device lock back where the scaler or RTX Video HDR fails (VLC's own keeps it).
- `video_output/win32/d3d11_scaler.{cpp,h}`: a NIS path next to the video processor's (RGB10A2 output for 10-bit
  sources), and pushcore's picture drawn into either scaler's output.

PushMPC's own files (GPL-3.0-or-later):
- `modules/video_output/win32/pm_nis_d3d11.{cpp,h}`: NVIDIA Image Scaling 1.0.3 (MIT, `routes/vapoursynth/third_party/nis`) on the
  decoder's textures, in compute shaders.
- `modules/video_output/win32/pm_pcsr_d3d11.{cpp,h}`: pushcore's upscaler through `pm_pushcore.dll` (loaded at run time
  from the plugin's folder): the decoder's texture slices in on the output's own device, pushcore's picture at the
  screen size out, drawn into the scaler's window-size texture at its own bit depth. Its decisions are in
  `routes/vlc/pushcore_bridge/pm_pcsr_core.h`: Auto measures the picture (ContentDetect, without pushcore) and runs the
  anime upscaler only on drawn animation, switched at most once per 30 s as in the Kodi add-on. While
  PushMPC's filter has pushcore (added pictures, grain removal), its graph enlarges too, by the one plan of that stream: the output says which size it
  draws, and the enlarged pictures come on the textures of the film's own (`routes/vlc/pushcore_bridge/pm_enlarged.h`). While no filter has it, the output opens it. The scaler draws every picture pushcore does not deliver in time. Not used for
  SD (BT.601) sources, nor for HDR sources in Auto.
- `modules/video_output/win32/pm_hdr_d3d11.{cpp,h}`: SDR to HDR: asks the bridge (`pm_pc_hdr`) for the decision and the curve's numbers and
  hands the core's curve text (`engine/shaders/sdr_curve.hlsli`) to VLC's shader builder; mixes VLC's subtitles with that film, and with one RTX Video HDR made, as the ordinary picture does
  (they are drawn into a picture of their own, and one last pass lays it over the film: `PM_HdrOver`, `PM_HdrLay`); watches the settings and the screen while a film plays
  (on a screen of another size `PushUpscaler` gives that size to pushcore's upscaler, which keeps what it measured of the film),
  and says what the screen is told of the light (HDR10's static metadata, as in MPC-HC).
- `modules/video_output/win32/pm_vision_d3d11.{cpp,h}`: Colour vision assist (`logic/picture/colour_vision.h`): the last step of the pixel shader every picture of the film goes through
  (`d3d11_shaders.c`, `display_info_t.pm_vision`), whoever made or enlarged it; what VLC lays over the film keeps its colours. A change of the setting is taken in the running output (`PushAgain`).
- `routes/vlc/src/pm_film.{c,h}`: the film that plays now, asked of VLC's own decoder (`PM_FilmOf`), for the output and for the filter.
- `modules/video_output/win32/pm_again_d3d11.{cpp,h}`: the film goes on after the graphics device was lost: the output asks the film's input for VLC's own restart of the
  video track (`INPUT_RESTART_ES`), which closes the decoder and the output on that device and opens both on a new one; all else in the film goes on.
- `modules/video_output/win32/pm_shaders_d3d11.{cpp,h}`: a shader's text is compiled once in a process (`platform/gpu/shader_kept.h`), so a change-over in the film does not compile it again.
- `modules/video_output/win32/pm_yuv_d3d11.{cpp,h}`: the film's matrix and range, and their numbers (`logic/picture/out_yuv.h`), for VLC's quad (its own
  tables are gone: BT.2020's green was wrong, full range was taken for limited, 10 bit was scaled as 8), NIS, the driver's scaler and what the bridge is told. A film whose
  colours the driver cannot be told (BT.2020 in the full range) goes through NIS or VLC's quad.
- `modules/video_output/win32/pm_bridge_d3d11.h`: the load of `pm_pushcore.dll` and what both users tell it of the stream and the screen.

## The OpenGL output fork (Linux, macOS)

Built from the same VLC 3.0.24 tarball (`modules/video_output/opengl/`), with `pushmpc-vlc-3.0.24-gl.patch`:
- `display.c`: module name `pushmpc_gl` (score 0, chosen with `vout=pushmpc_gl`); it declares only `pushmpc-gl-upscale`
  (`fsr`, default, or `off`) and `pushmpc-gl-sharpness`, and reads VLC's own `gl`, `glconv` and colour options.
- `vout_helper.c`: flat 2D pictures that are upscaled are drawn by VLC's shaders into a source-size texture, then go
  through `pm_glscale` into the window. 360°, stereo and rotated pictures, and downscaling, keep VLC's path. So does every picture while
  Upscaling stands on Off in PushMPC's settings (`pm_gluser`), whatever `pushmpc-gl-upscale` says. VLC draws the same picture again every 80 ms when no new one comes, as in a pause: one with the
  date, the pixels, the place and the settings of the one before (`pm_glpass.h`, `pm_gldrawn`) is shown from a texture, not enlarged or given its HDR curve again; subtitles are drawn over it as ever.

- `vout_helper.c`, `vout_helper.h`: an ordinary film shown in HDR (`pm_glhdr`), for an output that hands its screen float pictures: VLC's
  draw and FSR go into a picture of the window's size, VLC's subtitles into another, and the curve makes a picture of half floats of both, mixed as the ordinary picture
  mixes them. The patch only tells `pm_glhdr` that a film opens, a picture is prepared and drawn, subtitles come, and it ends; what is known and decided stands there. An output that never
  names its screen (`PM_GlHdrScreen`; Linux) has no HDR. Colour vision assist goes the same way in every output: the film is drawn into a picture of its own and goes from there into the
  window before VLC's subtitles, or, shown in HDR, has the assist at the end of the curve's own pass.

On macOS the same `vout_helper.c` stands behind VLC's `macosx.m` (`pushmpc-vlc-3.0.24-macosx.patch`, module `pushmpc_macosx`). While a film is shown in HDR a
layer lies over VLC's view (`pm_layer_macosx`) and the view hands nothing to the screen; without HDR the view does all, as in VLC.
When it opens, VLC's output names the film's size as the window's, over the size the view itself has just named; ours lets the view name its own, last.

PushMPC's own files (GPL-3.0-or-later): `modules/video_output/opengl/pm_glscale.{c,h}`: AMD FidelityFX Super Resolution 1
(EASU + RCAS, after AMD's MIT-licensed reference) as GLSL 1.20 / ES 1.00 fragment shaders; `pm_glpass.{c,h}`: framebuffers and programs for such steps;
`pm_glpace.{cpp,h}`: enlarging waits until the window's size stands still, and is left out where it is too slow for the film (`logic/auto/step/film.h`);
`pm_glturn.{cpp,h}`: on macOS the thread that draws lets the one that moves the window have the OpenGL context first;
`pm_gluser.{cpp,h}`: the user's settings (the route `vlc_gl`), read every 2 seconds while the output is open; `pm_glhdr.{cpp,h}`: SDR to HDR, with the core's
curve (`engine/shaders/sdr_curve.hlsli`, spelled as GLSL 1.20 by `cmake/shared_glsl.cmake` in the build) and the limiter of `logic/hdr/sdr_curve.h`;
`pm_glvision.{cpp,h}`: Colour vision assist (`logic/picture/colour_vision.h`, its rule from `engine/shaders/colour_vision.hlsli` by the same way).
`modules/video_output/pm_layer_macosx.{m,h}`, `pm_layer_place.h`: the layer on macOS, and where a picture stands on it while the window changes its size. How one takes a view's place was learned from VLC's `caopengllayer.m` (LGPL-2.1+) and from what IINA 1.5.2 ships
(GPL-3.0); no line of either is copied.
