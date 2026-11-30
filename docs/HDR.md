# Native HDR

With HDR output on (launcher and Windows), SpartanPort normally shows the game's SDR picture expanded to
HDR10 (`post_process.frag`, hdr 2). **Native HDR** (Image page, HDR section; ini key `hdr_native`, env
`SPARTAN_HDR_NATIVE`; applies on restart) instead keeps the highlights the game computes but its 8-bit
targets cut off at white: fire, sky, magic, light shafts. White and everything below look as in SDR.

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

2. **The colour grade** (`hdr_lut_grade.comp`). The game grades its finished frame with a 32x32x32 LUT
   (program `a8c2265fd27a6203`). A LUT ends at 1.0, so the game's pass would clip every highlight back to
   the LUT's white. Before that draw, the scene it samples is saved and clamped to 0..1, so the LUT is
   indexed with exactly what the 8-bit image held. After the draw, RenoDX's `ComputeUntonemappedGraded`
   moves the LUT's grade onto the unclipped scene: within 0..1 the result is the LUT's colour; above white
   it is the graded colour plus the luminance the clip removed, with the graded colour's hue.

3. **The display pass** (`post_process.frag`, hdr 3, `native_hdr10()`), on the display buffer's proxy:
   - decode with the 2.2 power of a PC monitor, sign kept (RenoDX's gamma-2.2 correction), so mid tones
     look as on an SDR display;
   - above white, luminance rolls off towards the peak (RenoDX's `ExponentialRollOff`; "Vanilla+"), one
     factor per pixel, so hue and saturation stay; white and below are untouched;
   - to Rec.2020, RenoDX's gamut compression and clamp of the brightest channel to the peak, then PQ.

   "HDR brightness" is the nits of the game's white (and of the HUD, which is part of the picture), "HDR
   peak brightness" the display's peak. "Match Windows HDR settings" fills both as for the SDR expansion.
   The picture controls (brightness, contrast, gamma) work on a clipped SDR value, so they do not apply.

Nothing in it replaces or ships game shader code: the targets are chosen by program hash, the encode is
part of the recompiler's export, and the two passes above are SpartanPort's own (with RenoDX's maths,
credited in the shaders).

## Limits

- **Upscalers and reduced render sizes.** They redirect the same images, so the float targets stay off
  (the menu shows a line); the picture then goes through the same display pass with highlights at white.
- **Screenshots** (F12) are SDR PNGs: white is white, and highlights above it clip.
- **Prerendered videos** are SDR and are shown as such (white at "HDR brightness").
- `SPARTAN_HDR_FLOAT_TARGETS=0` keeps the 8-bit targets with the native display pass, for comparison.

## Credits

The display steps and the grade follow [RenoDX](https://github.com/clshortfuse/renodx) (MIT) by
clshortfuse and contributors: `SwapChainPass`, `ExponentialRollOff`, `GamutCompress`,
`ComputeUntonemappedGraded` / `UpgradeToneMap`, `HueOKLab`. The GLSL ports were checked against RenoDX's
own HLSL, compiled for the CPU: the display pass within 8e-6 of a PQ code value (a 10-bit step is 1e-3),
the grade within 4e-6 of an sRGB value (an 8-bit step is 4e-3).
