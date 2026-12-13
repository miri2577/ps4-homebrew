#!/bin/sh
# Baut FFmpeg als statische Bibliotheken für die PS4 (OpenOrbis).
# Nach dem Skript von OrbisMozi (MIT, github.com/goph-R/OrbisMozi).
#
#   source ~/ps4-homebrew/env.sh && tools/build-ffmpeg-ps4.sh
#
# Ergebnis: $PS4DEPS/ffmpeg-ps4/{include,lib}
set -eu

FFMPEG_VERSION=7.1.1
TC="$OO_PS4_TOOLCHAIN"
DEPS="$PS4DEPS"
JOBS=$(nproc)

COMPONENTS="
--disable-everything --disable-programs --disable-doc --disable-network --disable-autodetect
--disable-avdevice --disable-avfilter --disable-postproc --disable-debug --disable-iconv
--enable-static --disable-shared --enable-pthreads
--enable-swscale --enable-swresample
--enable-protocol=file
--enable-demuxer=matroska,mov,avi,mpegts,mpegps,flv,asf,ogg,wav,mp3,aac,ac3,eac3,flac,m4v,h264,hevc,mpegvideo,srt,ass
--enable-decoder=h264,hevc,mpeg4,mpeg2video,mpeg1video,msmpeg4v2,msmpeg4v3,vp8,vp9,av1,vc1,wmv3,mjpeg
--enable-decoder=aac,aac_latm,ac3,eac3,mp3,mp2,dca,truehd,mlp,flac,vorbis,opus,wmav2,pcm_s16le,pcm_s24le,pcm_bluray,pcm_dvd
--enable-decoder=subrip,srt,ass,ssa,mov_text,webvtt,text,pgssub,dvdsub,dvbsub
--enable-parser=h264,hevc,mpeg4video,mpegvideo,aac,aac_latm,ac3,mpegaudio,vp8,vp9,av1,dca,flac,opus,vorbis,vc1,mjpeg,mlp,dvdsub,dvbsub
--enable-bsf=h264_mp4toannexb,hevc_mp4toannexb,extract_extradata
"

SRC="$DEPS/ffmpeg-src/ffmpeg-$FFMPEG_VERSION"
if [ ! -f "$SRC/configure" ]; then
    mkdir -p "$DEPS/ffmpeg-src"
    curl -L -o "$DEPS/ffmpeg-src/ffmpeg.tar.xz" "https://ffmpeg.org/releases/ffmpeg-$FFMPEG_VERSION.tar.xz"
    tar -xJf "$DEPS/ffmpeg-src/ffmpeg.tar.xz" -C "$DEPS/ffmpeg-src"
fi

CF="--target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables -march=btver2 -isysroot $TC -isystem $TC/include"
LF="--target=x86_64-pc-freebsd12-elf -nostdlib --ld-path=$(command -v ld.lld) -pie -Wl,-m,elf_x86_64 -Wl,--script,$TC/link.x -Wl,--eh-frame-hdr -L$TC/lib $TC/lib/crt1.o"

rm -rf "$DEPS/ffmpeg-ps4-build"; mkdir -p "$DEPS/ffmpeg-ps4-build"
cd "$DEPS/ffmpeg-ps4-build"
# shellcheck disable=SC2086
"$SRC/configure" --prefix="$DEPS/ffmpeg-ps4" --enable-cross-compile --arch=x86_64 --target-os=freebsd \
    --cc=clang --cxx=clang++ --ar=llvm-ar --ranlib=true --nm=llvm-nm --strip=true \
    --x86asmexe=nasm --pkg-config=false \
    --extra-cflags="$CF" --extra-ldflags="$LF" --extra-libs="-lc -lkernel" $COMPONENTS

# Die Toolchain hat kein <sys/sysctl.h>.
sed -i 's/^#define HAVE_SYSCTL 1/#define HAVE_SYSCTL 0/' config.h

make -j"$JOBS"
make install
echo "FFmpeg $FFMPEG_VERSION -> $DEPS/ffmpeg-ps4"
