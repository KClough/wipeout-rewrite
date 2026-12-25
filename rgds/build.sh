#!/bin/sh
# Builds WipEout for the RG DS Plus (aarch64, BananaOS, KMSDRM + GLES 3, ALSA) in an arm64 container and puts what goes
# on the handheld in rgds/out/ports/. SDL 3.4.18 is built from source, static, as a console build.
set -e
cd "$(dirname "$0")"
docker build --platform linux/arm64 -t wipeout-rgds-build .
mkdir -p out/ports/Wip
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
    -o rgds/out/ports/Wip/wipeout-rgds $SRCS $D/sdl/libSDL3.a -lGLESv2 -lEGL -lm -ldl -lpthread -s'
cp Wipeout.sh out/ports/
cp Wip/gamecontrollerdb.txt out/ports/Wip/
echo "rgds/out/ports/ is ready; the game data goes in rgds/out/ports/Wip/wipeout/"
