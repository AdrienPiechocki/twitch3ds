#!/bin/sh
# Exécuté dans l'image devkitpro/devkitarm. $1 : propriétaire des fichiers produits.
set -e
VERSION=7.1.1
if [ ! -f ffmpeg/.armv6 ]; then
  mkdir -p /tmp/ffsrc
  curl -fL "http://archive.ubuntu.com/ubuntu/pool/universe/f/ffmpeg/ffmpeg_$VERSION.orig.tar.xz" -o /tmp/ffmpeg.tar.xz
  echo "733984395e0dbbe5c046abda2dc49a5544e7e0e1e2366bba849222ae9e3a03b1  /tmp/ffmpeg.tar.xz" | sha256sum -c -
  tar -xJf /tmp/ffmpeg.tar.xz -C /tmp/ffsrc --strip-components=1
  sh tools/build-ffmpeg.sh /tmp/ffsrc /src/ffmpeg
  touch ffmpeg/.armv6
fi
make
[ -z "$1" ] || chown -R "$1" build ffmpeg twitch3ds.3dsx twitch3ds.elf twitch3ds.smdh
