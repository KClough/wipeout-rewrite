#!/bin/sh
# Builds WipEout for the RG DS Plus (aarch64, BananaOS, KMSDRM + GLES 3, ALSA) in an arm64 container and puts what goes
# on the handheld in rgds/out/ports/. SDL 3.4.18 is built from source, static, as a console build.
set -e
cd "$(dirname "$0")"
docker build --platform linux/arm64 -t wipeout-rgds-build .
rm -rf out/ports
mkdir -p out/ports/wipeout-rgds/setup out/ports/wipeout-rgds/disc
docker run --rm --platform linux/arm64 -v "$PWD/..:/src" -w /src wipeout-rgds-build sh -c '
  set -e
  D=build/rgds; S=$D/SDL3-3.4.18
  mkdir -p $D
  [ -d $S ] || git clone -q --depth 1 --branch release-3.4.18 https://github.com/libsdl-org/SDL.git $S
  [ -f $D/sdl/build.ninja ] || cmake -S $S -B $D/sdl -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_TEST_LIBRARY=OFF -DSDL_UNIX_CONSOLE_BUILD=ON \
    -DSDL_X11=OFF -DSDL_WAYLAND=OFF -DSDL_OPENGL=OFF -DSDL_VULKAN=OFF -DSDL_OPENGLES=ON -DSDL_KMSDRM=ON \
    -DSDL_PIPEWIRE=OFF -DSDL_PULSEAUDIO=OFF -DSDL_JACK=OFF -DSDL_SNDIO=OFF -DSDL_ALSA=ON -DCMAKE_C_FLAGS=-mcpu=cortex-a55
  ninja -C $D/sdl
  SRCS="$(ls src/wipeout/*.c) src/input.c src/mem.c src/system.c src/types.c src/utils.c src/render_gl.c src/platform_rgds.c src/rgds/music_panel.c"
  gcc -std=gnu11 -O2 -mcpu=cortex-a55 -Wall -Wno-unused -Wno-sign-compare -Wno-missing-braces -DWIPEOUT_RGDS -DRENDERER_GL \
    -Isrc -isystem src/libs -I$S/include -I$D/sdl/include -I$D/sdl/include-config-release \
    -o rgds/out/ports/wipeout-rgds/wipeout-rgds $SRCS $D/sdl/libSDL3.a -lGLESv2 -lEGL -lm -ldl -lpthread -s
  # the first start: messages on the screen (say.c), the music from the CD audio tracks (cdda2qoa.c)
  gcc -O2 -mcpu=cortex-a55 -I$S/include -I$D/sdl/include -I$D/sdl/include-config-release \
    -o rgds/out/ports/wipeout-rgds/setup/rgds-say rgds/setup/say.c $D/sdl/libSDL3.a -lm -ldl -lpthread -s
  gcc -O2 -mcpu=cortex-a55 -Isrc/libs -o rgds/out/ports/wipeout-rgds/setup/cdda2qoa rgds/setup/cdda2qoa.c -lm -s'
V=$(cat VERSION)
cp "WipEout (RG DS Plus).sh" out/ports/
cp wipeout-rgds/* out/ports/wipeout-rgds/
cp setup/extract-data.py out/ports/wipeout-rgds/setup/
cp ../src/n3ds/LICENSE out/ports/wipeout-rgds/LICENSE-port.txt
echo "$V" > out/ports/wipeout-rgds/VERSION
printf 'Put your discs here: the PlayStation WipEout (US) as CUE and BIN, and the PC WipEout as CUE and BIN or an ISO\n(or only its LEEG.PRM, LEEG.CMP, MSDOS.PRM and MSDOS.CMP). The first start copies what the game needs from them.\n' \
  > "out/ports/wipeout-rgds/disc/PUT YOUR DISCS HERE.txt"
chmod 755 out/ports/*.sh out/ports/wipeout-rgds/launch.sh out/ports/wipeout-rgds/menu-picture.sh out/ports/wipeout-rgds/wipeout-rgds out/ports/wipeout-rgds/setup/*
# the release zip: unzipped at the top of the card by hand, or installed by the BananaOS Store (roms/ports/wipeout-rgds)
mkdir -p out/stage/roms && rm -rf out/stage/roms/ports && cp -R out/ports out/stage/roms/
rm -f out/wipeout-rgds-v$V.zip*
(cd out/stage && find . -name .DS_Store -delete && zip -q -X -r ../wipeout-rgds-v$V.zip roms)
(cd out && shasum -a 256 wipeout-rgds-v$V.zip > wipeout-rgds-v$V.zip.sha256)
echo "rgds/out/ports/ is ready (your discs go in rgds/out/ports/wipeout-rgds/disc/); rgds/out/wipeout-rgds-v$V.zip"
