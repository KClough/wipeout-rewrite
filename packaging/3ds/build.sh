#!/usr/bin/env bash
# wipeout.elf -> wipeout.cia with the HOME menu banner and icon in this folder.
# Needs smdhtool (devkitPro 3dstools) and makerom (github.com/3DSGuy/Project_CTR); MAKEROM=<path> if it is not on the PATH.
set -euo pipefail
cd "$(dirname "$0")/../.."
smdh=$(mktemp); trap 'rm -f "$smdh"' EXIT
smdhtool --create "wipEout" "wipEout" "phoboslab; 3DS port" packaging/3ds/icon.png "$smdh"
"${MAKEROM:-makerom}" -f cia -o wipeout.cia -elf wipeout.elf -rsf packaging/3ds/wipeout.rsf -icon "$smdh" -banner packaging/3ds/banner.bnr -exefslogo -target t
perl packaging/3ds/check.pl wipeout.cia packaging/3ds/banner.bnr "$smdh" 000400000F7E0100
