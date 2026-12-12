# The tube TV look (experimental)

**This is off by default.** It's accurate, but it also makes the picture duller, so it's shelved until it looks better than the plain picture. To try it, add `H2NX_TUBE=1` to your [settings file](PLAYING.md#settings).

![Metropolis with the tube TV look](images/tube-tv.jpg)

Halo 2 came out in 2004, when nearly everyone played it on a tube TV. The game has hard, jagged edges that the TV was expected to hide, and **Halo 2 even asks for it**. When it starts, it turns on the Xbox's "soft display" filter and sets the flicker filter to 3. (The Xbox normally starts at 5 of 5, with the soft filter off.)

h2nx recreates what happened next:

| Step | What it does | Based on |
| --- | --- | --- |
| The Xbox's video chip | Blends each line with the ones above and below. This hides the jagged edges | [The chip's manual](https://static.datasheets.com/doc/8651488-conexant-cx25871-ds.pdf), filter level 3 |
| The cable and the TV | Blurs color more than brightness | How TVs of the time decoded color |
| The tube's light | Deeper contrast, without losing the shadows | [ITU-R BT.1886](https://www.itu.int/rec/R-REC-BT.1886), made from measured tubes |
| The glass | A soft glow around bright things | [Flynn and Badano, 1999](https://pmc.ncbi.nlm.nih.gov/articles/PMC3452495), who measured it |
| The dots | Barely visible, because from a couch you could hardly see them | A 27-inch TV's 0.75 mm stripes |

There are no dark scanlines. The Xbox fills every line of a normal TV, so there were no gaps to see.

**Handheld** gets all of it. **Docked**, the game draws at up to 1080p and keeps only the light and the glow, because on a big screen the rest looked blurry.

**What's a guess:** how strong the soft filter was, and how wide the tube's beam was. If you have an Xbox and a tube TV, a photo of Halo 2 on it would help a lot.

The code is `tube_record` in [vkr.c](../nx/vk/vkr.c) and the `tube` files in [shaders](../nx/vk/shaders).
