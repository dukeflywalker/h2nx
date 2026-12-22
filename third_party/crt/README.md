# CRT styles: shader sources

The RetroArch shader presets behind the CRT styles on the h2nx Settings page.
`scripts/crt_bake.py` turns them into the pack the renderer links in;
`nx/vk/crt_chain.c` runs them. `styles.txt` lists the styles. Only the files
the styles reach are here (`python3 scripts/crt_bake.py --root third_party/crt
--list-files`), unchanged, and crt-royale's own `LICENSE.TXT`.

## Where they come from

| Folder | Origin | Version |
| --- | --- | --- |
| `shaders_slang/` | [libretro/slang-shaders](https://github.com/libretro/slang-shaders) | commit `3f4b8a3570d77de3f954effe053f62e855350885` (2026-12-13) |

Six styles were taken out after they were timed on the console: each left the
game too little of its frame to hold 30. Their files went with them: the Retro
Crisis GDV-NTSC presets (S-Video and Composite), Guest Advanced, Guest Fast,
Lottes and Consumer.

## Licences

Each file's own notice is the authority. In summary:

| Shaders | Authors | Licence |
| --- | --- | --- |
| `crt/shaders/crt-geom.slang` | cgwg, Themaister, DOLLS | GPL-2.0-or-later |
| `crt/shaders/crt-royale/`, `blurs/shaders/royale/` | TroggleMonkey | GPL-2.0-or-later |
| `crt/shaders/zfast_crt/` | Greg Hogan (SoltanGris42), Jose Linares (Dogway) | GPL-2.0-or-later |
| `crt/shaders/crt-nobody.slang` | Hyllian | MIT |
| `crt/shaders/newpixie/` | Mattias Gustavsson | MIT or public domain, the reader's choice |
| `include/` | libretro | as each file says |

All of these can be carried by h2nx, which is GPL-3.0.

These files carry no notice of their own. Where their licence comes from
(looked up at the sources, 2026-12-22):

- In `crt/shaders/crt-royale/`: `user-settings.h`, `src/user-cgp-constants.h`,
  `src/crt-royale-bloom-approx.slang`, `src/crt-royale-geometry-aa-last-pass.slang`,
  `src/crt-royale-scanlines-horizontal-apply-mask.slang` and the six mask
  textures (`TileableLinear*.png`). crt-royale is published with one licence for
  its folder, `LICENSE.TXT` (GPL-2.0), and its files with a notice say version 2
  or any later one. Its README calls the mask textures its author's own
  ("textures I've made").
- `crt/shaders/newpixie/crtframe.png`: Mattias Gustavsson's TV frame picture.
  The author publishes it in `source/crt_frame.h` of
  [crtview](https://github.com/mattiasgustavsson/crtview) as MIT or public
  domain, the reader's choice. Compared with that copy, the transparency is
  identical and the greys differ by 9 of 255 at most. The Newpixie style loads
  it but does not show it (`use_frame` is 0).
- `include/compat_macros.inc`: 28 one-line macros giving HLSL names to GLSL
  functions, added by libretro with its port of crt-royale (slang-shaders commit
  `760d334b5`) and used here by crt-royale only. Taken as part of that port,
  GPL-2.0-or-later; it does not say so itself.

## How they are read

How presets and shaders are read and run follows
[librashader](https://github.com/SnowflakePowered/librashader) 0.12.1
(MPL-2.0 OR GPL-3.0-only), the behaviour reference. No librashader code is in
h2nx; it is used on the PC only, to check our output against its own.
