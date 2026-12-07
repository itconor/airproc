# Building the ffmpeg that ships with AirProc

An audio-only, LGPL build of FFmpeg with LAME and Opus linked in, about 3 MB.

Unpack the three sources into `src/` beside a `scripts/` folder holding
`build.sh` and `pkg-config` (a stand-in that only knows Opus), then:

    PATH="$PWD/scripts:$PATH" sh scripts/build.sh mac-arm64
    PATH="$PWD/scripts:$PATH" sh scripts/build.sh mac-x86_64
    PATH="$PWD/scripts:$PATH" sh scripts/build.sh win64      # needs mingw-w64
    lipo -create build-mac-arm64/ffmpeg/ffmpeg build-mac-x86_64/ffmpeg/ffmpeg -output ffmpeg

Sources used: ffmpeg 9.1, lame 4.0, opus 1.6.1 (addresses in
`packaging/ffmpeg/README.txt`). TLS is the system's own: Secure Transport on
macOS, SChannel on Windows, so no certificate bundle is shipped.
