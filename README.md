<p align="center"><img src="web/assets/logo-mark.svg" width="88" alt="AirProc logo"></p>

# AirProc

An open broadcast audio processor for FM, DAB and streaming, with a voice
processor for the studio microphones. It runs on macOS, Windows, Linux and
in Docker, and is set up and tuned from a web page that also works on a
phone or a tablet.

![Overview: inputs, the on-air programme, the three processing chains and their outputs](docs/images/overview.jpg)

## What it does

- **Processing**: a declipper for music that arrives already clipped, input
  trim and balance, phase rotator, expander, wideband
  AGC, stereo width and mono bass, bass enhancement, five-band AGC,
  compressor and limiter, equaliser, loudness and true-peak control. FM adds
  a bass clipper, an HF limiter, pre-emphasis, a distortion-cancelled final
  clipper whose drive can follow how audible its distortion is and which can
shape that distortion by a hearing model, the stereo
  encoder, a composite clipper and RDS, and puts out the 192 kHz multiplex.
  DAB and streaming each have their own five-band stage, codec filter and
  look-ahead limiter. [More](docs/processing.md)
- **Inputs**: sound cards, AES67, Livewire, web streams and looped files, in
  priority order, with silence switch-over to the next and finally to a
  folder of backup audio. [More](docs/inputs-and-outputs.md)
- **Outputs**: sound cards, AES67 and Livewire (PTP-locked when there is a
  grandmaster), and Icecast in MP3, AAC or Opus.
- **RDS and now playing**: station name, radiotext, RT+, alternative
  frequencies, TP and TA, UECP in, and now-playing text read from
  AzuraCast, LibreTime, an Icecast mount or any address that gives a line
  of text. [More](docs/playout.md)
- **Microphones**: four voice chains (de-esser, three-band gate, EQ,
  leveller, three-band compressor, limiter), a lead voice that ducks the
  others, an automatic mix, and a low-delay path for presenters who hear
  themselves in headphones. [More](docs/microphones.md)
- **Stations and servers**: several stations in one program, several servers
  as one group with automatic placement and takeover when a server stops.
  [More](docs/stations-and-servers.md)
- **Getting on air**: a set-up guide on first run, ready-made presets for
  common formats, a Basic view with a handful of controls per chain, an
  optional tuning assistant that proposes settings from a description of
  what you hear, and test tones for lining up a transmitter.
  [FM line-up](docs/fm-line-up.md)
- **Running it**: presets with A/B compare and a schedule by time of day,
  output delays, a presenter monitor, an hour of history graphs, spectrum and multiplex views, an event log with
  webhook alerts, listening from the browser, a view-only login, and a
  [control API](docs/api.md) for everything the page does.

| | |
|---|---|
| ![Monitor: an hour of loudness, gain reduction and AGC, and the spectrum](docs/images/monitor.jpg) | ![Streaming chain](docs/images/streaming.jpg) |
| ![Microphones](docs/images/microphones.jpg) | ![Stations and servers](docs/images/stations.jpg) |

## Status

Version 0.3.0, with installers for Windows, macOS and
Debian / Ubuntu. What has been run for real: Linux servers taking web
streams in, through the streaming chain, out to Icecast, around the clock,
with the page behind an https proxy. Livewire with an Axia xNode (Analog
4x4): its PTP followed as grandmaster, AirProc's output played out of its
analog line output, and its AES67-mode stream received (see
[Inputs and outputs](docs/inputs-and-outputs.md#tested-with-an-axia-xnode)).
What has not: sound cards, other AES67 equipment, the FM and DAB chains on
air, server takeover with real audio, and now-playing from LibreTime,
RadioDJ and Myriad (written from their documentation). The defaults and the
presets were set by measurement. Only the FM chain has been judged by ear,
on one station over a stream, not through a transmitter.

## Getting it

**Installers** are on the
[releases page](https://github.com/itconor/airproc/releases): a set-up
program for Windows, a disk image with the app for macOS, and a `.deb` for
Debian and Ubuntu that runs it as a service. Start it and the page opens at
http://127.0.0.1:8740/.
[Getting started](docs/getting-started.md) walks through the first set-up.

**Docker**:

    docker run -d --name airproc -p 8740:8740 -v airproc-data:/data \
        -e AIRPROC_PASSWORD='a long password' ghcr.io/itconor/airproc:latest

See [docs/docker.md](docs/docker.md) for Compose, network audio and the
password file.

**From source**:

    cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j
    build/airproc_selftest
    build/airproc --input loop.mp3

See [docs/building.md](docs/building.md) for Windows and packages.

## Documentation

| | |
|---|---|
| [Your first ten minutes](docs/first-ten-minutes.md) | a laptop, two recordings, your first failover |
| [Getting started](docs/getting-started.md) | install, first run, a tour of the page |
| [Inputs and outputs](docs/inputs-and-outputs.md) | sound cards, AES67, Livewire, PTP, web streams, Icecast, the silence switch-over |
| [Processing](docs/processing.md) | the signal chain, RDS, presets, the schedule, `airproc-tune`, importing Stereo Tool settings |
| [FM line-up](docs/fm-line-up.md) | setting deviation and pilot with the test tones |
| [Playout systems](docs/playout.md) | now-playing text from AzuraCast, LibreTime, RadioDJ, Myriad and others |
| [Microphones](docs/microphones.md) | the voice processor |
| [Stations and servers](docs/stations-and-servers.md) | several stations, groups of servers, takeover |
| [Access and security](docs/access-and-security.md) | logins, passwords, alerts, ports |
| [https](docs/https.md) | Caddy and nginx in front of the page |
| [Running as a service](docs/running-as-a-service.md) | systemd, Windows, macOS, updating |
| [Docker](docs/docker.md) | the image and Compose |
| [Control API](docs/api.md) | every request the page uses |
| [Building](docs/building.md) | compiling, tests, packages |
| [Patent review](docs/patent-review.md) | what was searched, and why some things are held back |

## Where each technique comes from

Clean-room rule: every stage is built from a published technique more than
20 years old or from our own design. No commercial processor's code or
binaries have been examined.

| Stage | Basis |
|---|---|
| Biquads | R. Bristow-Johnson, Audio EQ Cookbook |
| Crossover | Linkwitz-Riley 4th order (1976), with all-pass compensation |
| FIR design | Kaiser window method (1974) |
| Compressor / limiter | Standard feed-forward dB-domain gain computer |
| Look-ahead limiter | Sliding minimum + box smoothing (textbook) |
| Phase rotator | Cascaded all-pass filters, in broadcast use since the 1970s |
| Multiband AGC | Our own arrangement of standard parts: RMS level per band, slow gain, range limits |
| Loudness and true-peak meters | ITU-R BS.1770 |
| Loudness hold | Our own: one slow gain from the BS.1770 short-term reading, one fixed rate |
| Multiplex power | ITU-R BS.412 |
| Speech reading | Saunders (ICASSP 1996); Scheirer and Slaney (ICASSP 1997) |
| `airproc-tune` | Pattern search (Hooke and Jeeves, 1961) on measurements of the output |
| Pre-emphasis | 50 / 75 us RC, sampled |
| Final clipper, LF distortion cancel | Distortion-cancelled clipping, US 4,208,548 (1980) and US 5,168,526 (1992), both expired |
| Final clipper, overshoot passes | Repeated clipping and filtering (Armstrong, 2002) |
| Adaptive clipper drive | Masking-controlled clipping, US 4,208,548 (1980) and US 4,241,266 (1980), both expired; masking model of Schroeder (1979) and Johnston (1988) |
| Stereo multiplex | Pilot-tone system (1961) |
| Composite clipper with pilot protection | US 4,441,199 (1984, expired) |
| RDS | IEC 62106 / EN 50067 (open standard) |
| Microphone gain sharing | D. Dugan, automatic microphone mixing (1975) |

A search of patents filed since 2004 found nothing that claims what the
final or composite clipper does. What was searched, what was read and the
limits of the search are in [docs/patent-review.md](docs/patent-review.md).
It is a screen, not a legal opinion.

## Not built yet

RDS clock time; accented characters in RDS text (it is sent in plain
letters); drift correction for sound cards on different clocks and for
network inputs (network outputs have it; the others slip a few milliseconds
when the clocks have drifted that far); Axia's own Livewire clock and
channel advertisements (Livewire audio in and out works, timed by PTP when
there is a grandmaster); SNMP; a signed Windows installer; different
processing for voice and music (held back: see the patent review).

## Licence

AirProc is free software: you can redistribute it and/or modify it under the
terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any later
version. It comes with no warranty. The full text is in `LICENSE`.

Copyright (C) 2026 the AirProc authors.

Source: https://github.com/itconor/airproc

## Third-party code

`third_party/miniaudio` is miniaudio 0.11.22 (public domain or MIT-0), used
for sound-card access only. `web/assets/inter-latin.woff2` is Inter (SIL OFL
1.1, text beside it). Both may be combined with GPL code. ffmpeg is not part
of AirProc: it is started as a separate program, and a package that carries
it must carry ffmpeg's own licence and say where its source is.
