ffmpeg in this folder
=====================

The ffmpeg program beside AirProc is a separate program from the FFmpeg
project (https://ffmpeg.org). AirProc starts it to fetch web streams and to
encode and send Icecast streams, and contains none of its code.

It is FFmpeg 9.1 built for audio only, with LAME 4.0 (MP3 encoder) and
Opus 1.6.1 built in. It is licensed under the GNU Lesser General Public
License, version 2.1 or later: COPYING.LGPLv2.1.txt. LAME is under the GNU
Library General Public License (LAME-COPYING.txt) and Opus under a BSD
licence (OPUS-COPYING.txt).

Source code, unchanged:
  https://ffmpeg.org/releases/ffmpeg-9.1.tar.xz
  https://downloads.sourceforge.net/project/lame/lame/4.0/lame-4.0.tar.gz
  https://downloads.xiph.org/releases/opus/opus-1.6.1.tar.gz

How it was built, so that you can build your own and put it in its place:
the script tools/ffmpeg-build/build.sh in the AirProc source. It holds the
exact configure options. Any other ffmpeg with MP3, AAC and Opus encoders
and https support can be used instead: replace the file.
