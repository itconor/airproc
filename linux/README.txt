AirProc for Linux (x86-64)
==========================

An FM / DAB / streaming audio processor. The processing defaults were set by
measurement, not yet by ear.

Built on Ubuntu 24.04. It needs glibc 2.39 or newer (Ubuntu 24.04, Debian 13
and later); on an older system, build it from the source instead.

The package
-----------
    sudo apt install ./airproc_<version>_amd64.deb

puts the program in /opt/airproc and runs it as the service "airproc", under
a user of the same name, with its settings in /var/lib/airproc. ffmpeg and
curl are installed with it when apt is asked to install recommended
packages (the default): ffmpeg is needed for web-stream inputs and Icecast
outputs, curl for reading now-playing text from a playout system.

The page is at http://127.0.0.1:8740/ on that computer. As installed it
answers only there and opens no sound card. /etc/default/airproc holds the
service's options and says how to use sound cards and how to reach the page
from another computer; the quickest way is an SSH tunnel:

    ssh -L 8740:127.0.0.1:8740 the-server      then open http://127.0.0.1:8740/

    sudo systemctl restart airproc       after changing the options
    journalctl -u airproc -f             what it is saying

"sudo apt remove airproc" keeps the settings; "sudo apt purge airproc"
removes them and the user as well.

Running it by hand
------------------
    /opt/airproc/airproc --help

lists every option. Run as yourself it keeps its settings in ~/.airproc.
Stop the service first if both would use port 8740.

The page is plain http, so keep it to a network you control or a VPN, or put
an https reverse proxy in front: /opt/airproc/HTTPS.txt says how.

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
