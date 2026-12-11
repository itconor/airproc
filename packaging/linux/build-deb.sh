#!/bin/sh
# Makes the Debian / Ubuntu package from a built program.
#
#   packaging/linux/build-deb.sh <airproc binary> <version> <out.deb>
#
# Run from the top of the source.  Needs dpkg-deb and fakeroot.  The package
# puts the program in /opt/airproc, settings in /var/lib/airproc, and runs it
# as the service "airproc" under a user of the same name.
set -e
umask 022
bin="$1"; ver="$2"; out="$3"
[ -x "$bin" ] && [ -n "$ver" ] && [ -n "$out" ] || { echo "usage: $0 <airproc binary> <version> <out.deb>"; exit 1; }
here="$(cd "$(dirname "$0")" && pwd)"
top="$(cd "$here/../.." && pwd)"
arch="$(dpkg --print-architecture)"
glibc="$(ldd --version | head -1 | sed -E 's/.* ([0-9]+\.[0-9]+)$/\1/')"
w="$(mktemp -d)"
root="$w/root"
mkdir -p "$root/DEBIAN" "$root/opt/airproc" "$root/lib/systemd/system" "$root/etc/default" "$root/usr/share/doc/airproc"
install -m 755 "$bin" "$root/opt/airproc/airproc"
strip --strip-unneeded "$root/opt/airproc/airproc"
cp -R "$top/web" "$root/opt/airproc/web"
find "$root/opt/airproc/web" -name '._*' -delete
install -m 644 "$top/LICENSE" "$root/opt/airproc/LICENSE.txt"
install -m 644 "$top/docs/https.md" "$root/opt/airproc/HTTPS.txt"
install -m 644 "$top/linux/README.txt" "$root/opt/airproc/README.txt"
install -m 644 "$here/airproc.service" "$root/lib/systemd/system/airproc.service"
install -m 644 "$here/airproc.default" "$root/etc/default/airproc"
cat > "$root/usr/share/doc/airproc/copyright" <<EOT
Format: https://www.debian.org/doc/packaging-manuals/copyright-format/1.0/
Upstream-Name: AirProc
Source: https://github.com/itconor/airproc

Files: *
Copyright: AirProc contributors
License: GPL-3+
 The full text is in /opt/airproc/LICENSE.txt and, on Debian systems, in
 /usr/share/common-licenses/GPL-3.
EOT
find "$root" -type d -exec chmod 755 {} +
find "$root/opt/airproc/web" "$root/usr/share/doc" -type f -exec chmod 644 {} +
for s in postinst prerm postrm; do install -m 755 "$here/$s" "$root/DEBIAN/$s"; done
echo "/etc/default/airproc" > "$root/DEBIAN/conffiles"
size="$(du -sk "$root" | cut -f1)"
cat > "$root/DEBIAN/control" <<EOT
Package: airproc
Version: $ver
Architecture: $arch
Maintainer: AirProc contributors <noreply@github.com>
Installed-Size: $size
Depends: libc6 (>= $glibc), adduser | passwd
Recommends: ffmpeg, curl
Section: sound
Priority: optional
Homepage: https://github.com/itconor/airproc
Description: FM, DAB and streaming broadcast audio processor
 AirProc takes a station's programme audio and gives processed outputs for
 FM (with stereo coder and RDS), DAB and online streams, set up and tuned
 from a web page.  It runs as the service "airproc"; the page is at
 http://127.0.0.1:8740/ and the service's options are in /etc/default/airproc.
 ffmpeg is needed for web-stream inputs and Icecast outputs, curl for
 reading now-playing text from a playout system.
EOT
fakeroot dpkg-deb --build -Zxz "$root" "$out" >/dev/null
echo "Wrote $out (work folder left at $w)"
