# Native HDR

With HDR output on (launcher and Windows), SpartanPort normally shows the game's SDR picture expanded to
HDR10 (`post_process.frag`, hdr 2). **Native HDR** keeps the highlights the game computes but its 8-bit
targets cut off at white (fire, sky, magic, light shafts), with RenoDX's **Vanilla+** tone mapping: the
game's own tone curve without its SDR clip, rolled off to the display's peak. White and everything below
look as in SDR.

Turn HDR on with **Allow HDR output** on the launcher's **Graphics** page. Every HDR option is in the F1
menu, **Display** tab, under **HDR output**. Native HDR is switched there (ini `hdr_native`, env
`SPARTAN_HDR_NATIVE`, off by default, applies on restart).

## HDR output (F1 menu, Display tab)

| Setting | ini key | Default | What it does |
|---|---|---|---|
| Native HDR | `hdr_native` | off | Native HDR instead of the SDR expansion (restart). |
| Match Windows HDR settings | `hdr_auto` | on | HDR brightness and UI Brightness follow Windows' SDR content brightness, peak the display's peak. Windows' values are read once at start, so turning it on (or changing them in Windows) applies on restart; turning it off frees the sliders at once, starting from Windows' values. A value Windows does not report stays on its slider. |
| HDR peak brightness | `hdr_peak` | 1000 | Where the highlights roll off to (RenoDX's Peak Brightness). |
| HDR brightness | `hdr_paper_white` | 200 | The game's white in nits (RenoDX's Game Brightness). |
| UI Brightness | `hdr_ToneMapUINits` | 200 | The HUD's white in nits. |
| Gamma Correction | `hdr_ToneMapGammaCorrection` | 2.2 | Off, 2.2 or BT.1886 (2.4): the display EOTF emulated. |
| Scene Grading: Strength | `hdr_SceneGradeStrength` | 100 | How much of the game's colour grade (its LUT) applies. |
| Color Grading: Exposure, Highlights, Shadows, Contrast, Saturation | `hdr_ColorGrade*` | neutral | RenoDX's colour grading. |
| Video Upscaling | `hdr_VideoUpscaling` | Original | The 1080p videos: the game's bilinear stretch, Lanczos-2 or FSR 1 (EASU). Works in SDR too. |
| Video AutoHDR | `hdr_VideoAutoHDR` | off | RenoDX's UpscaleVideoPass on the SDR videos. |
| Video Brightness | `hdr_ToneMapVideoNits` | 500 | AutoHDR's peak for the videos. |

The keys, labels, ranges, defaults and parse rules of the RenoDX settings are RenoDX's own
(`gpu/shim/spartanport_hdr_settings.h`). RenoDRT's own controls (scaling, working colour space, hue
processor, white clip, hue correction, highlight saturation, blowout, flare) do nothing for Vanilla+ and
are not offered. The defaults are the existing HDR output's (200 and 1000 nits) and RenoDX's for the rest; the
RenoDX mod this comes from used 203 nits for Game and UI Brightness. "Reset" sets every RenoDX setting back to its default, keeping the two brightness sliders.

Changing any of these is a value the passes read; nothing is recompiled, so no setting causes a stutter.

## How it works

1. **Float scene targets** (`gpu/shim/spartanport_hdr_targets.{h,cpp}`, `SceneTargets` in
   `vk_scene_resolution.cpp`). The scene resolve, the frame copy and the motion-blur write-back tag the
   images they draw into by their GCN program hashes, which are the same on every GPU and driver. From
   then on draws into those images go to an RGBA16F proxy of the same size. The proxy holds what the
   8-bit image would hold, sRGB-encoded, but nothing clips it at 1.0:
   - through a UNORM colour buffer the game writes encoded values itself;
   - through an sRGB colour buffer the recompiler's export encodes them (`PsColorBuffer::hdr_encode`,
     `ApplyLinearToGamma`), as the hardware would for the 8-bit image, with the curve continued above 1.0.

   A pass that reads one of these images samples the proxy (UNORM views only; an sRGB view would decode,
   so it gets the 8-bit image). A pass that draws into the image it samples gets a snapshot of the proxy.
   When a pass needs the 8-bit image (CPU readback, copies, an sRGB view), the proxy is written back to
   it; when an 8-bit write follows, the proxy is refilled from the image and that frame's highlights clip
   (counted and logged once a minute as `HDR: float scene targets clipped ...`).

2. **The colour grade** (`hdr_scene.comp` modes 0 and 1). The game grades its finished frame with a
   32x32x32 LUT (program `a8c2265fd27a6203`). A LUT ends at 1.0, so the game's pass would clip every
   highlight back to the LUT's white. Before that draw, the scene it samples gets the player's colour
   grading (RenoDX's `UserColorGrading`; untouched at the defaults), is saved, and is clamped to 0..1, so
   the LUT is indexed with exactly what the 8-bit image would hold. After the draw, RenoDX's
   `ComputeUntonemappedGraded` moves the LUT's grade onto the unclipped scene, by Scene Grading Strength:
   within 0..1 at full strength the result is the LUT's colour; above white it is the graded colour plus
   the luminance the clip removed, with the graded colour's hue.

3. **UI Brightness** (`hdr_scene.comp` mode 2). The game copies its finished scene into the display buffer
   (program `6d2dc8a47f6d9c23`) and then draws the HUD over it. Right after the copy, RenoDX's
   `RenderIntermediatePass` scales the scene from Game to UI Brightness units, so the display pass can show
   the scene at HDR brightness and the HUD at UI Brightness.

4. **The display pass** (`post_process.frag`, hdr 3, `native_hdr10()`), on the display buffer's proxy:
   - sRGB decode and the selected gamma correction (2.2 by default: mid tones as on a PC monitor);
   - above the scene's white, luminance rolls off towards the peak (RenoDX's `ExponentialRollOff`;
     Vanilla+), one factor per pixel, so hue and saturation stay; white and below are untouched;
   - to Rec.2020, RenoDX's gamut compression and clamp of the brightest channel to the peak, then PQ.

   The Display tab's picture controls (brightness, contrast, saturation, gamma) work on a clipped SDR value, so they do
   not apply with Native HDR.

5. **The prerendered videos** (`hdr_video.comp`, `SceneTargets::VideoFrame`). The game converts each video
   frame from YUV to a 1920x1080 RGBA8 image (program `c4ac8e54`) and stretches it over the scene with a
   general textured-quad shader. The rasterizer tags the conversion's target; when a video option is on,
   a draw that samples a tagged image samples this pass's output instead: the frame filtered to the size
   the quad draws into (Lanczos-2 clamped to the nearest 2x2 texels, or FSR 1 EASU, both on the encoded
   values as FSR 1 asks for), then, into a float scene target, RenoDX's `UpscaleVideoPass` with its peak at
   Video Brightness. Every other draw of that shader is untouched.

Nothing in it replaces or ships game shader code: the targets and passes are chosen by program hash, the
encode is part of the recompiler's export, and the passes above are SpartanPort's own code built on
RenoDX's maths (credited in the shaders, licence below).

## Compared with the RenoDX mod this comes from

This is the shader-independent form of a RenoDX mod for this game that replaced the game's shaders
(GPU-specific, and game code, so not for this repository). At the default settings the maths is the same, and an in-game
comparison with the mod's Vanilla+ looked very close. Two things differ:

- The colour grading sliders act once on the finished scene before the game's LUT, rather than in each of
  the game's tone-map draws, so effects the game adds after its tone map (fire sprites, bloom) are graded
  too. At their defaults they change nothing.
- Only Vanilla+ is offered: Vanilla, RenoDRT and Psycho needed the replaced tone-map shaders.

## Limits

- **Upscalers and reduced render sizes.** They redirect the same images, so the float targets stay off
  (HDR output shows a line); the picture then goes through the same display pass with highlights at
  white, and the HUD at HDR brightness.
- **Screenshots** (F12) are SDR PNGs: white is white, and highlights above it clip.
- **Video Upscaling** assumes the video quad covers the image it draws into, as it does in this game
  (it fills the screen); the output size is limited to 1x to 4x the frame.
- `SPARTAN_HDR_FLOAT_TARGETS=0` keeps the 8-bit targets with the native display pass, for comparison.
- The HDR texts are translated like the rest of the F1 menu.

## Credits

The tone mapping, colour grading, grade upgrade, intermediate pass, gamut compression and video AutoHDR
follow [RenoDX](https://github.com/clshortfuse/renodx) by Carlos Lopez Jr. (clshortfuse) and contributors,
MIT licence (`gpu/third_party/renodx/LICENSE`; ported code in
`gpu/shadps4/video_core/host_shaders/hdr/renodx.glsl`, each function named after its RenoDX source).
Video upscaling uses AMD FidelityFX FSR 1 (MIT), already in SpartanPort.

The GLSL ports were checked against RenoDX's own HLSL compiled for the CPU, on random colours:

| Port | Max difference |
|---|---|
| Display pass (Vanilla+, gamma off / 2.2 / BT.1886, Game = and != UI) | 8e-6 of a PQ value (a 10-bit step is 1e-3) |
| ComputeUntonemappedGraded, strength 0 / 0.4 / 1 | 2.4e-6 (sRGB-encoded) |
| UserColorGrading | 6e-5 (relative 8e-5) |
| RenderIntermediatePass | 3.8e-6 |
| UpscaleVideoPass | 2.3e-6 |
