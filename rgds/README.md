# wipEout on the RG DS Plus

A build of phoboslab's [wipeout-rewrite](https://github.com/phoboslab/wipeout-rewrite) for the Anbernic RG DS Plus
running [BananaOS](https://github.com/Bananalinux/BananaLinux), as a Ports entry. The game runs on the top screen at
1024x768 with OpenGL ES 3; the bottom screen shows the music, laid out like the [3DS version](../src/n3ds/README.md).
**No game data is included.**

- `src/platform_rgds.c`: SDL 3 on KMSDRM, GLES 3, ALSA. The bottom screen is driven directly through KMS on SDL's own
  DRM device and redrawn only when something on it changes. Touch is read from the touch screen's input device.
- `src/rgds/music_panel.c`: the music page: track number, time, song and artist, and PREV / RANDOM / NEXT. Tapping
  RANDOM switches it to REPEAT. A pick or REPEAT lasts one race (a restart keeps it); otherwise every race starts on a
  random song different from the last.
- `src/render_gl.c`: a GLES 3 path for the existing OpenGL renderer, and the drawing of the bottom page.

## Speed

Measured on the handheld with the game's own frame log, in races with the music page showing: 60 frames a second, the
worst frame 16.9 ms, apart from short stalls while loading. The music page was checked with taps sent by a script and
with screen captures. It has not been played from start to finish.

## Build and install

You need Docker. It has only been built on a Mac.

```sh
git clone -b rgds https://github.com/KClough/wipeout-rewrite.git
cd wipeout-rewrite
rgds/build.sh
```

Then copy what is in `rgds/out/ports/` to `roms/ports/` on the card. The game data goes in `roms/ports/Wip/wipeout/`,
laid out as in the [3DS instructions](../src/n3ds/README.md#running-it) (the PlayStation disc's `WIPEOUT` folder, four
files from the PC version, and optionally the music as `music/track01.qoa` and so on). The PortMaster WipEout port uses
the same folder, so its data can stay; this launcher replaces its `Wipeout.sh`. Settings and records are kept in
`/data/home/.local/share/phoboslab/wipeout/`, as with that port. If the game is not in Ports, restart the handheld.

An empty file `single-screen` in `Wip/` turns the bottom screen off. Hold Select and Start to quit.

## License

wipeout-rewrite has no license; see the [License section](../README.md#license) of its README, which also asks that the
source is not used commercially. The code written for this build is under the same [MIT license](../src/n3ds/LICENSE)
as the 3DS port's.
