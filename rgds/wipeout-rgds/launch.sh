#!/bin/sh
# WipEout (phoboslab wipeout-rewrite, own GLES build with the 3DS port's music screen) for BananaOS on the RG DS Plus.
# The game on the top screen; the music on the bottom one (tap PREV / RANDOM-REPEAT / NEXT), unless a file
# "single-screen" is in this folder. The game data: wipeout/ in this folder, else the PortMaster port's (Wip/wipeout,
# used as it is), else made the first time from your own discs in disc/ (setup/extract-data.py).
DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$DIR" || exit 1
SAY="$DIR/setup/rgds-say"
export RGDS_SAY_PADS="$DIR/gamecontrollerdb.txt"
say() { "$SAY" "$@" 2>>"$DIR/log-rgds.txt"; }
if [ -f "$DIR/wipeout/common/leeg.prm" ]; then
  :
elif [ -f "$DIR/../Wip/wipeout/common/leeg.prm" ]; then
  export WIPEOUT_ASSETS="$(cd "$DIR/../Wip" && pwd)/"
elif ! ls "$DIR"/disc/*.cue "$DIR"/disc/*.CUE "$DIR"/disc/*.iso "$DIR"/disc/*.ISO >/dev/null 2>&1; then
  say --wait --yes "Back" --no "" "WipEout needs your discs" \
    "The game's files are copied from your own discs the first time. Put in this folder on the SD card:" "" \
    "   roms/ports/wipeout-rgds/disc/" "" \
    "- the PlayStation disc (US), as CUE and BIN: its files, and its CD audio as the music" \
    "- the PC disc, as CUE and BIN or an ISO, for four of its files (or just those: LEEG.PRM, LEEG.CMP, MSDOS.PRM, MSDOS.CMP)" \
    "" "A CHD won't do: turn it back into CUE and BIN on a computer first (chdman extractcd)."
  exit 0
else
  FREE=$(df -k "$DIR" | awk 'NR==2 {print $4}')
  if [ "${FREE:-0}" -lt 300000 ]; then
    say --wait --yes "Back" --no "" "Not enough space on the SD card" \
      "Copying the game's files and music needs about 300 MB free; the card has $((FREE / 1000)) MB."
    exit 0
  fi
  say --wait --yes "Copy them" --no "Not now" "WipEout: first start" \
    "The game's files are copied from your discs in disc/ and the CD audio is turned into the music. It takes a few minutes and about 250 MB, once." \
    "" "If it stops part way, starting the game again carries on." || exit 0
  ST="$DIR/setup/status.txt"; : > "$ST"
  "$SAY" --status "$ST" "WipEout: copying the game's files" 2>>"$DIR/log-rgds.txt" &
  SHOW=$!
  python3 -I "$DIR/setup/extract-data.py" "$DIR/disc" "$DIR" "$ST" >> "$DIR/log-rgds.txt" 2>&1
  R=$?
  kill $SHOW 2>/dev/null; wait $SHOW 2>/dev/null; rm -f "$ST"
  case $R in
  0) ;;
  3) say --wait --yes "Back" --no "" "No WipEout PlayStation disc" \
       "None of the discs in roms/ports/wipeout-rgds/disc/ is the PlayStation WipEout (US). Its CUE and BIN are needed."
     exit 0 ;;
  4) say --wait --yes "Back" --no "" "The PC files are missing" \
       "WipEout also needs four files of the PC version: put the PC disc (CUE and BIN, or an ISO) in roms/ports/wipeout-rgds/disc/, or just LEEG.PRM, LEEG.CMP, MSDOS.PRM and MSDOS.CMP."
     exit 0 ;;
  *) say --wait --yes "Back" --no "" "The game's files couldn't be copied" "$(tail -n 4 "$DIR/log-rgds.txt" | cut -c1-120)" \
       "" "Starting the game again carries on where it stopped."
     exit 0 ;;
  esac
fi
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
[ -f "$DIR/test.env" ] && . "$DIR/test.env"
./wipeout-rgds > "$DIR/log-rgds.txt" 2>&1
[ -n "$OLD_BL" ] && echo "$OLD_BL" > $BL 2>/dev/null
exit 0
