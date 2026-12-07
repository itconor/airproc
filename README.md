# AirProc

Open broadcast audio processor: phase rotator, wideband and five-band AGC,
five-band compressor and limiter, loudness and true-peak control, final
clipper, stereo encoder, RDS, composite clipper. The DSP core is a C++17
library with no dependencies and no UI.

Status: early test builds. The processor (`airproc`) runs in real time with a web
tuning interface. It takes any number of inputs with silence
failover to a folder of backup audio files, and drives any number of outputs,
each carrying the FM monitor, the DAB audio, the streaming audio or the
192 kHz MPX. Inputs and outputs can be sound cards or AES67 / Livewire streams
on the network, PTP-locked when a grandmaster is present, and an output can go
straight to an Icecast server.

What has been run for real: a Linux server taking a web stream in, through
the streaming chain, out to Icecast, around the clock, with the page behind
an nginx https proxy. What has not: sound cards and AES67 / Livewire on real
hardware (those have only been run against the test backend and the network
tests), and the FM and DAB chains on air. The defaults were set by
measurement, not by listening.

![Overview page: inputs, the on-air programme, the three processing chains and their outputs](docs/images/overview.jpg)

![Input and AGC page with the meters](docs/images/input-agc.jpg)

![Streaming page](docs/images/streaming.jpg)

Ready-made packages for macOS, Windows and Linux are on the
[releases page](https://github.com/itconor/airproc/releases).

## Build and run

    cmake -S . -B build && cmake --build build -j
    build/airproc_selftest
    build/airproc_nettest                   # AES67, Livewire, PTP lock, drift correction; no sound
    build/airproc --list-devices
    build/airproc --input device:"Studio" --input device:"Satellite" --backup-dir /srv/backup \
        --output mpx:"MPX card" --output dab:"DAB feed" --output stream:"Encoder"
    build/airproc --input loop.mp3          # file loop, listen from the web page
    build/airproc-offline in.wav --mpx mpx.wav --monitor monitor.wav --dab dab.wav --stream stream.wav   # offline, with measurements

Then open http://127.0.0.1:8740/.

**Inputs** are given in priority order with `--input`: `device:<name>` for a
sound card, or a WAV/MP3/FLAC file to loop (20 minutes at most; on the page a
file can be uploaded from your own computer, up to 256 MB). The first
input that has audio is on air. An input below `--silence-db` (-50) for
`--silence-secs` (10) is passed over; it comes back after `--return-secs` (5)
of audio. When every input is silent the files in `--backup-dir` play in name
order, for ever; the folder is read again after each track. Switches are a
10 ms crossfade, are printed with the time and shown on the Inputs & outputs
tab, where an engineer can also hold any input on air and change the three
silence settings.

**Outputs** are given with `--output <fm|dab|stream|mpx>:<device>`, as many as
needed. Devices are picked by name, part of a name, index or `default`. The
MPX device must really run at 192 kHz: if the system resamples it the stereo
subcarrier and RDS are lost, and the program warns. The first output sets the
pace; other devices are on their own clocks and slip against it, which is
counted as a dropout and shown in the page. The old `--in-device`,
`--out-device`, `--out-source` and `--mpx-device` options still work.

**Network audio.** An input can be `aes67:<address>[:port]` (port 5004 unless
given) or `livewire:<channel>`, and an output can name the same in place of a
sound card:

    build/airproc --input livewire:1234 --input aes67:239.69.83.1 --backup-dir /srv/backup \
        --output dab:aes67:239.69.83.2:5004 --output fm:livewire:1235 --net-interface 10.0.0.20

Both are RTP carrying uncompressed PCM at 48 kHz. The receiver works out the
packet format from the packet size (Livewire live and standard streams, AES67
1 ms, 16 or 24 bit); `/l16`, `/l24` or `/ch<n>` on the end of the address
force it, and only the first two channels of a wider stream are used. It
follows one sender at a time, drops duplicate packets and counts lost ones.
Outputs are 24-bit stereo, 1 ms packets for AES67 and 5 ms for Livewire, and
multicast outputs are announced by SAP; `GET /api/sdp?n=0` gives the session
description of the first network output. `mpx:aes67:…` sends the composite as
192 kHz mono. `--net-interface` is this computer's address on the audio
network, needed when it has more than one; `--net-ttl` (16) limits how far a
multicast output travels.

**PTP.** With `--ptp` (and `--ptp-domain <n>`, default 0) the program follows
the PTP grandmaster on the network, as AES67 requires. Network outputs then
stamp each packet with the grandmaster's time in samples, send at the
grandmaster's rate, and the session description names it
(`a=ts-refclk:ptp=IEEE1588-2008:<id>:<domain>`, `a=mediaclk:direct=0`). It is
a follower only and adjusts nothing on the computer. Timestamps are taken in
software: against a simulated grandmaster the clock was followed to within
about 0.1 ms and packet timestamps to within 0.4 ms. If the grandmaster goes
away the last known rate is held. PTP uses UDP ports 319 and 320, which on
Linux need root or `setcap cap_net_bind_service+ep airproc`. Without `--ptp`
outputs run from this computer's clock, which only suits receivers that lock
to the stream.

Every network output resamples by a few parts per million (never more than
600) so that the clock of the processing loop, usually a sound card, and the
clock of the stream stay together without dropped or repeated audio. The page
shows the correction in ppm. Network inputs are not resampled yet: they slip a
few milliseconds when the clocks have drifted that far.

Not tested against hardware: only against the simulated grandmaster in
`airproc_nettest` and between copies of this program. Livewire equipment that
is not in AES67 mode uses Axia's own clock and channel advertisements, which
are not implemented.

**Icecast.** An output can be a streaming server:

    build/airproc --input device:"Studio" --output stream:icecast://source:password@stream.example.com:8000/live

The user is `source` and the port 8000 unless given. Options go on the end:
`?codec=mp3|aac|opus&bitrate=128&rate=44100&name=My%20Station&genre=Pop&legacy=1`
(MP3 at 128 kbps and 48 kHz by default; `legacy=1` for servers older than
Icecast 2.4). Any of the fm, dab or stream signals can be sent, and several
mounts at once. Encoding and the connection are done by **ffmpeg**, which must
be installed or sit beside the program (`--ffmpeg <path>` otherwise); it is
started again every 5 seconds after a failure, so a server restart heals by
itself. Now-playing text (`/api/nowplaying`, `--nowplaying-file`) is sent to
the server's metadata page for MP3 and AAC mounts. While an output is sending, its
password can be seen in the process list by other users of the same
computer. Tested against a stand-in server only, not a real Icecast.

`airproc` options: `--port`, `--bind` (default 127.0.0.1; set a
password on the Access page before opening it to a network), `--data` (settings and
presets, default `~/.airproc`), `--web`, `--nowplaying-file`.

## Inputs, outputs and routing from the page

The page is laid out in signal order: **Overview** (signal flow and set-up),
**Input & AGC**, one page each for **FM**, **DAB** and **Streaming** (source,
five bands, output stage, outputs, with that chain's meters on top),
**Station** (RDS and now playing) and **Presets**.

Everything about inputs and outputs is set on the **Overview** page and
saved in `io.txt` in the data folder; command-line `--input` / `--output`
options, when given, replace it for that run. The tab draws the signal flow:
inputs in priority order, the programme switch (first input with audio, then
the backup folder), the three processing chains and each chain's outputs.

- Each chain (FM, DAB, Streaming) takes the on-air programme, or an input of
  its own chosen in its *Takes* box (`POST /api/route?chain=fm|dab|stream&input=<n>`,
  `-1` for the programme). A chain's own input that falls silent is replaced by
  the on-air programme until it returns. Chains with the same source share one
  high-pass and AGC; a chain with its own source gets its own.
- *Change set-up* edits a draft; *Apply changes* posts it (`POST /api/io`) and
  the inputs and outputs are reopened (about a second of silence). The
  processing itself keeps running.
- Inputs: sound card, AES67, Livewire, web stream (`http://` / `https://`,
  decoded by ffmpeg), looped file. Outputs: sound card, AES67, Livewire,
  Icecast (`icecast://`, or `icecasts://` for TLS).
- ffmpeg is looked for beside the program first, then on the PATH (`--ffmpeg`
  overrides; the page cannot set it). The
  packages carry a 3 MB audio-only LGPL build; `tools/ffmpeg-build` makes it.
- Icecast passwords are never written to `io.txt` (it holds `****`) and are
  never sent back to the page. They are kept in the macOS login keychain, or
  on Windows in `secrets.txt` encrypted with the account's own key (DPAPI).
  On Linux `secrets.txt` is readable by its owner only but not encrypted.
  An `io.txt` from an older version is converted the first time it is read.
  If the store refuses (Windows does when the program is started over SSH
  with a key), the password stays in `io.txt` and the page says so.
- https connections (web-stream inputs, `icecasts://` outputs, their
  now-playing updates) check the server's certificate against the system's
  trusted roots. `insecure=1` on an Icecast address, or *Do not check* on its
  form, turns the check off for a self-signed server. With an ffmpeg built on
  OpenSSL the name on the certificate is not checked when the address is a
  bare IP number.
- With no arguments (a double-click) the program opens the page in the
  browser; if a copy is already running it opens that copy's page and exits.
- The page answers on this computer only until *Access* > *Allow access from
  the network* is switched on, which needs a password first. A browser on the
  computer itself is never asked to log in; everything else is, including a
  request passed on by a reverse proxy on the same computer. The password is
  kept as a salted PBKDF2-SHA256 hash in `access.txt`; a login gets a
  session cookie for a week; five wrong passwords from one address lock that
  address out for a minute. Programs (a playout system sending now-playing
  text) give the password as HTTP Basic with each request. `--bind` fixes
  the listening address for a run; the login rule is the same.
- A second, view-only password (also on the *Access* page) lets someone see
  the meters, graphs and events and listen, without being able to change
  anything. The server refuses every request that would change a setting, and
  does not show such a login the inputs-and-outputs set-up, which can hold
  addresses with passwords in them.
- The page keeps a log of faults (nothing on air, the backup folder on air, an
  input failed, an output not open or not sending, the network clock not
  locked, audio dropouts) and when each cleared, in `events.log`. Under
  *Events* > *Alerts* it can be given a web address (a webhook) to send them
  to; that uses the `curl` program, which Windows 10 and later, macOS and
  nearly every Linux have. The address is kept in `alerts.txt`.
- The page is plain http: on a network you do not control, use a VPN or an
  https reverse proxy in front of it. `docs/https.md` has Caddy and nginx
  set-ups. A request counts as local only when it comes from loopback, has no
  forwarding header and asks for `localhost` or `127.x`; behind a proxy that
  sends `X-Forwarded-Proto: https` the session cookie is marked Secure.

## Microphone chain

A second processor for voices runs beside the programme chains: four
microphones, each with its own chain, input and outputs. It takes no part in
the silence switch-over. Every microphone is delayed by 3.5 ms, whatever is
switched on. Everything is on the **Microphones** tab.

Per microphone, in this order:

| Block | What it does |
|---|---|
| Input | gain, polarity, high-pass filter (fourth order, 20 to 300 Hz) |
| De-esser | finds each "s" by itself and follows where it sits; you set the most it may take off and the width (Q) of the cut |
| Gate | three bands; each is Master (opens the gate for itself and the Slave bands), Slave, Alone or Off. Looks 2 ms ahead so the start of a word is not cut |
| EQ 1 | four bands, each a bell, low shelf or high shelf |
| Leveller | slowly brings every voice to one level, and holds in the gaps |
| Compressor | three bands: threshold, ratio, attack, release and gain for each; below a set level the gain is held, so pauses are not pulled up |
| EQ 2 | four bands, as EQ 1 |
| Limiter | look-ahead brick wall, then output gain |

Between the microphones:

- **Lead voice.** A microphone marked Lead turns the others down while it
  speaks, each by its own amount.
- **Mix.** The microphones marked "In the mix" are added into one signal with
  its own limiter, so it cannot overload. With sharing on, the gain goes to
  whoever is talking, so four open microphones are no noisier than one.

Inputs are any input AirProc can open (sound card, AES67, Livewire, web
stream, looped file), one channel each: `--mic1 "R;device:Desk"` on the
command line, or Inputs and outputs on the tab. Outputs use the signal names
`mic1` to `mic4` and `micmix` with the usual destinations:
`--output mic1:livewire:2001 --output micmix:device:Desk`.

A **voice preset** is the sound of one person (everything in the table) and
can be loaded on any microphone; eight are built in. A **session** is all four
microphones as they stand: who is on each, their sound, who leads, the mix.
Voice presets export and import as small text files. Each microphone also has
Bypass, hear-before and hear-after, two compare memories (A and B) and undo.

| Request | Meaning |
|---|---|
| `GET /api/mic/schema`, `/api/mic/state`, `/api/mic/meters` | settings, their values, and the meters |
| `POST /api/mic/set` | body is `mic2.gate.range=18` lines; shared settings start `mics.` |
| `POST /api/mic/preset/load?mic=2&name=<name>` | load a voice preset on a microphone (`save` and `import` likewise) |
| `POST /api/mic/session/load?name=<name>` | recall a session, for example from a playout system at a programme change (`save` likewise) |
| `GET /api/audio?src=mic1` | listen: `micin1`..`micin4` before processing, `mic1`..`mic4` after, `micmix` |

Not built: sharing presets between processors automatically (export and
import do it by hand), and linking the lead voice across two processors.
Preset files from other makers' voice processors cannot be read.

## Windows build

Builds with Visual Studio 2022 (MSVC) and CMake; the .exe uses the static
runtime, so it needs nothing installed.

    cmake -S . -B build -G "Visual Studio 17 2022" -A x64
    cmake --build build --config Release --parallel
    build\Release\airproc_selftest.exe

A shareable folder is `airproc.exe` + the `web` folder + the files in
`windows/` (launcher .bat files and a README for testers). The program uses a
`web` folder beside itself when there is one. Settings go in
`%APPDATA%\AirProc`. On x86 the FIR loops use SSE and denormals are
flushed to zero; without those two the MSVC build could not keep real time.

## Several servers as one group

Computers running AirProc on the same network can be joined into a group
(Station tab, under Servers). Give each one the same group key and the
addresses of the others. After that:

- every server's stations show on any server's page, and are tuned from it;
- a new station goes on the server you pick, or on the least busy one
  (fewest stations for its number of processor cores);
- each server keeps a copy of the others' station settings (about every
  20 seconds), and when a server has been silent for the set time (10 s
  unless changed) the others start its stations from those copies. They stop
  them again when it is back.

What to know before relying on it:

- A station that has been taken over can only reach inputs and outputs that
  are on the network: AES67, Livewire, web streams, Icecast. A sound card
  stays with its computer.
- There are a few seconds of silence at the takeover, and a short overlap
  when the home server returns. Changes made to a station while it runs
  elsewhere are not copied back.
- With three or more servers, a server takes over only while it can see more
  than half the group. With two there is no such vote; set the address of
  something else on the network (the router) that must answer first, or a
  broken link between the two would have both running the same stations.
- Requests between servers are signed with the group key (HMAC-SHA256 with
  the time and a one-off number), and settings copies are encrypted with it,
  because they hold stream passwords. The rest is plain HTTP, like the page
  itself. Whoever has the key can change anything on every server, so this
  is for a network you trust. The servers' clocks must agree within 30 s.
- A server has to answer on the network to be reached: switch that on under
  Access, which needs a password.

## Control API

| Request | Purpose |
|---|---|
| `GET /api/schema` | every setting with its range and default |
| `GET /api/state` | current settings, station identity, preset names, and the preset in use with whether it has been changed since |
| `GET /api/history?chain=fm\|dab\|stream&since=T` | one reading a second for the last hour: input peak, loudness, gain reduction, AGC gain |
| `GET /api/spectrum?src=fm\|dab\|stream` | sixth-octave levels of the input and of that output; `src=mpx` gives the FM multiplex in 500 Hz steps to 80 kHz |
| `GET /api/events` | the event log, newest first |
| `GET /api/alerts`, `POST /api/alerts` (`url=`, `level=1\|2`), `POST /api/alerts/test` | where alerts are sent |
| `POST /api/inputs/upload?name=<file name>` | body is a WAV, MP3 or FLAC file (256 MB at most); kept in the data folder's `audio` folder, the answer gives the path to use as a looped input |
| `GET /api/meters` | levels, and gain reduction per band for each of FM, DAB and streaming |
| `POST /api/set` | body of `key=value` lines; needs header `X-AirProc: 1` |
| `POST /api/preset/save?name=` / `load?name=` | preset files (`key=value` text) |
| `POST /api/inputs/set?off=fm\|dab\|stream&value=1\|0` | switch a processing chain off or on. A chain that is off is not processed and its outputs are silent; use it for a chain the station does not need |
| `GET /api/stations`, `POST /api/stations/add?name=`, `rename?id=&name=`, `remove?id=` | more than one station. Each added station is another copy of the program, started and watched by the first, with its own settings folder (`station-N` inside the data folder) and the next port up, on this computer only. The page picks a station at the top; a request for station N goes to `/s/N/api/...` on the first station's port and is passed on after the usual login check. Removing a station stops it and leaves its folder |
| `GET /api/cluster`, `POST /api/cluster` (lines: `name=`, `key=` or `newkey=1`, `peers=a:port,b:port`, `failover=0\|1`, `failAfter=`, `witness=host:port`) | the group of servers. `POST /api/stations/add?name=&where=auto` puts a station on the least busy server; `/n/<server>/s/<station>/api/...` is the same request for a station on another server (`<server>` counts the `peers` list from 0) |
| `GET /api/schedule`, `POST /api/schedule` | presets by time of day. The body is text: `on=1`, then a line each such as `1111100 06:00 Breakfast` (the seven digits are Monday to Sunday). At that time on those days the preset is loaded; it stays until the next entry or until someone loads another. The clock is the computer's local time |
| `GET /api/sdp?n=` | session description of network output n |
| `GET /api/preset/export?name=` | download a saved preset; no name gives the settings in use |
| `POST /api/preset/import?name=&apply=1` | body is one of our preset files: saved under the name, optionally put on air. Missing settings take the defaults; station identity lines are ignored |
| `POST /api/import/sts?apply=1&station=1` | body is a Stereo Tool `.sts` file. Returns what maps onto our settings; without `apply=1` nothing changes |
| `GET /api/nowplaying?artist=&title=` or `?text=` | set the radiotext from a playout system; empty clears it |
| `GET /api/inputs` | each input's level and state, what is on air, outputs, recent switches |
| `POST /api/inputs/set?force=N` | hold input N on air (`-1` = automatic); also `silenceDb`, `silenceSecs`, `returnSecs` |
| `GET /api/audio?src=in|fm|dab|stream&from=N` | 0.1 s blocks of 48 kHz 16-bit stereo for the Listen button |

## Signal chain

    48 kHz in -> high-pass -> phase rotator -> gated AGC
      +-> FM:        5-band crossover -> per band slow AGC -> compressor -> limiter -> sum
      |              -> multiplex power limit (optional) -> x4 to 192 kHz with 15 kHz low-pass
      |              -> pre-emphasis -> final clipper -> stereo encoder -> composite clipper
      |              -> + pilot + RDS -> MPX
      +-> DAB:       its own 5-band stage -> drive -> loudness hold (optional)
      |              -> true-peak look-ahead limiter -> DAB output
      +-> Streaming: its own 5-band stage -> drive -> loudness hold (optional)
                     -> true-peak look-ahead limiter -> streaming output

- **Phase rotator** (`rotator.`): all-pass filters that even out lopsided
  waveforms, mostly voices, so the limiters and clippers have less to do.
  Levels and tone are unchanged.
- **Multiband AGC** (`mbagc.`): after the crossover each band is steered
  slowly (seconds) towards a level of its own, so a dull record and a bright
  one reach the compressors with about the same balance. A band may move
  `mbagc.range` dB and sit no further than `mbagc.coupling` dB from the
  average of the five; a band that is nearly empty is left where it is.
- **Loudness** : the meters read programme loudness (ITU-R BS.1770) and true
  peak for every output. `stream.loudness=1` with `stream.target=-16` (and
  the same for `dab.`) slowly trims that output to hold the target, within
  `stream.loudnessRange` dB. With `out.truePeak` on (the default) the DAB and
  streaming limiters hold their ceilings in dBTP, not just sample peak.
- **Multiplex power** (`fm.bs412`, `fm.bs412Target`): holds the 60-second
  multiplex power of ITU-R BS.412 at the target (0 dBr where it is the rule)
  by turning the level into the final clipper down.
- **Speech reading**: the meters show whether the programme looks like a bare
  voice or music. It is a reading only and changes nothing in the sound; see
  `docs/patent-review.md` for why.

On twelve Christmas records the song-to-song loudness spread of the streaming
output was 2.4 dB without the rotator and multiband AGC, 1.7 dB with them and
1.1 dB with the loudness hold on. Measured, not listened to.

### Tuning to a target

`airproc-tune` makes a preset from recordings of the station's own music:

    build/airproc-tune song1.wav song2.wav --loudness -16 --out mine.preset
    build/airproc-tune song1.wav song2.wav --reference liked.wav --chain fm --out mine.preset

It runs the offline processor again and again, each time moving one setting
(drive, compressor thresholds, ratio, make-up and release, and with a
reference the band mix) a step up or down, keeping what brings the result
closer to the loudness asked for or to the reference's loudness, density and
tonal balance, and halving the steps when nothing helps. About a second per
try. It only measures: listen to the result before putting it on air.

FM, DAB and streaming share the high-pass, the phase rotator, the AGC and the
multiband AGC settings. Each has its own
crossover frequencies, compressors, limiters and band mix, under the keys
`fm.`, `dab.` and `stream.` (`dab.band.2.comp.ratio`, `stream.xover.1`). A key
without an output name (`band.2.comp.ratio`) is the older form and sets all
three, so older presets still load.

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
| Stereo multiplex | Pilot-tone system (1961) |
| Composite clipper with pilot protection | US 4,441,199 (1984, expired) |
| RDS | IEC 62106 / EN 50067 (open standard) |

A search of patents filed since 2004 found nothing that claims what the
final or composite clipper does. What was searched, what was read and the
limits of the search are in `docs/patent-review.md`. It is a screen, not a
legal opinion.

## Importing Stereo Tool settings

Presets tab, "Import a file". The importer (`src/sts_import.cpp`) reads the
settings file as text and maps what has a clear meaning from its name and
units: high-pass, wideband AGC times, the newer multiband compressor
(thresholds as a shape across bands, ratio, attack, release, per-band limit
and output level), pre-emphasis, stereo, pilot and RDS levels, and on request
the station name, PI code and programme type. Everything else that is switched
on in the file is listed as not available.

It is an approximation and has not been checked against Stereo Tool's sound:
the unit conversions are inferred from two public settings files and the key
names. It never switches our AGC off and it skips times that are too short to
be real. No Stereo Tool presets are shipped with this project.

## Not built yet

Drift correction between sound cards on different clocks; alerts when an
input fails; RDS clock time, RT+, AF lists, TA switching; now-playing from a
polled URL; stereo enhancer, bass shaping, de-esser; different processing for
voice and music (held back: see `docs/patent-review.md`).

## Licence

AirProc is free software: you can redistribute it and/or modify it under the
terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any later
version. It comes with no warranty. The full text is in `LICENSE`.

Copyright (C) 2026 the AirProc authors.

Source: https://github.com/itconor/airproc

## Third-party code

`third_party/miniaudio` is miniaudio 0.11.22 (public domain or MIT-0), used
for sound-card access only. `web/assets/inter-latin.woff2` is Inter (SIL OFL 1.1, text beside it). Both
may be combined with GPL code. ffmpeg is not part of AirProc: it is started
as a separate program, and a package that carries it must carry ffmpeg's own
licence and say where its source is.
