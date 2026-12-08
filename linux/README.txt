AirProc - Linux test build (x86-64)
===================================

An FM / DAB / streaming audio processor. This is an early test build: the
sound has not been tuned by ear yet.

Built on Ubuntu 24.04. It needs glibc 2.39 or newer (Ubuntu 24.04, Debian 13
and later); on an older system, build it from the source instead.

Quick start
-----------
1. Unpack the folder somewhere. Keep "web" beside "airproc".
2. Install ffmpeg from your distribution (for example: sudo apt install
   ffmpeg). It is needed for web-stream inputs and Icecast outputs.
3. Run  ./airproc  and open http://127.0.0.1:8740/ in a browser.
4. On the Overview page press "Change set-up", add inputs and outputs, then
   "Apply changes".

On a server with no sound card, start it with

    ./airproc --audio-backend null

and use web-stream or AES67 / Livewire inputs and Icecast or network
outputs. This is how the project's own test station runs: web stream in,
streaming chain, Icecast out.

Settings are kept in ~/.airproc ( --data <folder> for another place).
Run  ./airproc --help  for every option.

To use the page from another computer: on the Access page set a password,
then press "Allow access from the network". The page is plain http, so keep
it to a network you control or a VPN, or put an https reverse proxy in
front: HTTPS.txt says how.

The presets folder holds ready-made settings, and they are in the page's
preset list from the first start: Christmas for streaming a Christmas
playlist, Hit Music for a dense, loud CHR or hit-music sound.

Known limits of this build
--------------------------
- Sound cards on Linux have not been tested by the author.

Documentation
-------------
https://github.com/itconor/airproc/tree/main/docs covers every page,
running it as a service, the control API and building it.

Licence
-------
AirProc is free software under the GNU General Public License, version 3 or
(at your option) any later version. It comes with no warranty. The full text
is in LICENSE.txt. The source code is at
https://github.com/itconor/airproc
The sound-card code is miniaudio (public domain or MIT-0) and the font is
Inter (SIL Open Font License, in web/assets). ffmpeg is a separate program
and is not included in this package.
