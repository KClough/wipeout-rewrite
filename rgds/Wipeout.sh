#!/bin/sh
# WipEout (phoboslab wipeout-rewrite, own GLES build with the 3DS port's music screen) for BananaOS on the RG DS Plus.
# The game on the top screen; the music on the bottom one (tap PREV / RANDOM-REPEAT / NEXT), unless a file
# "single-screen" is in the folder. Uses the folder Wip/, like the PortMaster port, so its game data can stay.
DIR="$(cd "$(dirname "$0")" && pwd)/Wip"
cd "$DIR" || exit 1
# the menu's launch sound may still hold the speaker (no dmix): wait up to 3 s for it
i=0
while [ $i -lt 30 ] && ls -l /proc/[0-9]*/fd 2>/dev/null | grep -q '/dev/snd/pcmC[0-9]D[0-9]p'; do
  sleep 0.1; i=$((i+1))
done
export SDL_VIDEO_DRIVER=kmsdrm SDL_AUDIO_DRIVER=alsa
export WIPEOUT_QUIT_COMBO=1 WIPEOUT_DISPLAY="${BANANA_TOP:-DSI-2}"
# settings and records: shared with the PortMaster build
SAVE=/data/home/.local/share/phoboslab/wipeout
mkdir -p "$SAVE"
export WIPEOUT_USERDATA="$SAVE/"
[ -f "$DIR/gamecontrollerdb.txt" ] && export SDL_GAMECONTROLLERCONFIG_FILE="$DIR/gamecontrollerdb.txt"
BL=/sys/class/backlight/backlight0/bl_power
OLD_BL=$(cat $BL 2>/dev/null)
if [ ! -f "$DIR/single-screen" ]; then
  export WIPEOUT_BOTTOM_DISPLAY=${WIPEOUT_BOTTOM_DISPLAY:-DSI-1}
  echo 0 > $BL 2>/dev/null
fi
./wipeout-rgds > "$DIR/log-rgds.txt" 2>&1
[ -n "$OLD_BL" ] && echo "$OLD_BL" > $BL 2>/dev/null
exit 0
