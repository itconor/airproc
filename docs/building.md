# Building

C++17 and CMake 3.16 or later. The DSP core (`src/`) has no dependencies;
the program adds miniaudio (in `third_party/`) for sound cards.

## macOS and Linux

    cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
    cmake --build build -j
    build/airproc_selftest
    build/airproc_nettest            # AES67, Livewire, PTP lock, drift correction; no sound
    build/airproc --list-devices

What is built:

| Program | What it is |
|---|---|
| `airproc` | the processor with its web page |
| `airproc-offline` | the processor run on a file, with measurements |
| `airproc-tune` | makes a preset from recordings ([processing.md](processing.md#tuning-to-a-target)) |
| `airproc_selftest` | DSP and program tests |
| `airproc_nettest` | network audio and PTP tests, over loopback |

On Linux the build needs `g++`, `cmake` and `make`; at run time `ffmpeg` for
web streams and Icecast, and `curl` for alerts.

To try it without making any sound:

    build/airproc --audio-backend null --input loop.mp3

## Windows

Visual Studio 2022 (MSVC) and CMake. The .exe uses the static runtime, so it
needs nothing installed.

    cmake -S . -B build -G "Visual Studio 17 2022" -A x64
    cmake --build build --config Release --parallel
    build\Release\airproc_selftest.exe

On x86 the FIR loops use SSE and denormals are flushed to zero; without those
two the MSVC build could not keep real time.

## Packages

Build packages with `-DAIRPROC_WEB_DIR=web`, so that no path from the build
computer ends up in the program (it looks for `web` beside itself).

The About page shows the version (`app/version.h`) and the git commit the
program was built from. CMake reads the commit from `.git` when it
configures; a build from a copy without `.git` shows none unless it is given
with `-DAIRPROC_COMMIT=abc1234`. The Docker build takes it as a build
argument: `docker build --build-arg AIRPROC_COMMIT=$(git rev-parse HEAD) .`

| Package | Contents |
|---|---|
| macOS | universal `airproc` (`-DCMAKE_OSX_ARCHITECTURES="arm64;x86_64" -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0`), `ffmpeg`, `ffmpeg-licence/`, `presets/`, `web/`, `mac/README.txt`, `LICENSE.txt`, `HTTPS.txt` (from `docs/https.md`) |
| Windows | `airproc.exe`, `ffmpeg.exe`, `ffmpeg-licence/`, `presets/`, `web/`, the files in `windows/`, `LICENSE.txt`, `HTTPS.txt` |
| Linux | `airproc`, `presets/`, `web/`, `linux/README.txt`, `LICENSE.txt`, `HTTPS.txt`; ffmpeg from the distribution |

The Linux build needs the glibc of the computer it was built on or newer:
build it on the oldest system you want it to run on.

## ffmpeg

The macOS and Windows packages carry a 3 MB audio-only LGPL ffmpeg with LAME
and Opus. `tools/ffmpeg-build` has the script that makes it and
`packaging/ffmpeg` the licences and source addresses that must go with it.

## Docker

    docker build -t airproc .

See [docker.md](docker.md).

## Checks before a release

- `airproc_selftest` and `airproc_nettest` pass on every system.
- `strings airproc | grep -i -e /home -e /Users` finds nothing.
- The program starts with `--audio-backend null`, the page loads and a web
  stream plays through to the meters.

## Building without CMake

One file is special. `src/finite.cpp` holds the tests for values that are
not numbers, and must be compiled **without** `-ffast-math` (or `/fp:fast`):
fast maths removes exactly those tests. The CMake file does this; a build
script of your own has to compile that one file with ordinary flags. It
refuses to compile otherwise.

## Installers

The scripts that make the release installers are in `packaging/`:

- `packaging/linux/build-deb.sh <airproc binary> <version> <out.deb>`: the
  Debian / Ubuntu package (service file, options file and maintainer scripts
  are beside it).
- `packaging/mac/build-app.sh <work folder> <ffmpeg> [commit]` builds
  `AirProc.app`, a small menu-bar program (`AirProcApp.m`) around the
  processor; `sign_and_notarize.sh` signs it with a Developer ID, has Apple
  notarise it and makes the disk image.
- `packaging/windows/package.cmd <commit> <ffmpeg.exe>` builds with Visual
  Studio 2022 and runs Inno Setup 6 on `airproc.iss`.

Pass the commit, or the About page of a build made outside a git checkout
shows none.
