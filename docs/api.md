# Control API

Everything the page does goes through this API, so anything on the page can
be done from a script or a playout system.

## The rules

- The API is on the page's port (8740 unless `--port` says otherwise).
- From the computer itself no login is needed. From anywhere else, log in
  first (`POST /api/login` with the password as the body, which sets a
  session cookie) or send the password as HTTP Basic with every request:

      curl -u any:password http://studio-pc:8740/api/state

- Every `POST` needs the header `X-AirProc: 1`. A browser on another site
  cannot add it, so a web page somewhere else cannot change your settings.
- Bodies are plain text: `key=value` lines unless a request says otherwise.
- Answers are JSON.
- A view-only login may read and listen, and gets `403 {"error":"view only"}`
  for anything that changes a setting.
- Wrong passwords: after five from one address, `429` for a minute.

      curl -X POST -H 'X-AirProc: 1' --data-binary 'stream.target=-16' \
           -u any:password http://studio-pc:8740/api/set

## Login

| Request | Purpose |
|---|---|
| `GET /api/about` | the version, the git commit it was built from, build date, platform, processor cores, seconds running and whether ffmpeg was found; open to view-only logins |
| `GET /api/access` | whether you are logged in and whether a password is set; once logged in also your role (`engineer` or `viewer`), network access and the address to use from elsewhere |
| `POST /api/login` | body is the password. Sets the session cookie (a week) |
| `POST /api/logout` | ends the session |
| `POST /api/access` | lines of `network=0\|1`, `password=<new>`, `current=<the one in use>` (not needed at the computer itself), `viewer=<view-only password; empty takes it away>`. Passwords need 8 characters or more |

## Settings and presets

| Request | Purpose |
|---|---|
| `GET /api/schema` | every setting with its range and default |
| `GET /api/state` | current settings, station identity, preset names, and the preset in use with whether it has been changed since |
| `POST /api/set` | `key=value` lines. Chain settings start `fm.`, `dab.` or `stream.`; a key without one sets all three |
| `POST /api/preset/save?name=` | save the settings in use as a preset |
| `POST /api/preset/load?name=` | put a preset on air |
| `GET /api/preset/export?name=` | download a saved preset; no name gives the settings in use |
| `POST /api/preset/import?name=&apply=1` | body is a preset file: saved under the name, and with `apply=1` put on air. Missing settings take the defaults; station identity lines are ignored |
| `POST /api/import/sts?apply=1&station=1` | body is a Stereo Tool `.sts` file. Returns what maps onto AirProc's settings; without `apply=1` nothing changes, `station=1` also takes the name, PI and programme type |
| `GET /api/schedule` | presets by time of day |
| `POST /api/schedule` | body: `on=1`, then one line per entry such as `1111100 06:00 Breakfast` (the seven digits are Monday to Sunday). Uses the computer's local time |

## Now playing

| Request | Purpose |
|---|---|
| `GET /api/nowplaying?artist=&title=` | set the now-playing text (RDS radiotext and Icecast metadata) |
| `GET /api/nowplaying?text=` | the same as one line; empty clears it |
| `GET /api/playout` | where now playing is fetched from (`kind`, `url`, `station`), the last `text` read, the last `error`, and its `age` in seconds (-1 = not asked yet) |
| `POST /api/playout` | body `kind=` (`off`, `azuracast`, `libretime`, `icecast`, `text`), `url=`, `station=` (AzuraCast short name, or Icecast mount). Asked every ten seconds; needs the `curl` program, which macOS, Windows 10 and later and nearly every Linux have |

A plain `GET` so that playout systems that can only call a URL can use it.
`--nowplaying-file <file>` does the same from a file the playout system
writes.

## Inputs, outputs and routing

| Request | Purpose |
|---|---|
| `GET /api/inputs` | each input's level and state, what is on air, the outputs, recent switches |
| `POST /api/inputs/fix?input=N&trim=&balance=&channels=&invL=&invR=` | the input tools of input N (its place in the list): `trim` and `balance` in dB, `channels` 0 stereo, 1 swapped, 2 left on both, 3 right on both, 4 mono, `invL` / `invR` 1 or 0. Give only what changes. Takes effect at once |
| `POST /api/set` with `rds.ta=1` (or `rds.tp`, `rds.ms`, `rds.af`, `rds.rtplus`, `delay.fm`, `delay.dab`, `delay.stream`, `cue.gain`) | station settings: traffic flag, alternative frequencies, output delays, presenter monitor level |
| `POST /api/set` with `tone=N` | a test tone in place of the programme: 0 off, 1 1 kHz at -18 dBFS, 2 the same on the left only, 3 FM 400 Hz at 100 %, 4 FM pilot only, 5 FM carrier-null tone. Not saved; off by itself after ten minutes. `tone` is in `/api/meters` |
| `POST /api/inputs/set?force=N` | hold input N on air (`-1` = automatic) |
| `POST /api/inputs/set?silenceDb=&silenceSecs=&returnSecs=` | the switch-over times |
| `POST /api/inputs/set?off=fm\|dab\|stream&value=1\|0` | switch a processing chain off or on |
| `POST /api/route?chain=fm\|dab\|stream&input=N` | the input a chain takes (`-1` = the on-air programme) |
| `GET /api/io`, `POST /api/io` | the inputs-and-outputs set-up as saved in `io.txt`; posting it reopens the inputs and outputs (about a second of silence) |
| `POST /api/inputs/upload?name=<file name>` | body is a WAV, MP3 or FLAC file (256 MB at most), kept in the data folder's `audio` folder. The answer gives the path to use as a looped input |
| `GET /api/sdp?n=` | session description (SDP) of network output n |

## Meters, history and listening

| Request | Purpose |
|---|---|
| `GET /api/meters` | levels, loudness, true peak and gain reduction per band for FM, DAB and streaming |
| `GET /api/history?chain=fm\|dab\|stream&since=T` | one reading a second for the last hour: input peak, loudness, gain reduction, AGC gain |
| `GET /api/spectrum?src=fm\|dab\|stream` | sixth-octave levels of that chain's input and of its output; `src=mpx` gives the FM multiplex in 500 Hz steps to 80 kHz |
| `GET /api/audio?src=in\|fm\|dab\|stream&from=N` | 0.1 s blocks of 48 kHz 16-bit stereo, for the page's Listen button. `in` is the FM chain's unprocessed input; `in-dab` and `in-stream` are the other two chains' |

## Events and alerts

| Request | Purpose |
|---|---|
| `GET /api/events` | the event log, newest first |
| `GET /api/alerts` | where alerts are sent: `{"url":…,"level":1\|2}` |
| `POST /api/alerts` | lines `url=` (empty for nowhere) and `level=1` (warnings and faults) or `2` (faults only) |
| `POST /api/alerts/test` | send a test alert |

An alert is posted to the address as
`{"source":"AirProc","station":…,"level":"fault","message":…}`.

## Microphones

| Request | Purpose |
|---|---|
| `GET /api/mic/schema`, `/api/mic/state`, `/api/mic/meters` | settings, their values, and the meters; `delay` in the meters says whether the low-delay path is running and with what buffers |
| `POST /api/mic/set` | `mic2.gate.range=18` lines; settings shared by all four start `mics.` |
| `POST /api/mic/preset/load?mic=2&name=` | load a voice preset on a microphone (`save` likewise) |
| `GET /api/mic/preset/export?name=`, `POST /api/mic/preset/import?name=` | voice presets as files |
| `POST /api/mic/session/load?name=` | recall a session, for example from a playout system at a programme change (`save` likewise) |
| `GET /api/audio?src=mic1` | listen: `micin1`..`micin4` before processing, `mic1`..`mic4` after, `micmix` |

## Stations and servers

| Request | Purpose |
|---|---|
| `GET /api/stations` | the stations on this server, and on the others in the group |
| `POST /api/stations/add?name=` | add a station here; `&where=auto` puts it on the least busy server in the group. To put it on server n, send it as `/n/<n>/api/stations/add?name=` |
| `POST /api/stations/rename?id=&name=`, `POST /api/stations/remove?id=` | rename or remove one |
| `GET /api/cluster` | this server's name, the group's servers and how each is |
| `POST /api/cluster` | lines `name=`, `key=` or `newkey=1`, `peers=a:port,b:port`, `failover=0\|1`, `failAfter=<seconds>`, `witness=host:port` |

Any request above can be sent to another station by putting `/s/<id>` in
front (`/s/2/api/meters`), and to a station on another server in the group
with `/n/<server>/s/<id>` (`<server>` counts the `peers` list from 0). Both
go through the port of the server you are talking to, after its usual login
check.
