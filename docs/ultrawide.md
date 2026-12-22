# Ultrawide (21:9 and 32:9) — beta

**English** | [Português (Brasil)](#português-brasil)

The ultrawide sizes are **built in**: choose one in **Render resolution** (launcher or in-game menu); they are
the ones nobody has confirmed in game yet are marked "(beta)" (2560x1080, 1440x1080, 2048x1536 and 2560x1920). Before that they were a **mod**, still available for older versions: the folder
[`extras/mods/Ultrawide`](../extras/mods/Ultrawide)
(install steps in its README). It uses the patch support of mods: a mod folder can carry game patches
(XML files with signatures, in its `patches/` folder), applied while the mod is ticked on the Mods
page. See [MODS.md](MODS.md).

The game's camera has a fixed *horizontal* field of view. Raising the render resolution to an ultrawide
size without touching the camera only crops the 16:9 picture top and bottom, so it looks zoomed in.
Each `Resolution Patch - <width>x<height>` entry fixes that: the picture fills the whole screen, the world keeps
its proportions, and the vertical view is the same as at 16:9.

| Render resolution | Aspect | Status |
|---|---|---|
| 2560 × 1080 | 21:9 | **Tested in game** |
| 3440 × 1440 | 21:9 | **Tested in game** |
| 3840 × 1600 | 21:9 | **Tested in game** |
| 5120 × 1440 | 32:9 | **Tested in game** |
| 5120 × 2160 | 21:9 | **Tested in game** by two players (issue #505); it uses the largest Video Arena the patch can hold (3.98 GiB) |
| 1920 × 1200 | 16:10 | **Tested in game** (taller than 16:9: no field of view change) |
| 2560 × 1600 | 16:10 | **Tested in game** (taller than 16:9: no field of view change) |
| 1280 × 800 | 16:10 | **Tested in game** (the Steam Deck's screen; chosen by default on a Steam Deck) |
| 1280 × 960, 1440 × 1080, 1920 × 1440, 2048 × 1536, 2560 × 1920 | 4:3 | **1280 × 960 and 1920 × 1440 tested** (menu and gameplay: 1280 × 960 on a 5:4 monitor, 1920 × 1440 by a player on a 4:3 CRT, issue #519); the others are not (taller than 16:9, but the game letterboxes on exactly 4:3: the patch avoids that) |
| 1440 × 900 | 16:10 | **Tested in game** |
| 1360 × 768 | 16:9 | **Tested in game** (the shape of the original picture; no aspect ratio or field of view change) |

Every size but 1440x1080, 2048x1536 and 2560x1920 was tested in game: on an RX 6700 XT (Windows 11, reference build `d85c8135…`), and
3440x1440, 5120x1440, 1920x1200 and 2560x1600 also by players in issue #180, 5120x2160 by two players in #505 and 1920x1440 by a player in #519 (thank you!). They stay marked
"(beta)" until a second screen or GPU confirms them: the sizes confirmed in game by players are not marked, so 2560x1080, 1440x1080, 2048x1536 and 2560x1920 still are. **If something looks wrong on yours, please say how it looks**
(an issue): the resolution, your GPU, and whether anything is cropped, stretched or missing at the edges.

### Known limitations (outside 16:9)

They come from the game, which is built for 16:9, and are already known; they will be fixed soon:

- **Start menu**: its darkened background covers only the middle 16:9 area, so the sides stay lighter, and
  Kratos is half covered by the fade. The pause, options and Power Up backgrounds reach the sides.
- **Sizes taller than 16:9**: the menus themselves keep their 16:9 layout in the middle.
- The sides can **flash black for a moment** in the transition from a camera sequence back to gameplay.
- **Startup logo screens** are stretched to the whole screen.
- **Pre-rendered videos** (cutscenes, intros) keep their native 16:9 size, with black bars at the sides.

## Using it

Choose a size in **Render resolution** (launcher, **Home** and **Performance**) or in the in-game menu (Insert or
R3+L2 → Performance → Render resolution). Each one shows its exact size and aspect ratio, for example
`2560 × 1080 · 21:9 (beta)`. Pick one and **PLAY** (in the game menu: "Apply and restart"). The **Engine frame
rate** (60, 100, 120, 144, 180 or 240) is a separate choice that works with any resolution.

**Older versions (before 2.4.0):** put `Ultrawide.zip` (made with `python tools/zip_mod.py extras/mods/Ultrawide`)
or the `Ultrawide` folder in the mods folder; a zip is unpacked by itself when the launcher or the game starts. The
mod's resolutions then show up in Render resolution after the built-in ones. Untick the mod to go back.

What you get:

- The world and the HUD fill the screen; characters keep their proportions. Menus are in the right proportion.
- **Cutscenes keep their borders.** They are pre-rendered 16:9 videos, so they play with black bars at
  the sides (above and below at 16:10). Stretching them to fill the screen would distort the picture, and
  they cannot be re-rendered. The game draws a cutscene in a 16:9 picture in the middle and never clears the
  rest of the screen (at 16:9 there is no rest), so the last game frame used to stay in the bars. While the
  video decoder hands out pictures, the presenter now draws everything outside that picture black
  (`video_core/renderer_vulkan/movie_bars.h`; render sizes within 1% of 16:9 are left alone).
- **The HUD sits at the screen's edges.** Meters, weapon icons, orb, god and hit counters, the tutorial box
  and the side and paired QTE prompts keep their 16:9 distance from the edges (centred prompts stay
  centred), and the pause, options and Power Up backgrounds and the HUD's fades reach the sides. The
  launcher moves them in its copy of `R_UI.WAD`, by record name and original value
  (`launcher-rust/src/runner/hud_layout.rs`; the Log says `HUD layout: 79/79 anchors, ...`); a WAD where
  anything does not match is left as the game's. The layout is adapted from cuesta4's
  [GOW3rehooked](https://github.com/cuesta4/GOW3rehooked) (`src/patches/display_hooks.cpp`). The menus themselves stay 16:9 in the middle (the top and
  bottom at 16:10).
- At 32:9 the field of view is multiplied by 2 horizontally. It is rectilinear, so objects at the very
  edges look stretched, as in any game with a very wide field of view.

## 16:10 (taller than 16:9)

The camera keeps the horizontal view, so on a taller screen the picture simply shows more at the top and
bottom, without distortion. The 2D cameras keep their width too and see `ky = (16/9) / (width/height)` times as
high, so the launcher stretches the fades and the pause, Power Up and title screen backgrounds up and down by
`ky`, and moves the HUD pieces and prompts near the top or bottom out to the taller edges
(`launcher-rust/src/runner/hud_layout.rs`; a centred HUD stays in the 16:9 middle, its fades still reach the
edges). The 16:10 entries therefore only set the resolution and the aspect ratio
(`k = 1`: no field of view change, no caves). 4:3: the game letterboxes its picture to 16:9 when the second aspect float is exactly 4/3 (function at `0x56fc60`), so the 4:3 entries write that float one unit above (`tools/make_ultrawide_patch.py`, `aspect_floats`).

## What it changes (wider than 16:9)

1. The render resolution, as the built-in `Resolution Patch` entries do, and the Video Arena size.
2. The display aspect ratio, two floats in the video mode (`16/9` → `width/height`).
3. The width `t` of the 2D (orthographic) cameras, multiplied by `k = (width/height) / (16/9)` (43/32 at
   3440x1440), in the three places the code reads it. The projection is `x = 2/t`, `y = 2A/t`
   (`A` = aspect ratio), so with the new `A` and `t·k` the HUD, menus and videos keep their 16:9 size. The
   same `t` feeds the culling vectors (two builders). The world camera gets the same `k` from the game hook
   (next section), so its vertical view stays the one of a 16:9 picture and the horizontal one widens.

There is no room for a multiplication in place. Each of the three sites becomes a `jmp` into two chained
15-byte NOP pads between functions ("caves": the first runs the replaced instruction, the second
multiplies by `k` and jumps back), and a seventh pad holds the constant `k`. Every site and pad is found
by a signature (`Pattern`/`At`) like the built-in patches; a build that does not match skips the patch.

## Field of view (`fov_scale`)

`fov_scale` in `spartanport.ini` (percent, 100 to 200, default 100; an older 50 to 95 reads as 100, since below 100 the camera closes in on Kratos; the environment variable `SPARTAN_FOV_SCALE`
overrides it and also takes `1.1`) widens or narrows the world camera at **any** render size, live: the launcher
slider, the overlay (Insert) and the game's own menu change it and the next frame shows it, with no restart.

How: `src/fov_hook.h`. The game builds a view's projection at `0x1cbdf0`; in its perspective branch
`vdivss xmm0, xmm0, [rbp-0xd4]` (image offset `0x1cc0ef`) turns sin/cos of half the angle into `tan(fov/2)`, which
then gives both the projection and the culling extents. The probe replaces that instruction with a jump to a stub
that replays it and multiplies the tangent by a float of the port (`SpartanSettings::fov_world`), refreshed at every
flip as `k × fov_scale / 100`. `k` is the picture's own factor, `max(1, (width/height) / (16/9))`, read once from the
aspect ratio the resolution patch wrote into the game's video mode. The orthographic cameras (HUD, pause, videos,
loading) take the other branch, so they keep their size whatever the field of view.

Why 200 is safe: the stub scales the tangent, never the angle, so no value reaches the 180 degree pole of
`tan`. The game's vertical view is about 32 degrees (`tests/test_camera_vp.cpp`); 200% gives about 60 degrees, about
75 on 21:9 with `k`. The near and far planes are the game's own (the stub touches only the tangent), and the culling
extents come from the same tangent, so nothing at the new edges is culled away. The cost is the extra world drawn:
more GPU work, and places built for the game's narrow view can show their unfinished edges at the sides.

The ultrawide entries therefore divert only three sites (the orthographic width read by the projection and the two
culling builders), all multiplied by the entry's own `k`, so the 2D cameras get the width of the wider picture. Up
to 3.2.x a fourth cave diverted the perspective site above and the launcher multiplied `K` by `fov_scale` before
the start, which resized the HUD and needed a restart. An older patch file that still diverts that site (a
third-party one, or the Ultrawide mod of 3.2.x) makes the hook log `FOV: live unavailable (camera site already patched)` and keeps its own field of
view; on success the log says `FOV: live hook ready (picture k ...)`.

## HUD scale (`hud_scale`)

`hud_scale` in `spartanport.ini` (percent, 50 to 150, default 100) sizes the combat HUD and the button prompts,
which stay in the screen's corners. The launcher slider, the overlay (Insert) and the game's Graphics Settings
change it; it applies on the next start, because the launcher places the HUD in its copy of `R_UI.WAD`
(`launcher-rust/src/runner/hud_layout.rs`): the combat HUD camera (`CAM_HUDCombatCam`) gets a width of
`32 / scale`, the corner pieces move by the difference so they keep their margin (scaled with them), and the
prompts centred near the top and bottom move with the edge. The log says
`HUD layout: ... (hud k ... scale N%)` and, when the scale is not 100, `HUD: F7 hook ready (combat HUD camera,
scaled, mark ...)`: the F7 hook recognises the scaled camera by its own mark.

## Other resolutions

`tools/make_ultrawide_patch.py` writes the entries of the mod (it needs the 6e72 `eboot.bin` and capstone):

```
python tools/make_ultrawide_patch.py path/to/eboot.bin 3840 1080 --mod extras/mods/Ultrawide/patches/Ultrawide.xml
```

The two numbers are the width and the height. A new size is marked "not tested" in the patch note until it
is added to `TESTED_IN_GAME` in the tool. A mod's resolutions are listed by the launcher and the game menu from
its patch file; to make a size built in, also add its entry to `patches/CUSA01623.xml` and its
name to the resolution lists (`scripts/graphics_options.py`, `gpu/shim/spartanport_graphics.h`, `spartanport_overlay.cpp`).

## Reference build addresses

The `Address` attributes the tool writes are addresses in the `6e72…` build. The signatures are what is used.
The built-in entries in `patches/CUSA01623.xml` were rebased to the reference build
(`d85c8135…`); to do the same for a new entry, run with that build's `eboot.bin`, once per size:

```
python tools/make_ultrawide_patch.py --rebase path/to/eboot_d85c.bin 3440 1440 --mod extras/mods/Ultrawide/patches/Ultrawide.xml
```

---

## Português (Brasil)

As resoluções ultrawide são **embutidas**: escolha em **Resolução de renderização** (launcher ou menu do jogo);
as que ninguém confirmou ainda no jogo aparecem com "(beta)" (2560x1080, 1440x1080, 2048x1536 e 2560x1920). Antes eram um **mod**, que continua disponível para versões antigas: a pasta
[`extras/mods/Ultrawide`](../extras/mods/Ultrawide) (o passo a
passo está no README dela). Ele usa o suporte a patches dos mods: uma pasta de mod pode trazer patches de
jogo (arquivos XML com assinaturas, na pasta `patches/`), aplicados enquanto o mod está marcado na página
Mods. Veja [MODS.pt-BR.md](MODS.pt-BR.md).

A câmera do jogo tem campo de visão *horizontal* fixo. Aumentar a resolução para um tamanho ultrawide sem
mexer na câmera só corta a imagem de 16:9 em cima e embaixo, e ela parece com zoom. Cada entrada
`Resolution Patch - <largura>x<altura>` corrige isso: a imagem enche a tela, o mundo mantém as proporções e a
visão vertical é a mesma do 16:9.

**Todas as resoluções, menos 1440x1080, 2048x1536 e 2560x1920, foram testadas no jogo:** numa RX 6700 XT (Windows 11, build de referência
`d85c8135…`), e 3440x1440, 5120x1440, 1920x1200 e 2560x1600 também por jogadores na issue #180, 5120x2160 por dois jogadores no #505 e 1920x1440 por um jogador (CRT 4:3) no #519. Elas continuam
marcadas como "(beta)" até uma segunda tela ou placa confirmar: os tamanhos confirmados por jogadores no jogo não têm a marca, então 2560x1080, 1440x1080, 2048x1536 e 2560x1920 ainda têm; se algo parecer errado na sua, conte numa issue (a
resolução, a placa de vídeo e o que aparece cortado, esticado ou faltando nas bordas). Os tamanhos 16:10
(1920x1200 e 2560x1600): como a câmera mantém o campo horizontal, uma imagem mais alta só mostra mais em cima e
embaixo, então essas entradas mudam apenas a resolução e o aspect ratio. O launcher estica os fades e os fundos da
pausa, do Power Up e da tela de título até as bordas de cima e de baixo e leva até elas as peças do HUD e os
prompts (o HUD centralizado fica no meio 16:9).

**Como usar:** escolha um tamanho em **Resolução de renderização** (launcher, páginas **Início** e
**Desempenho**) ou no menu do jogo (Insert ou R3+L2 → Performance → Render resolution). Cada opção mostra a
resolução exata e a proporção, por exemplo `2560 × 1080 · 21:9 (beta)`. Escolha e clique em **JOGAR**. A **Taxa
de quadros do motor** (60, 100, 120, 144, 180 ou 240) é uma escolha à parte e vale com qualquer resolução. **Versões antigas
(antes da 2.4.0):** coloque o `Ultrawide.zip` (gerado com `python tools/zip_mod.py extras/mods/Ultrawide`) ou a
pasta `Ultrawide` na pasta de mods; o zip é extraído sozinho ao abrir o launcher ou o jogo.

**As cutscenes continuam com bordas:** são vídeos 16:9 pré-renderizados, então tocam com barras pretas dos
lados (em cima e embaixo no 16:10); esticá-los deformaria a imagem. O jogo desenha a cutscene num quadro 16:9
no meio e nunca limpa o resto da tela, então o último frame do jogo ficava nas barras; enquanto o decodificador
de vídeo entrega quadros, o presenter agora pinta de preto tudo fora desse quadro. **Os menus são 16:9:** o
fundo escurecido de um menu não chega aos lados (nem em cima e embaixo no 16:10). No 32:9 o campo de visão horizontal fica multiplicado por 2, e
objetos nas bordas extremas parecem esticados.

**Limitações conhecidas (fora do 16:9),** que vêm do próprio jogo, feito para 16:9; já são conhecidas e serão
corrigidas em breve: o fundo escurecido do menu inicial cobre só a área 16:9 do meio (os lados ficam mais claros);
nos tamanhos mais altos que 16:9, os menus em si ficam no layout 16:9 do meio; as laterais podem piscar em preto por um instante na transição
de uma sequência de câmera para o gameplay; as telas de logo da abertura ficam esticadas; e os vídeos
pré-renderizados mantêm o tamanho 16:9 com barras pretas.
