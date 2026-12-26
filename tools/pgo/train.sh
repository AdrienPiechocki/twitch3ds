#!/bin/sh
# Refait le profil du décodeur (tools/pgo/profile). À lancer depuis la racine du dépôt, sur
# PC avec docker, qemu-arm et ffmpeg (libx264). $1 : sources de FFmpeg 7.1.
set -e
FF=$(cd "$1" && pwd)
TOOLS=$(cd tools && pwd)
W=$(mktemp -d)
mkdir "$W/clips" "$W/gcda"
x264="-pix_fmt yuv420p -c:v libx264 -profile:v main -b:v 250k -g 60 -f mpegts"
ffmpeg -v error -f lavfi -i mandelbrot=s=284x160:r=30 -t 6 -bf 0 -refs 3 $x264 "$W/clips/a.ts"
ffmpeg -v error -f lavfi -i testsrc2=s=284x160:r=30 -t 6 -vf "rotate=t/3,noise=alls=12:allf=t" -bf 0 $x264 "$W/clips/b.ts"
cp prototype/romfs/clip160.ts "$W/clips/c.ts"
# Même dossier de compilation que build-ffmpeg.sh : les noms des profils en dépendent.
docker run --rm -v "$W:$W" -v "$FF:/ff:ro" -v "$TOOLS:/tools:ro" -e W="$W" devkitpro/devkitarm sh -ec '
export PATH=$DEVKITARM/bin:$PATH
ARCH="-march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft"
GEN="-fprofile-generate=$W/gcda -fno-profile-values"
cp -r /ff /tmp/ffsrc && python3 /tools/armv6/apply.py /tmp/ffsrc
grep -q "H264_SEI) += aom" /tmp/ffsrc/libavcodec/Makefile || echo "OBJS-\$(CONFIG_H264_SEI) += aom_film_grain.o" >> /tmp/ffsrc/libavcodec/Makefile
mkdir /tmp/ffbuild && cd /tmp/ffbuild
/tmp/ffsrc/configure --enable-cross-compile --cross-prefix=arm-none-eabi- --arch=arm --cpu=mpcore --target-os=none --enable-pthreads \
  --disable-everything --disable-autodetect --disable-programs --disable-doc --disable-network \
  --disable-avdevice --disable-avfilter --disable-swscale --disable-swresample --disable-debug \
  --enable-decoder=h264 --enable-demuxer=mpegts,mov --enable-parser=h264 --enable-protocol=file \
  --extra-cflags="$ARCH -mword-relocations -ffunction-sections -D__3DS__ -D_GNU_SOURCE -Wno-incompatible-pointer-types -I$DEVKITPRO/libctru/include $GEN" \
  --extra-ldflags="$ARCH -specs=3dsx.specs -L$DEVKITPRO/libctru/lib $GEN" --extra-libs="-lctru -lm" >/dev/null
make -j8 >/dev/null 2>&1
arm-none-eabi-gcc -O2 $ARCH -D_GNU_SOURCE -I/tmp/ffbuild -I/tmp/ffsrc /tools/pgo/train.c /tools/pgo/stubs.c \
  libavformat/libavformat.a libavcodec/libavcodec.a libavutil/libavutil.a \
  -DTRAIN $GEN -Wl,--allow-multiple-definition -specs=rdimon.specs -lm -o $W/train'
(cd "$W" && qemu-arm ./train)
mkdir -p tools/pgo/profile
for f in "$W"/gcda/*.gcda; do
    case "$f" in *'#libavcodec#'*h264* | *'#libavcodec#cabac'* | *'#libavcodec#videodsp'* | *'#libavcodec#startcode'*) cp "$f" tools/pgo/profile/ ;; esac
done
echo "profil mis a jour (fichiers temporaires dans $W)"
