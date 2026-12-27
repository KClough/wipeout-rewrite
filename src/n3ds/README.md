# wipEout on the New Nintendo 3DS

A native port of phoboslab's [wipeout-rewrite](https://github.com/phoboslab/wipeout-rewrite) with a citro3d renderer and
stereoscopic 3D. It is a work in progress and has not been played from start to finish. **No game data is included.**

Races run at 60 fps on a New 3DS, with the 3D slider down or up. In 80 measured seconds with the slider up, two frames
came late, apart from the pauses for loading.

- With the 3D slider down, the top screen is drawn at 800x480 and shown at 800x240. With it up, each eye is drawn at
  400x480 and shown at 400x240. The extra rows smooth the edges.
- Textures are filtered, with smaller copies for the distance.
- The bottom screen shows the music: tap PREV or NEXT to change the track, and RANDOM or REPEAT to switch between the two.

wipeout-rewrite has no license. See the [License section](../../README.md#license) of its README, which also asks that the
source is not used commercially.

## What you need

- A New 3DS, New 3DS XL or New 2DS XL, with custom firmware and the Homebrew Launcher. The original 3DS is untested.
- `/3ds/dspfirm.cdc` on the SD card (dumped with DSP1), for sound.
- Your own copy of the US PlayStation version, plus four menu model files from your own copy of the PC version.

## Download

The [Releases page](https://github.com/KClough/wipeout-rewrite/releases) has two versions of the same game; pick one.
There is nothing to build: go on with [Running it](#running-it).

- `wipeout.cia` puts it on the HOME menu (from v0.1.1): install it with FBI.
- `wipeout.3dsx` starts from the Homebrew Launcher.

## Building

With [Docker](https://www.docker.com) on Windows, Linux or macOS, in the root of this repository on the branch `n3ds`:

```sh
docker run --rm -v "${PWD}:/src" -w /src devkitpro/devkitarm:20260610 make -f Makefile.3ds -j8
```

GitHub builds every push and the releases in the same image.

Or with devkitPro's `3ds-dev` packages installed (devkitARM, libctru, citro3d, picasso and the 3DS tools):

```sh
export DEVKITPRO=/opt/devkitpro DEVKITARM=/opt/devkitpro/devkitARM
make -f Makefile.3ds -j8
```

Both write `wipeout.3dsx`. `packaging/3ds/build.sh` then makes `wipeout.cia`; it needs `makerom` from
[Project_CTR](https://github.com/3DSGuy/Project_CTR).

## Running it

Everything goes in `/3ds/wipeout/` on the SD card, with all file and folder names in lower case:

- `wipeout.3dsx`, unless you installed the CIA
- the contents of the PlayStation disc's `WIPEOUT` folder (`common`, `sound`, `textures`, `track01` and so on)
- `leeg.prm`, `leeg.cmp`, `msdos.prm` and `msdos.cmp` from the PC version, in `common`
- optionally the music, as `music/track01.qoa` and so on, converted with [qoaconv](https://github.com/phoboslab/qoa)

Start it from the HOME menu (CIA) or the Homebrew Launcher (`.3dsx`). Saves go to `/3ds/wipeout/save/`.

## Controls

| Button | Action |
|---|---|
| Circle Pad or D-pad | Steer and pitch, menus |
| A | Thrust, confirm |
| B | Back |
| X | Fire |
| Y | Change view |
| L / R | Left and right air brakes |
| Start | Pause |

The 3D slider sets the depth. The bottom screen changes the music.

## Changes to the game itself

- `weapon.c`: the shield no longer has a hole in it in the cockpit view.
- `sfx.c`: a missing music track skips to the next one (the US disc has 8 of the 11).
- `race.c`: each race starts a random track. One picked during a race, on the bottom screen or in the pause menu, lasts until
  that race ends; a restart keeps it.
- `ingame_menus.c`: the music page lists only the tracks that are there.

## License

The code written for the 3DS port is under the [MIT license](LICENSE). That does not cover the HOME menu banner and icon in
`packaging/3ds/`, which use the game's logo, a ship model and a menu sound. The rewrite it is built on has no license (see
above).
