AirProc for Windows
===================

An FM / DAB / streaming audio processor. The processing defaults were set by
measurement, not yet by ear, so please say what you hear.

Quick start
-----------
1. Start AirProc from the Start menu (the installer can also put an icon on
   the desktop). A black window opens: that is the processor.
2. Your browser opens the tuning page at http://127.0.0.1:8740/
3. The first time, a set-up guide asks where the audio comes from and where
   it goes. Later, the Overview page shows the signal flow: press
   "+ Add input" and "+ Add output", then "Apply changes".

What you set up is remembered for next time. Starting it a second time just
shows the page of the copy that is running.

The installer is not signed, so Windows may show "Windows protected your PC"
when you run it: choose "More info" then "Run anyway". The first run of
AirProc may also ask about the firewall; the page only listens on this
computer, so either answer works (allow it if you use AES67, Livewire or
PTP).

Settings, presets and logs are in %APPDATA%\AirProc. Updating or removing
AirProc leaves them alone. To update, run the newer installer: it stops the
running copy, so start AirProc again afterwards.

To stop it, close the black window.

Using the page from another computer
------------------------------------
On the Access page, set a password, then press "Allow access from the
network". The page shows the address to open on the other computer, which
asks for the password. Windows may ask about the firewall at that moment:
allow it. A browser on this PC itself is never asked to log in.

The pages
---------
Overview      the signal flow: inputs, routing, outputs, set-up.
Monitor       an hour of loudness, gain reduction and AGC; the spectrum.
Input & AGC   high-pass and AGC, shared by all three chains.
FM, DAB, Streaming   one page per chain, top to bottom in signal order,
              with that chain's meters at the top.
Station       RDS name and text, now playing, stations and servers.
Microphones   four voice chains, the lead voice and the mix.
Presets       save, load, export, import (also Stereo Tool .sts files),
              and presets by time of day.
Events        what went wrong and when, and where to send alerts.
Access        password, a view-only password, and whether other computers
              may open the page.

More documentation: https://github.com/itconor/airproc/tree/main/docs

Overview page
-------------
The picture runs left to right: inputs, the programme switch, the three
processing chains (FM, DAB, Streaming) and the outputs of each.

- Inputs are in priority order. The first one that has audio is the on-air
  programme; if it goes silent for 10 seconds the next takes over, and the
  backup folder plays when all are silent.
- Each processing chain takes the on-air programme unless you pick an input
  of its own in its "Takes" box. That change is immediate. If that input
  goes silent the chain takes the on-air programme until it is back.
- "Change set-up" lets you add, remove and reorder. Nothing changes until
  "Apply changes"; the audio then stops for about a second.
- "Backup folder and network" holds the backup folder, the network card
  address, and PTP (switch it on for AES67 outputs).

Kinds of input:  sound card, AES67 stream, Livewire channel, web stream
                 (http or https), audio file played in a loop.
Kinds of output: sound card, AES67 stream, Livewire channel, Icecast server
                 (plain or secure/TLS; MP3, AAC or Opus).

Web-stream inputs and Icecast outputs use the ffmpeg.exe in this folder (or
one installed on the computer if it is missing). See "ffmpeg" below.

Secure (https) connections check the server's certificate, using the
certificates Windows trusts. For an Icecast server with a self-signed
certificate, choose "Do not check" on its form.

Icecast passwords are not kept in the settings files. They are stored
encrypted with your Windows account's own key, so only your account on this
PC can read them.

What else to try
----------------
- The Listen button in the page plays Input, FM, DAB or Stream in the browser
  so you can compare them.
- FM, DAB and Streaming each have their own five-band settings on their page.
- FM page: "Clipper drive" is the loudness control for FM.

Other ways to start it
----------------------
"List sound devices.bat"           shows device names and numbers.
"Start with sound card input.bat"  live input from the default recording
                                   device (read the warning it prints).

Everything on the page can also be given on the command line, for example:

  airproc.exe --input device:1 --input "C:\audio\loop.mp3" ^
      --backup-dir "C:\audio\backup" --output fm:0 --output dab:2
  airproc.exe --input livewire:1234 --output dab:aes67:239.69.83.2:5004 --ptp
  airproc.exe --input https://example.com/live.mp3 ^
      --output stream:icecasts://source:password@stream.example.com/live

Inputs and outputs given this way are used for that run instead of the saved
set-up. Run  airproc.exe --help  for every option.

Known limits of this build
--------------------------
- Not yet tested on real sound cards by the author; this is that test.
- File and folder names with characters outside your Windows language's own
  character set may not open.
- A 192 kHz MPX output needs a sound card that really runs at 192 kHz.
- Icecast, and Livewire and PTP with an Axia xNode, have been tested on
  Linux, not yet on Windows. Other AES67 equipment has not been tested.
- The page is plain http, so the password crosses the network unencrypted.
  Fine on a station network or through a VPN; for the internet, put an https
  reverse proxy in front: HTTPS.txt says how.
- While an Icecast output is sending, its password can be seen by other
  programs on this PC that list running programs.

Settings are kept in %APPDATA%\AirProc.

Licence
-------
AirProc is free software under the GNU General Public License, version 3 or
(at your option) any later version. It comes with no warranty. The full text
is in LICENSE.txt. The source code is at
https://github.com/itconor/airproc
The sound-card code is miniaudio (public domain or MIT-0) and the font is
Inter (SIL Open Font License, in web\assets).

ffmpeg
------
ffmpeg.exe in this folder is a separate program from the FFmpeg project
(https://ffmpeg.org), built for audio only and licensed under the GNU Lesser
General Public License version 2.1 or later. Its licences, where its source
is and how it was built are in the "ffmpeg-licence" folder. AirProc starts
it as a separate program and does not contain any of its code. You can
replace it with any other ffmpeg.exe.

Third-party inside AirProc: miniaudio (public domain / MIT-0), Inter font
(SIL OFL).

The presets folder holds ready-made settings, and they are in the page's
preset list from the first start: Christmas for streaming a Christmas
playlist, Hit Music for a dense, loud CHR or hit-music sound.
