# wipEout on the RG DS Plus

<p>
  <img src="https://img.shields.io/badge/tested%20on-RG%20DS%20Plus%20only-ffce5f?labelColor=1f3b47" alt="Tested only on the Anbernic RG DS Plus">
  <a href="https://github.com/Bananalinux/BananaLinux"><img src="https://img.shields.io/badge/BananaOS-tested%20on%200.8-ffce5f?labelColor=1f3b47" alt="Tested on BananaOS 0.8"></a>
  <a href="https://github.com/KClough/wipeout-rewrite/releases/tag/rgds-v0.2.0"><img src="https://img.shields.io/badge/download-rgds--v0.2.0-ffce5f?labelColor=1f3b47" alt="Download RG DS Plus v0.2.0"></a>
  <a href="https://github.com/KClough/wipeout-rewrite/releases/tag/rgds-v0.2.0"><img src="https://img.shields.io/github/downloads/KClough/wipeout-rewrite/rgds-v0.2.0/total?label=downloads&labelColor=1f3b47&color=ffce5f" alt="Downloads of the RG DS Plus release"></a>
  <img src="https://img.shields.io/badge/status-work%20in%20progress-ffce5f?labelColor=1f3b47" alt="Work in progress">
  <a href="../src/n3ds/LICENSE"><img src="https://img.shields.io/badge/license-MIT%20(port%20code)-ffce5f?labelColor=1f3b47" alt="License: MIT for the port code"></a>
</p>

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

## Download

Get `wipeout-rgds-v0.2.0.zip` from the [RG DS Plus release](https://github.com/KClough/wipeout-rewrite/releases/tag/rgds-v0.2.0)
and unzip it into the top folder of the SD card that holds BananaOS (the one with the `roms` folder in it). It holds no
game data. If the game is not in Ports, restart the handheld.

## The game data

The first start finds the data in this order:

1. `roms/ports/wipeout-rgds/wipeout/`, laid out as in the [3DS instructions](../src/n3ds/README.md#running-it);
2. the PortMaster WipEout port's `roms/ports/Wip/wipeout/`, used where it is;
3. otherwise it copies it from your own discs in `roms/ports/wipeout-rgds/disc/`, after asking: the US PlayStation disc
   as CUE and BIN (its files, and its CD audio as the music) and the PC disc as CUE and BIN or an ISO (four of its
   files: LEEG.PRM, LEEG.CMP, MSDOS.PRM and MSDOS.CMP, which can also be put there on their own). It needs about 300 MB
   free and takes a few minutes; `setup/extract-data.py` does it. A CHD must be turned back into CUE and BIN on a
   computer first (`chdman extractcd`).

Settings and records are kept in `/data/home/.local/share/phoboslab/wipeout/`, shared with the PortMaster port. An empty
file `single-screen` in `wipeout-rgds/` turns the bottom screen off. Hold Select and Start to quit.

## Build

You need Docker. It has only been built on a Mac.

```sh
git clone -b rgds https://github.com/KClough/wipeout-rewrite.git
cd wipeout-rewrite
rgds/build.sh
```

It writes `rgds/out/ports/` (copy what is in it to `roms/ports/` on the card) and the release zip.

## License

wipeout-rewrite has no license; see the [License section](../README.md#license) of its README, which also asks that the
source is not used commercially. The code written for this build is under the same [MIT license](../src/n3ds/LICENSE)
as the 3DS port's.
