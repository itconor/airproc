AirProc for macOS
=================

An FM / DAB / streaming audio processor. The processing defaults were set by
measurement, not yet by ear.

Quick start
-----------
1. Open the disk image and drag AirProc to Applications.
2. Open AirProc. A waveform icon appears in the menu bar and your browser
   shows the tuning page at http://127.0.0.1:8740/
3. The first time, a set-up guide asks where the audio comes from and where
   it goes. Later, use "Change set-up" on the Overview page.

AirProc has no window of its own. Its menu-bar icon has "Open the AirProc
page", "Show log" and "Quit AirProc". Quitting stops the audio. If the
processor ever stops by itself, the app starts it again.

What you set up is remembered for next time. macOS asks for microphone
access the first time a sound-card input is used, and for local-network
access when AES67 or Livewire is used or the page is opened to the network.

To use the page from another computer: on the Access page set a password,
then press "Allow access from the network". The page shows the address to
open on the other computer, which asks for the password. The page is plain
http, so keep it to a network you control or a VPN, or put an https reverse
proxy in front: HTTPS.txt (in the app's Resources folder, and in the
documentation online) says how.

To start it when you log in: System Settings, General, Login Items, and add
AirProc.

Passwords for Icecast servers are kept in your login keychain (look for
"AirProc" in Keychain Access), not in the settings files. Settings are in
the folder .airproc in your home folder.

Secure (https) connections check the server's certificate. For an Icecast
server with a self-signed certificate, choose "Do not check" on its form.

The processor itself is at AirProc.app/Contents/Helpers/airproc; run it with
--help in Terminal for the command-line options. Its output is in
~/Library/Logs/AirProc.log.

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
ffmpeg is a separate program; see the "ffmpeg-licence" folder in the app's
Resources.
