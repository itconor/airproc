# Inputs and outputs

Everything here can be set on the **Overview** page (*Change set-up*) and is
saved in `io.txt` in the data folder. The same can be given on the command
line; command-line `--input` / `--output` options replace the saved set-up
for that run.

## Inputs and the silence switch-over

Inputs are listed in priority order. The first one that has audio is on air.

- An input below the silence level (-50 dBFS) for the silence time (10 s) is
  passed over, and comes back after the return time (5 s) of audio.
- When every input is silent, the audio files in the **backup folder** play
  in name order, for ever. The folder is read again after each track, so
  files can be added while it runs.
- Switches are a 10 ms crossfade. Each one is logged with the time and shown
  on the Overview page.
- **Hold** keeps one input on air whatever the others do, until released.

The three times are on the Overview page, or `--silence-db`,
`--silence-secs` and `--return-secs`.

An input that arrives too quiet, lopsided, with left and right the wrong way
round or with one channel out of polarity is put right with its **input
tools** on the **Input & AGC** tab: trim, balance, channels and polarity.
Each input keeps its own, a change takes effect without a break, and the
silence switch judges the input after them.

| Input | On the command line | Notes |
|---|---|---|
| Sound card | `--input device:<name or number>` | `device:default` for the system default. `--list-devices` shows the names. |
| Audio file, looped | `--input /path/file.mp3` | WAV, MP3 or FLAC, 20 minutes at most. From the page a file can be uploaded from your own computer (256 MB at most); it is kept in the data folder's `audio` folder. |
| Web stream | `--input https://host/stream` | Any stream ffmpeg can play. https certificates are checked. |
| AES67 | `--input aes67:<address>[:port]` | Port 5004 unless given. |
| Livewire | `--input livewire:<channel>` | |
| Backup folder | `--backup-dir <folder>` | Plays only when every input is silent. |

## Outputs

Each output carries one of four signals:

| Signal | What it is |
|---|---|
| `fm` | 48 kHz audio as an FM receiver would hear it, for monitoring or an analogue exciter input |
| `mpx` | the 192 kHz composite (stereo multiplex with pilot and RDS) for an exciter with an MPX input |
| `dab` | 48 kHz audio for a DAB encoder |
| `stream` | 48 kHz audio for a streaming encoder or Icecast |
| `cue` | presenter monitor: levelled only, about 1 ms behind the input (see [Processing](processing.md)) |

The microphone processor adds `mic1` to `mic4` and `micmix`; see
[Microphones](microphones.md).

| Output | On the command line |
|---|---|
| Sound card | `--output fm:<device>` |
| AES67 | `--output dab:aes67:239.69.83.2:5004` |
| Livewire | `--output fm:livewire:1235` |
| Icecast | `--output stream:icecast://source:password@host:8000/live` |

Devices are picked by name, part of a name, number or `default`. The MPX
device must really run at 192 kHz: if the system resamples it, the stereo
subcarrier and RDS are lost, and the program warns. The first output sets the
pace. Every other sound card, in or out, runs on its own clock: its audio is
resampled by a few parts per million to follow it, and the page shows by how
much (*clock +12 ppm*). Nothing is dropped or repeated for drift. A composite
(MPX) output that does not set the pace is only followed up to 100 ppm, so
that the 19 kHz pilot stays within 2 Hz: put the MPX card first.

## Routing a chain to its own input

Each chain (FM, DAB, Streaming) takes the on-air programme, or an input of
its own chosen in its *Takes* box. A chain's own input that falls silent is
replaced by the on-air programme until it returns. Chains with the same
source share one high-pass and AGC; a chain with its own source gets its own.
A chain can also be **switched off** when the station does not need it (no
FM transmitter, say): it is not processed and its outputs are silent.

## Network audio: AES67 and Livewire

Both are RTP carrying uncompressed PCM at 48 kHz.

    airproc --input livewire:1234 --input aes67:239.69.83.1 --backup-dir /srv/backup \
        --output dab:aes67:239.69.83.2:5004 --output fm:livewire:1235 --net-interface 10.0.0.20

- The receiver makes a first guess at the format from the packet size
  (Livewire live and standard streams, AES67 1 ms, 16 or 24 bit), then
  checks it against the RTP timestamps, which count samples: three packets
  in a row tell it how many frames each one holds, and so how many bytes a
  sample is. That settles sizes that fit both, such as 192 bytes (16-bit
  stereo in 1 ms, or 24-bit stereo in 0.667 ms). The format it settled on
  is shown under the input on the Overview and in the log.
- If that is still wrong, choose 16-bit or 24-bit under "Sample format"
  when adding the input, or put `/l16` or `/l24` on the end of the address
  (`aes67:239.69.83.1:5004/l16`). `/ch<n>` gives the number of channels in
  the stream. Only the first two channels of a wider stream are used.
  Formats announced by SAP are not read yet.
- It follows one sender at a time, drops duplicate packets and counts lost ones.
- Outputs are 24-bit stereo, 1 ms packets for AES67 and 5 ms for Livewire.
  Multicast outputs are announced by SAP; `GET /api/sdp?n=0` gives the
  session description of the first network output. `mpx:aes67:…` sends the
  composite as 192 kHz mono.
- `--net-interface` is this computer's address on the audio network, needed
  when it has more than one. On the page it is the *Audio network interface*
  list on the **Network** tab, which shows every interface the
  computer has; the audio network is usually not the one the page is reached
  on. `--net-ttl` (16) limits how far a multicast
  output travels.
- Each network output keeps some audio in hand between the processing and
  the wire: 150 ms unless set otherwise (`--net-buffer`, or *Network output
  buffer* on the **Network** tab, 20 to 1000 ms).
  If the computer holds the processing up for less than that, nothing is
  heard. If it is held up for longer, the output sends silence for the
  missing part, counts one clock slip, and then carries on in time; the log
  says "Processing fell behind" with how far. The buffer is also the delay
  the output adds, so keep it small where delay matters (a talkback feed,
  a sound card or PTP-locked AES67 on a dedicated machine can take 40 ms) and
  larger on a busy computer or a virtual machine.
- Every network output resamples by a few parts per million (never more than
  600) so the processing clock and the stream clock stay together without
  dropped or repeated audio. The page shows the correction.
- Every network input does the same for the sender's clock. An AES67 or
  Livewire sender does not run at the pace of the processing, with or without
  PTP: the input follows it, and the **Inputs** list shows by how much
  (*clock +12 ppm* means the sender is that much fast). An input keeps 20 ms
  in hand. If the stream arrives too unevenly for that and the input runs
  out, it counts one clock slip and keeps 10 ms more from then on, up to
  120 ms; the list then shows how much is held. A hold-up of the computer
  longer than what is in hand still costs one slip.
- Sound-card inputs and every sound-card output after the first are followed
  the same way. An output that follows keeps 50 ms queued, and 10 ms more
  each time it runs out, up to 150 ms.
- The correction shown moves about: a card hands audio over a block at a
  time, so the level it is steered by moves in steps. The average is the
  real difference between the clocks.
- A web-stream input is followed too, slowly. A web stream sends many
  seconds at once on connecting and then a block or a segment at a time, so
  all of it is kept (up to 40 s), the amount it settles at in the first half
  minute is the amount held from then on, and the list shows it (*13.2 s
  held*). That is also how far behind the station the input runs, as it
  always was. The correction is limited to 300 ppm and takes some minutes to
  find the difference.
- The low-delay microphone path follows its sound card the same way, in both
  directions, when that card is not the one that sets the pace.

AirProc does not take part in Axia's own clock or channel advertisements:
it follows PTP, and channels are given by number on both sides.

### Tested with an Axia xNode

An Axia xNode Analog 4x4 (firmware 2.4.7) on the same network as an Ubuntu
virtual machine running AirProc:

- **PTP**: the xNode set to "PTP/IEEE 1588 ARB clock class 248 + Livewire
  primary master", domain 0. AirProc followed it as grandmaster with 5 to
  8 µs of jitter, and found it again within 3 seconds of its outputs being
  restarted.
- **Output to the xNode**: a Livewire output on channel 102, with an xNode
  destination set to that channel, played out of the xNode's analog line
  output. The page showed the output PTP-locked, correcting by 2 to 3 ppm.
  Listened to on 21 December 2026 with a station's programme on it: the
  xNode's analog output was fed to an IP codec and heard through that
  codec's 48 kbps web stream. It was clean and continuous. That is enough
  to say the path works, not to judge the processing in detail.
- **Input from the xNode**: an xNode source on channel 101 in AES67 mode
  (1 ms packets) was received as AES67 24-bit stereo, 1 ms. Nothing was
  plugged into the xNode's analog input, so only silence came through it.
- **The xNode's own Livewire format**: on 21 December 2026 a second xNode
  source was set to "Standard Stereo" (5 ms packets) and fed, through the
  xNode's mixer, from a Livewire channel the xNode was receiving from a
  sender with no clock lock. AirProc received it as Livewire standard
  stereo, 5 ms: no packets lost and no slips over several minutes on two
  receivers. A 40-second recording of what went into the xNode and what
  came out of it matched sample for sample, 35.5 ms later, so the xNode
  neither dropped nor repeated anything in that time.

On the virtual machine, outputs slipped when the host took the machine's
processor away for more than the output buffer; a reservation, a higher
priority and a larger buffer (see above) dealt with it. The xNode's "Live
Stereo" format, its analog input with real audio on it, and any other Axia
or AES67 equipment have not been tried.

## PTP

With `--ptp` (and `--ptp-domain <n>`, default 0), or *PTP clock* on the
**Network** tab, the program follows the PTP grandmaster on the network, as
AES67 requires. The tab also shows whether the clock is locked. Network outputs then stamp
each packet with the grandmaster's time, send at the grandmaster's rate, and
the session description names it. It is a follower only and adjusts nothing
on the computer.

Timestamps are taken in software: against a simulated grandmaster the clock
was followed to within about 0.1 ms and packet timestamps to within 0.4 ms.
If the grandmaster goes away the last known rate is held. PTP uses UDP ports
319 and 320, which on Linux need root or
`sudo setcap cap_net_bind_service+ep airproc`. Without `--ptp`, outputs run
from this computer's clock, which only suits receivers that lock to the stream.

## Icecast

    airproc --input device:"Studio" --output stream:icecast://source:password@stream.example.com:8000/live

- The user is `source` and the port 8000 unless given. `icecasts://` is
  Icecast over TLS (port 443 unless given).
- Options go on the end:
  `?codec=mp3|aac|opus&bitrate=128&rate=44100&name=My%20Station&genre=Pop&legacy=1`.
  MP3 at 128 kbps and 48 kHz unless set; `legacy=1` for servers older than
  Icecast 2.4; `insecure=1` (*Do not check* on the form) for a server with a
  self-signed certificate.
- Any of the fm, dab or stream signals can be sent, and several mounts at once.
- Now-playing text is sent to the server for MP3 and AAC mounts.
- Encoding and the connection are done by **ffmpeg**. It is started again
  every 5 seconds after a failure, so a server restart heals by itself.
- Passwords are not written to `io.txt`: see
  [Access and security](access-and-security.md#stored-passwords). While an
  output is sending, its password can be seen in the process list by other
  users of the same computer.

## ffmpeg

Web-stream inputs and Icecast outputs need ffmpeg; files and the backup
folder are read without it. It is looked for beside the program first, then
on the PATH; `--ffmpeg <path>` overrides. The macOS and Windows packages
carry a 3 MB audio-only LGPL build (`tools/ffmpeg-build` makes it,
`packaging/ffmpeg` has its licences); on Linux and in Docker the
distribution's ffmpeg is used.
