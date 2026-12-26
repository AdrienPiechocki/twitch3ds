#!/bin/sh
# Compile la partie de FFmpeg utile au lecteur, dans le conteneur devkitARM.
# usage : build-ffmpeg.sh <sources ffmpeg 7.1> <dossier d'installation>
set -e
SRC=$1
OUT=$2
ARCH="-march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft"
TOOLS=$(cd "$(dirname "$0")" && pwd)
# Profil d'exécution du décodeur (voir pgo/train.sh) : le compilateur soigne les chemins
# réellement suivis. Sans effet avec une autre version de GCC que celle du profil.
PGO="-fprofile-use=$TOOLS/pgo/profile -fno-profile-values -Wno-missing-profile -Wno-coverage-mismatch"
export PATH=$DEVKITARM/bin:$PATH
# FFmpeg 7.1 oublie cet objet quand le décodeur HEVC est absent.
grep -q "H264_SEI) += aom" "$SRC/libavcodec/Makefile" ||
  echo 'OBJS-$(CONFIG_H264_SEI) += aom_film_grain.o' >> "$SRC/libavcodec/Makefile"
# Compensation de mouvement réécrite pour ARM11 (environ 10 % de calcul en moins).
python3 "$TOOLS/armv6/apply.py" "$SRC"
mkdir -p /tmp/ffbuild && cd /tmp/ffbuild
"$SRC/configure" --prefix="$OUT" --enable-cross-compile --cross-prefix=arm-none-eabi- \
  --arch=arm --cpu=mpcore --target-os=none --enable-pthreads \
  --disable-everything --disable-autodetect --disable-programs --disable-doc --disable-network \
  --disable-avdevice --disable-avfilter --disable-swscale --disable-swresample --disable-debug \
  --enable-decoder=h264,aac --enable-demuxer=mpegts,mov --enable-bsf=h264_mp4toannexb --enable-parser=h264,aac --enable-protocol=file \
  --extra-cflags="$ARCH -mword-relocations -ffunction-sections -D__3DS__ -D_GNU_SOURCE -Wno-incompatible-pointer-types -I$DEVKITPRO/libctru/include $PGO" \
  --extra-ldflags="$ARCH -specs=3dsx.specs -L$DEVKITPRO/libctru/lib" --extra-libs="-lctru -lm"
make -j4
make install
grep -E "HAVE_PTHREADS |HAVE_ARMV6_EXTERNAL|HAVE_ARMV6T2_EXTERNAL|HAVE_VFP_EXTERNAL|CONFIG_H264_FRAME|HAVE_THREADS " config.h
