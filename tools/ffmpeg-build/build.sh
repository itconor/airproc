#!/bin/sh
# build.sh <target>   target = mac-arm64 | mac-x86_64 | win64
set -e
T=$1; ROOT=$(cd "$(dirname "$0")/.." && pwd); B=$ROOT/build-$T; export FFPREFIX=$B/prefix
mkdir -p "$B/lame" "$B/opus" "$B/ffmpeg" "$FFPREFIX"
J=10
case $T in
  mac-arm64)  CC="clang -arch arm64 -mmacosx-version-min=11.0"; HOST=aarch64-apple-darwin; FF="--arch=arm64 --enable-securetransport";;
  mac-x86_64) CC="clang -arch x86_64 -mmacosx-version-min=11.0"; HOST=x86_64-apple-darwin; FF="--arch=x86_64 --enable-cross-compile --target-os=darwin --disable-x86asm --enable-securetransport";;
  win64)      CC="x86_64-w64-mingw32-gcc"; HOST=x86_64-w64-mingw32; FF="--arch=x86_64 --enable-cross-compile --target-os=mingw32 --cross-prefix=x86_64-w64-mingw32- --disable-x86asm --enable-schannel --extra-ldexeflags=-static";;
esac
cd "$B/lame"; [ -f "$FFPREFIX/lib/libmp3lame.a" ] || { CC="$CC" "$ROOT/src/lame-4.0/configure" --host=$HOST --prefix="$FFPREFIX" --disable-shared --enable-static --disable-frontend --disable-decoder >cfg.log 2>&1; make -j$J >make.log 2>&1; make install >>make.log 2>&1; }
cd "$B/opus"; [ -f "$FFPREFIX/lib/libopus.a" ] || { CC="$CC" "$ROOT/src/opus-1.6.1/configure" --host=$HOST --prefix="$FFPREFIX" --disable-shared --enable-static --disable-doc --disable-extra-programs >cfg.log 2>&1; make -j$J >make.log 2>&1; make install >>make.log 2>&1; }
cd "$B/ffmpeg"
case $T in win64) CCARG="";; *) CCARG="--cc=$CC";; esac
"$ROOT/src/ffmpeg-9.1/configure" $FF ${CCARG:+"$CCARG"} --prefix="$FFPREFIX" --pkg-config="$ROOT/scripts/pkg-config" \
  --extra-cflags="-I$FFPREFIX/include" --extra-ldflags="-L$FFPREFIX/lib" \
  --disable-autodetect --disable-everything --disable-doc --disable-ffplay --disable-ffprobe --disable-avdevice --disable-swscale --disable-debug --enable-small --enable-static --disable-shared \
  --enable-libmp3lame --enable-libopus \
  --enable-protocol=file,pipe,http,https,tcp,tls,icecast,crypto,hls \
  --enable-demuxer=mp3,aac,ogg,flac,wav,hls,mpegts,mov,matroska,pcm_s16le,asf \
  --enable-decoder=mp3,mp3float,mp2,aac,aac_latm,vorbis,opus,flac,pcm_s16le,wmav2 \
  --enable-parser=aac,aac_latm,mpegaudio,opus,vorbis,flac \
  --enable-encoder=libmp3lame,aac,libopus,pcm_s16le \
  --enable-muxer=mp3,adts,ogg,pcm_s16le,null,wav \
  --enable-bsf=aac_adtstoasc \
  --enable-filter=aresample,aformat,anull,anullsrc >cfg.log 2>&1
make -j$J >make.log 2>&1
echo "DONE $T"; ls -l ffmpeg* | head -3
