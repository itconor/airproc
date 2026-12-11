# Running as a service

For a station that runs day and night, start AirProc when the computer
starts, restart it if it stops, and give it no audio it does not need.

Useful options:

| Option | What it is for |
|---|---|
| `--data <folder>` | settings, presets, logs. Default `~/.airproc`, or `%APPDATA%\AirProc` on Windows |
| `--web <folder>` | the page's files. The packages find their `web` folder beside the program |
| `--port 8740`, `--bind <address>` | where the page answers. `--bind 0.0.0.0` answers on every address |
| `--password-file <file>` | set the page password at start (first line of the file) |
| `--audio-backend null` | open no sound cards: for a server that only uses network audio, web streams and Icecast |
| `--nowplaying-file <file>` | read now-playing text from a file the playout system writes |

## Linux (systemd)

The `.deb` package sets all of this up: the program in `/opt/airproc`, a
user `airproc`, settings in `/var/lib/airproc`, and the service, whose
options are in `/etc/default/airproc`. The rest of this section is for a
copy you built yourself, and explains what the package does.

Make a user for it and a data folder:

    sudo useradd --system --home-dir /var/lib/airproc --shell /usr/sbin/nologin airproc
    sudo mkdir -p /var/lib/airproc && sudo chown airproc:airproc /var/lib/airproc
    sudo mkdir -p /opt/airproc && sudo cp -R airproc web /opt/airproc/      # the program you built and the source's web folder

`/etc/systemd/system/airproc.service`:

    [Unit]
    Description=AirProc broadcast audio processor
    After=network-online.target
    Wants=network-online.target

    [Service]
    User=airproc
    Group=airproc
    ExecStart=/opt/airproc/airproc --audio-backend null --data /var/lib/airproc \
        --web /opt/airproc/web --port 8740 --bind 127.0.0.1
    Restart=always
    RestartSec=3
    NoNewPrivileges=true
    ProtectSystem=strict
    ReadWritePaths=/var/lib/airproc
    ProtectHome=true
    PrivateTmp=true

    [Install]
    WantedBy=multi-user.target

Then:

    sudo systemctl daemon-reload
    sudo systemctl enable --now airproc
    journalctl -u airproc -f

Notes:

- `--bind 127.0.0.1` with an https proxy in front ([https.md](https.md)) is
  the safest set-up. To reach the page directly instead, set a password
  first (`--password-file`, or from a browser on the server through an SSH
  tunnel: `ssh -L 8740:127.0.0.1:8740 server`) and use `--bind 0.0.0.0`.
- For sound cards, drop `--audio-backend null` and add the user to the
  `audio` group.
- For PTP, the program needs ports 319 and 320: add
  `AmbientCapabilities=CAP_NET_BIND_SERVICE` to `[Service]`.
- `ffmpeg` and `curl` come from the distribution (`apt install ffmpeg curl`).

## Windows

The installer's option *Start AirProc when somebody logs in* puts a
shortcut to `airproc.exe` in the Startup folder, which starts it when a user
logs in. (By hand: `Win+R`, `shell:startup`, and make the shortcut there.)

To start it before anyone logs in, use Task Scheduler: a task that runs
`airproc.exe` with its options *At startup*, *Run whether user is logged on
or not*, and *If the task fails, restart every 1 minute*. Run it as the same
account each time: the stored Icecast passwords are encrypted with that
account's key.

## macOS

The simplest is to add AirProc to *System Settings, General, Login Items*:
the app then starts at login, sits in the menu bar and starts the processor
again if it stops.

Without the menu-bar app, a launch agent does the same for the processor alone.
`~/Library/LaunchAgents/org.airproc.plist`:

    <?xml version="1.0" encoding="UTF-8"?>
    <!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
    <plist version="1.0"><dict>
      <key>Label</key><string>org.airproc</string>
      <key>ProgramArguments</key><array>
        <string>/Applications/AirProc.app/Contents/Helpers/airproc</string>
        <string>--port</string><string>8740</string>
      </array>
      <key>RunAtLoad</key><true/>
      <key>KeepAlive</key><true/>
    </dict></plist>

    launchctl load ~/Library/LaunchAgents/org.airproc.plist

## Docker

See [docker.md](docker.md).

## Updating

1. Stop the program (`systemctl stop airproc`, or close it).
2. Replace the program, `web` folder and presets with the new package. The
   data folder is not touched.
3. Start it again.

Settings, presets and the event log are in the data folder; back that up.
On macOS the keychain may ask whether the new program may read the passwords
the old one saved: allow it.
