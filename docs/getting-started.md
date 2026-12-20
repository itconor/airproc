# Getting started

## Install

Download the installer for your computer from the
[releases page](https://github.com/itconor/airproc/releases).

| System | Installer | Notes |
|---|---|---|
| macOS 11 or later, Intel or Apple silicon | `AirProc-<version>-macos.dmg` | Open it and drag AirProc to Applications. AirProc lives in the menu bar (a waveform icon): open the page or quit from there. ffmpeg is included. |
| Windows 10 or 11, 64-bit | `AirProc-<version>-windows-x64-setup.exe` | Not signed: Windows may say "Windows protected your PC": More info, then Run anyway. Start AirProc from the Start menu. ffmpeg is included. |
| Debian 13, Ubuntu 24.04 or later, x86-64 | `airproc_<version>_amd64.deb` | `sudo apt install ./airproc_<version>_amd64.deb` runs it as a service; the page answers on that computer only until you say otherwise. See [Running as a service](running-as-a-service.md). |
| Docker (amd64 and arm64) | `ghcr.io/itconor/airproc` | See [Docker](docker.md). |

On an older Linux, or a Raspberry Pi without Docker, [build from source](building.md):
it needs only a C++17 compiler and CMake.

## First run

The first time the page opens on a station with no inputs and no outputs, a
set-up guide asks four questions (what the station feeds, where the
programme comes from, what it plays, where the processed audio goes) and
sets the inputs, the outputs and a preset from the answers. It also switches
off the processing chains that feed nothing. It can be run again from the
Overview page (*Set-up guide*); everything it sets can be changed by hand.


Double-click `airproc` (`airproc.exe` on Windows). A terminal window opens
and your browser shows the page at http://127.0.0.1:8740/. Close the terminal
window to stop it. Opening the program a second time just shows the page of
the copy that is already running.

On a server with no sound card, start it with

    ./airproc --audio-backend null

so it does not look for one. `./airproc --help` lists every option.

Settings are kept in `~/.airproc` on macOS and Linux and in
`%APPDATA%\AirProc` on Windows (`--data <folder>` for another place). Copy
that folder to move a station to another computer.

The very first time, the only thing set up is an FM output on the default
sound output, so nothing is heard until an input is added.

## Set up inputs and outputs

![Overview page](images/overview.jpg)

The **Overview** page draws the signal from left to right:

1. **Inputs**, highest priority first. The first one with audio is on air.
   If it is silent for 10 seconds the next takes over; when every input is
   silent the backup folder plays.
2. **Programme**: what is on air now.
3. **Processing**: the FM, DAB and Streaming chains. Each takes the on-air
   programme unless you pick an input of its own in its *Takes* box. A chain
   the station does not need can be switched off.
4. **Outputs** of each chain.

Press **Change set-up**, then **+ Add input** and **+ Add output** beside a
chain, then **Apply changes**. The audio stops for about a second while the
inputs and outputs are reopened; the processing keeps running.

An input can be a sound card, an AES67 or Livewire stream, a web stream
(`http://` or `https://`), or an audio file played in a loop (uploaded from
the browser, up to 256 MB). An output can be a sound card, an AES67 or
Livewire stream, or an Icecast server. Details are in
[Inputs and outputs](inputs-and-outputs.md).

## Pick a sound

Every setting starts at a measured default. The **Presets** tab loads,
saves, exports and imports settings, and can switch presets by time of day.
`presets/Christmas.preset` in the package is a ready-made preset for a
streamed music station; import it from the Presets tab.

To compare, **Compare A / B** keeps two sets of settings, **Hold to compare**
plays the unprocessed input while held, and **Listen** plays any of the
signals in the browser. **Undo** and **Revert** take back changes.

## A tour of the page

The pages are in three groups, chosen at the left of the tab row.

| Group | Tab | What it is for |
|---|---|---|
| Set-up | Overview | Signal flow, set-up, health and loudness at a glance |
| | Station | RDS name and text, now playing, the stations on this program |
| | Network | The AES67 and Livewire network settings, PTP clock, RDS data in, and the servers in this program's group |
| Sound | Monitor | Loudness and gain reduction over the last hour, the spectrum now |
| | Input & AGC | Declipper, high-pass filter, phase rotator, AGC and multiband AGC, shared by all three chains |
| | FM, DAB, Streaming | One page per chain in signal order: source, five bands, output stage, outputs |
| | Microphones | The four-channel voice processor |
| | Presets | Presets, the schedule, export and import |
| System | Events | What went wrong and when it cleared; where alerts go |
| | Assistant | Describe what you hear and get proposed settings to accept or refuse (needs a key of your own; optional) |
| | Access | The page password, view-only password, access from the network |
| | About | Version, licence and where the source is |

On the sound pages, **Basic** shows a few controls per chain (loudness,
density, bass, warmth, presence, treble, stereo width) and **Expert** shows every setting. Each
chain page starts with a strip of its stages, left to right, with what each
is doing now; press a stage to show only its settings. Every setting has a
**?** that explains it.

The top of the page carries the preset, A / B compare and a strip of levels.
It stays in view and folds to one line once you scroll. On a phone the page
becomes one column with the meters in a row that scrolls sideways; on a
tablet the controls are sized for fingers.

![Monitor page](images/monitor.jpg)

## Use the page from another computer

On the **Access** tab set a password, then press **Allow access from the
network**. The page shows the address to open on the other computer, which
asks for the password. The page is plain http: keep it to a network you
control or a VPN, or put [an https proxy](https.md) in front.

## Next

- [Run it as a service](running-as-a-service.md) so it starts with the computer.
- Send now-playing text from your playout system: [Control API](api.md#now-playing).
- Run more than one station, or several servers with failover: [Stations and servers](stations-and-servers.md).
