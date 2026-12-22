# The h2nx Settings picture

The hologram handheld that fades in on the main menu's Settings screen when
h2nx Settings is highlighted, where Player Profiles shows its soldier and Game
Variants its skull. It is h2nx's own work, under h2nx's licence (GPL-3.0): a
handheld of our own design, not a copy of any real console or controller, and
no Nintendo or Microsoft art or logo.

| File | What it is |
| --- | --- |
| `model.py` | The Blender scene: the model, the see-through blue material, the camera, and the label anchors it writes beside the render |
| `overlay.py` | The guide lines and labels (720 / 60 / A-B / LANG), as SVG, from those anchors |
| `settings-picture-full.png` | The picture: the render with its labels, 1119x719 |
| `settings-picture.png` | The same picture at 512x512, which the build turns into the game's texture (`scripts/picture_bake.py`) |

The game stretches the 512x512 texture back to the picture's own shape on
screen (nx/src/h2nx_menu.c), so the square is squashed on purpose.

## Making it again

With Blender 5.3 and ImageMagick 7:

```bash
blender -b --factory-startup --python-exit-code 1 -P model.py -- render 900 64
python3 overlay.py render.json labels.svg
magick -background none -density 96 labels.svg labels.png
magick labels.png render.png -geometry +70+0 -compose over -composite -trim +repage -bordercolor none -border 10 settings-picture-full.png
magick settings-picture-full.png -filter Lanczos -resize '512x512!' -depth 8 PNG32:settings-picture.png
```

The render takes 900 px and a sample count (64 here; the committed picture's
count was not recorded, and the look is the same from 32 up).
