#!/bin/sh
# Fabrique twitch3ds.cia à partir de la compilation (« make » ou « make docker » d'abord).
# Il faut makerom (github.com/3DSGuy/Project_CTR) et bannertool dans le PATH.
set -e
cd "$(dirname "$0")/.."
MAKEROM=${MAKEROM:-makerom}
BANNERTOOL=${BANNERTOOL:-bannertool}
[ -f twitch3ds.elf ] && [ -f twitch3ds.smdh ] || { echo "Compilez d'abord l'application." >&2; exit 1; }
mkdir -p build
"$BANNERTOOL" makebanner -i meta/banner.png -a meta/banner.wav -o build/banner.bnr
"$MAKEROM" -f cia -o twitch3ds.cia -target t -exefslogo -elf twitch3ds.elf -rsf meta/app.rsf \
    -banner build/banner.bnr -icon twitch3ds.smdh
echo "built ... twitch3ds.cia"
