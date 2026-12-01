# RenoDX (ported code)

SpartanPort's native HDR (docs/HDR.md) contains GLSL ports of functions from RenoDX's shader library:

- Source: https://github.com/clshortfuse/renodx, `src/shaders`, commit `bfdb52d3c75a943690ab8eb9e6716bc2ed509492`
  (2026-11-11).
- License: MIT, Copyright (c) 2025 Carlos Lopez Jr. (`LICENSE` in this folder), compatible with
  SpartanPort's GPL-2.0-or-later. The notice must stay with the ported code.
- Ported code: `gpu/shadps4/video_core/host_shaders/hdr/renodx.glsl` (and the steps built on it in
  `post_process.frag`, `hdr_scene.comp` and `hdr_video.comp`). Each function keeps RenoDX's name and
  says which RenoDX file it comes from.

No RenoDX file is vendored here, and no game code: the ported functions are RenoDX's own.
