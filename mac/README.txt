AirProc - macOS test build
==========================

An FM / DAB / streaming audio processor. This is an early test build: the
sound has not been tuned by ear yet.

Quick start
-----------
1. Unzip the folder somewhere. Keep "web" and "ffmpeg" beside "airproc".
2. Double-click "airproc". A Terminal window opens and your browser shows
   the tuning page at http://127.0.0.1:8740/
3. On the Overview page press "Change set-up", add inputs and outputs, then
   "Apply changes".

The first time, the only thing set up is an FM output on your default sound
output, so you hear nothing until you add an input. What you set up is
remembered for next time. Opening it a second time just shows the page of
the copy that is running.

To stop it, close the Terminal window.

To use the page from another computer: on the Access page set a password,
then press "Allow access from the network". The page shows the address to
open on the other computer, which asks for the password. macOS may ask
whether to accept incoming connections: allow it. The page is plain http, so
keep it to a network you control or a VPN, or put an https reverse proxy in
front: HTTPS.txt says how.

The first time, macOS may refuse to open it because it is not signed by a
registered developer: right-click "airproc", choose Open, then Open again.
Do the same once for "ffmpeg". macOS asks for microphone access the first
time a sound-card input is used.

Passwords for Icecast servers are kept in your login keychain (look for
"AirProc" in Keychain Access), not in the settings files. Settings are in
the folder .airproc in your home folder.

Secure (https) connections check the server's certificate. For an Icecast
server with a self-signed certificate, choose "Do not check" on its form.

Run  ./airproc --help  in Terminal for the command-line options.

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
The sound-card code is miniaudio (public domain or
MIT-0) and the font is Inter (SIL Open Font License, in web/assets).
ffmpeg is a separate program; see the "ffmpeg-licence" folder.

The presets folder holds ready-made settings, and they are in the page's
preset list from the first start: Christmas for streaming a Christmas
playlist, Hit Music for a dense, loud CHR or hit-music sound.
