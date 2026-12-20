# Working with a playout system

AirProc sits between the playout system and the transmitter or the stream
server. There are three things to connect: the audio in, the audio out, and
the now-playing text.

What has been tested is said in each section. The rest is from how these
systems are documented to work and has not been tried by the project;
corrections are welcome.

## The general pattern

- **Audio in.** Either a sound card (the playout computer's output into
  AirProc's input, or a virtual cable when both run on one computer), an
  AES67 or Livewire stream, or a web stream: AirProc can take any Icecast or
  Shoutcast stream as an input, so a playout system that can only stream
  can still be processed.
- **Audio out.** AirProc sends to an Icecast server itself (MP3, AAC or
  Opus), and to sound cards and AES67 / Livewire.
- **Now playing.** Any system that can call a web address when the track
  changes can set the text:

      http://any:PASSWORD@processor:8740/api/nowplaying?artist=ARTIST&title=TITLE

  From the same computer no password is needed
  (`http://127.0.0.1:8740/api/nowplaying?...`). A system that can only write
  a text file can use `--nowplaying-file`. A system that speaks UECP to RDS
  encoders can send that instead (Network page, *RDS data in*; give the
  address of the sending computer there if it is not this one). The text
  goes out as RDS radiotext and as the Icecast stream title.

## AzuraCast and LibreTime

Both are a playout system and an Icecast server in one. The pattern that
works is a loop through the same Icecast server:

1. Have the station stream to a mount that listeners are not given, for
   example `/raw`, at a high bit rate (MP3 320 kbps, or better FLAC or Ogg
   if offered), so the processed stream is not made from an already thin one.
2. In AirProc, add that as a *web stream* input:
   `http://server:8000/raw`.
3. In AirProc, add an Icecast output to the mount listeners use, for example
   `/live`, with the server's source password.
4. Give listeners `/live`.

This loop (a web stream in, Icecast out on the same server) is how the
project's own test stations run, one of them from an AzuraCast stream. In
AzuraCast, mounts are under *Mount Points* and the source password is on the
station's profile; a mount that AirProc feeds must not also be fed by
AzuraCast's own encoder. That last part is from AzuraCast's documentation,
not tested.

Now playing: on the **Station** page, under *Now playing*, choose
**AzuraCast** or **LibreTime** as the playout system and give the server's
address (for AzuraCast also the station's short name, the last part of its
public page address). AirProc then asks the system every ten seconds and
puts the track on RDS and on its Icecast outputs. Nothing has to be set in
the playout system. The line under the Save button says what it read, or
why it could not.

- AzuraCast: tested against AzuraCast's public demo server.
- LibreTime: written from LibreTime's source code and tested with answers
  in its format, not against a running LibreTime. Its public API must be on
  (Settings, General), which it is by default.

If the read fails for a minute, the last title comes off air and the
station's own text goes out until the system answers again.

## Any system that streams to Icecast or Shoutcast

Choose **An Icecast server** and give the server's address and the mount the
playout system sends to. AirProc reads that mount's title from the server's
status page (`/status-json.xsl`), which needs no password. Tested with the
status page of a real Icecast 2.4 server.

For Shoutcast 2, choose **A web address that gives one line of text** and
give `http://server:8000/currentsong?sid=1`. The same choice works with
anything that can show the current track as plain text at an address.
Shoutcast itself has not been tried.

## RadioDJ

RadioDJ plays to a sound card. Run AirProc on the same computer or another
one and connect the audio by sound card or virtual cable.

Now playing: RadioDJ tells AirProc, not the other way round. Choosing
**RadioDJ** on the Station page shows the address to paste, with this
computer's own address filled in. RadioDJ's *Now Playing Info* plugin calls
it on each track change, with `$artist$` and `$title$` put in for you:

    http://127.0.0.1:8740/api/nowplaying?artist=$artist$&title=$title$

It can also write a text file, which `--nowplaying-file` reads. Not tested
by the project.

## Myriad

Myriad Playout plays to sound cards or to Livewire / AES67. AirProc takes
any of those as its input.

Now playing: Myriad tells AirProc. Choosing **Myriad Playout** on the
Station page shows the address to give it. Myriad can write the current item
to a text file and can send it to a web address when the item changes (in
the OCP settings). Point the
web address at `/api/nowplaying` as above, or the text file at
`--nowplaying-file`. Myriad can also drive an RDS encoder over UECP; if
your version sends UECP over UDP, give AirProc a port under *RDS data in*
and send it there. Not tested by the project, and Myriad's menus differ by
version: its own documentation has the exact places.

## Traffic announcements and presets from playout

A playout system that can call a web address can also switch things:

    curl -X POST -H 'X-AirProc: 1' --data-binary 'rds.ta=1' http://127.0.0.1:8740/api/set
    curl -X POST -H 'X-AirProc: 1' 'http://127.0.0.1:8740/api/preset/load?name=Speech%20and%20Talk'

These need a POST with a header, which not every playout system can send.
Loading presets by time of day needs nothing from playout: the Presets page
has a schedule.
