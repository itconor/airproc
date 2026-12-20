# Access and security

## Who can use the page

- A browser on the computer itself is never asked to log in.
- The page answers on this computer only (127.0.0.1) until **Access** >
  **Allow access from the network** is switched on, which needs a password
  first. `--bind <address>` fixes the listening address for a run; the login
  rule is the same.
- Everything that does not come from the computer itself must log in,
  including a request passed on by a reverse proxy on the same computer. A
  request counts as local only when it comes from loopback, carries no
  forwarding header and asks for `localhost` or `127.x`.
- The password is kept as a salted PBKDF2-SHA256 hash in `access.txt`. A
  login gets a session cookie for a week. Five wrong passwords from one
  address lock that address out for a minute.
- Programs (a playout system sending now-playing text) give the password as
  HTTP Basic with each request: `curl -u any:password …`.
- On a computer with no browser (a server, a container), set the password
  with `--password-file <file>` or the `AIRPROC_PASSWORD` environment
  variable. It is applied at start-up if it differs from the stored one.
- Changing the password logs everyone out.

## View-only password

A second password on the **Access** tab lets someone see the meters, graphs
and events and listen, without being able to change anything. The server
refuses every request from that login that would change a setting. Setting
an empty view-only password takes that login away; changing it logs out
everyone using it.

## https

The page is plain http. On a network you do not control, use a VPN, or put
an https reverse proxy in front of it: [https.md](https.md) has Caddy and
nginx set-ups. Behind a proxy that sends `X-Forwarded-Proto: https` the
session cookie is marked Secure.

## Stored passwords

Icecast passwords and the server-group key are never written to `io.txt`
(it holds `****`) and are never sent back to the page.

| System | Where they are kept |
|---|---|
| macOS | the login keychain |
| Windows | `secrets.txt` in the data folder, encrypted with the account's own key (DPAPI) |
| Linux, Docker | `secrets.txt`, readable by its owner only, not encrypted |

If the store refuses (Windows does when the program is started over SSH with
a key), the password stays in `io.txt` and the page says so. An `io.txt` from
an older version is converted the first time it is read.

On macOS a newly built or updated `airproc` may make the keychain ask whether
it may read the passwords it saved before: allow it.

## Events and alerts

The **Events** tab keeps a log, in `events.log`, of what went wrong and when
it cleared:

- nothing on air, or the backup folder on air;
- an input failed, an output not open or not sending;
- the network clock not locked, audio dropouts;
- a station stopped and restarted, a server in the group not answering, a
  station taken over or handed back.

A fault has to last three seconds before it is logged and be gone for five
(an input: thirty) before it is logged as over.

Under *Alerts* the log can be sent to a web address (a webhook) as JSON
(`source`, `station`, `level`, `message`), for warnings and faults or for
faults only. That uses the `curl` program, which
Windows 10 and later, macOS and nearly every Linux have (and the Docker
image). The address is kept in `alerts.txt`.

## Network ports

| Port | What |
|---|---|
| 8740/tcp | the page and API (`--port`); also how servers in a group reach each other |
| 8741–8755/tcp | extra stations, on 127.0.0.1 only; they answer only the first station's copy, so use `/s/<id>/…` on the main port |
| 8760–8775/tcp | stations taken over from another server, likewise |
| the port you set/udp | RDS data in (UECP), when switched on. UECP has no password: it is taken from this computer only, or from the one address you name, or from anywhere if you write `any` |
| 5004/udp and others | AES67 / Livewire audio, as configured |
| 319, 320/udp | PTP, with `--ptp` |
| 9875/udp | SAP announcements of multicast outputs |

## Other web sites and this computer

A browser on the AirProc computer needs no password. That holds only for the
AirProc page itself: a request that a page on another web site starts is not
treated as "this computer" and is refused. AirProc's own fetches (now playing,
web streams) are marked the same way, so a server that sends them back to
AirProc's own address gets nothing.

Settings, password hashes and `secrets.txt` are made readable by the account
AirProc runs as and nobody else.
