# Local changes to gpu/third_party/fsr-vulkan

The submodule points at upstream FireBurn/FSR-Vulkan (`c64f093`). `build.sh` applies the
patches here to its working tree when they are not applied yet:

- `0001-...`: `SPARTAN_FSR4_PROFILE` (GPU time per FSR 4 pass) and `SPARTAN_FSR4_STATS` (driver
  statistics of each pass) in the FSR 4 v07 provider.
- `0002-...`: `#include <mutex>` in the FFX Vulkan backend; libc++ (the Windows MSYS2 CLANG64
  build) does not include it transitively.
- `0003-...`: the rest of the standard includes the FFX 1.1.4 SDK relies on being pulled in
  transitively by libstdc++ but not by libc++ / MinGW: `<cstdlib>` for `_countof`, `<wchar.h>`
  for `swprintf_s`, `<cmath>` for `log2` and `<new>` for placement new.
- `0004-...`: frame generation (3.1.6 FI/OF) frees what each frame stages. The context never tagged
  the bridge's frame (`BridgeBeginFrame`) nor retired it (`BridgeRetireFrame`), so every constant
  buffer and descriptor pool it made lived on and the lookups grew each frame. Retired ones are now
  reused: constant buffers stay mapped and descriptor sets are rewritten in place.
- `0005-...`: frame interpolation at any moment between two real frames, for 3x and 4x frame
  generation. AMD's shaders only make the midpoint. A context created with `multiFrame` takes an
  `interpolationFactor` per dispatch and several dispatches per frame (`moreDispatchesFollow`), and
  uses its own copy of the five passes that read the factor
  (`ffx_vk_fsr3_3_1_6_multiframe_embedded_spirv.h`). 2x keeps the original modules. To make the
  header again: `DXC_BIN=... FSR3_316_MULTI_FRAME=1 tools/generate_fsr3_3_1_6_framegen_spirv.sh DIR`
  (made with DXC 1.9.0.5512, `FSR3_316_ALLOW_UNPINNED_DXC=1`).
