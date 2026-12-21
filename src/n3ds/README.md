# wipEout on the New Nintendo 3DS

A native port of phoboslab's [wipeout-rewrite](https://github.com/phoboslab/wipeout-rewrite) with a citro3d renderer and
stereoscopic 3D. It is a work in progress and has not been played from start to finish. Races run at 60 fps in the Azahar
emulator; the speed on a console has not been measured. **No game data is included.**

wipeout-rewrite has no license. See the [License section](../../README.md#license) of its README, which also asks that the
source is not used commercially.

## What you need

- A New 3DS, New 3DS XL or New 2DS XL, with custom firmware and the Homebrew Launcher. The original 3DS is untested.
- `/3ds/dspfirm.cdc` on the SD card (dumped with DSP1), for sound.
- Your own copy of the US PlayStation version, plus four menu model files from your own copy of the PC version.

## Building

With devkitPro's `3ds-dev` packages (devkitARM, libctru, citro3d, picasso and the 3DS tools) and a recent GCC. It is
built here with GCC 16 on macOS; other setups are untested.

```sh
export DEVKITPRO=/opt/devkitpro DEVKITARM=/opt/devkitpro/devkitARM
make -f Makefile.3ds -j8
```

This writes `wipeout.3dsx`.

## Running it

Everything goes in `/3ds/wipeout/` on the SD card, with all file and folder names in lower case:

- `wipeout.3dsx`
- the contents of the PlayStation disc's `WIPEOUT` folder (`common`, `sound`, `textures`, `track01` and so on)
- `leeg.prm`, `leeg.cmp`, `msdos.prm` and `msdos.cmp` from the PC version, in `common`
- optionally the music, as `music/track01.qoa` and so on, converted with [qoaconv](https://github.com/phoboslab/qoa)

Start it from the Homebrew Launcher. Saves go to `/3ds/wipeout/save/`.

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

The 3D slider sets the depth.

## Changes to the game itself

- `weapon.c`: the shield no longer has a hole in it in the cockpit view.
- `sfx.c`: a missing music track skips to the next one (the US disc has 8 of the 11).

## License

The code written for the 3DS port is under the [MIT license](LICENSE). The rewrite it is built on has no license (see
above).
