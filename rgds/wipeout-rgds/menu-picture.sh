#!/bin/sh
# The picture of this game's line in Ports: BananaOS shows roms/ports/media/box/<entry name>.png (or .jpg), and its
# scraper doesn't cover Ports. The BananaOS Store runs this after an install or update (RNDS_STORE_VERSION is set) and
# before a remove. It puts box.png, a plain text tile, there only when no picture by that name is there yet, and
# replaces or removes only the one it put there itself (kept as box-placed.png): a picture of the player's own stays.
DIR="$(cd "$(dirname "$0")" && pwd)"
NAME="WipEout (RG DS Plus)"
BOX="$DIR/../media/box"
OURS="$DIR/box-placed.png"
PIC="$BOX/$NAME.png"
# a picture by that name, as the menu finds it (any case, .png or .jpg)
have() {
    [ -d "$BOX" ] && ls "$BOX" | tr 'A-Z' 'a-z' | grep -qxF -e "$(printf '%s' "$NAME" | tr 'A-Z' 'a-z').png" \
        -e "$(printf '%s' "$NAME" | tr 'A-Z' 'a-z').jpg"
}
mine() { [ -f "$PIC" ] && [ -f "$OURS" ] && cmp -s "$PIC" "$OURS"; }
if [ -z "$RNDS_STORE_VERSION" ]; then          # a remove
    mine && rm -f "$PIC"
    rm -f "$OURS"
    exit 0
fi
if mine; then                                  # ours from an earlier version: this version's tile
    cp "$DIR/box.png" "$PIC" && cp "$DIR/box.png" "$OURS"
elif ! have; then
    mkdir -p "$BOX" && cp "$DIR/box.png" "$PIC" && cp "$DIR/box.png" "$OURS"
fi
exit 0
