# Stations and servers

![Stations, on the Station tab; servers are on the Network tab](images/stations.jpg)

## Several stations from one program

One program can run several stations. Each is a separate processor with its
own inputs, outputs, presets, microphones and schedule, so a fault or a
restart in one does not touch the others.

- Add one on the **Station** tab under *Stations*. It starts at once.
- Pick the station to work on in the box at the top left of the page. The
  page then shows and changes that station only; the choice is kept per
  browser tab.
- Each added station is another copy of the program, started and watched by
  the first: if it stops it is started again within a few seconds, and it
  stops when the first one stops.
- Station *N* keeps its settings in `station-N` inside the data folder and
  listens on this computer only, on the next port up (8741, 8742 …). Requests
  for it go to the first station's port as `/s/N/api/...` and are passed on
  after the usual login check, so only one port needs to be reachable. A
  station's own port answers only the first station's copy: always use
  `/s/N/...` on the main port.
- Removing a station stops it and leaves its settings folder where it is. A
  new station never reuses an old folder.
- Up to 16 stations per computer.

## Several servers as one group

Computers running AirProc on the same network can be joined into a group.
Then:

- every server's stations show in the box at the top of the page on any
  server, grouped by server, and are tuned from it;
- a new station goes on the server you pick, or on the least busy one
  (fewest stations for its number of processor cores);
- each server keeps a copy of the others' station settings, refreshed about
  every 20 seconds, and when a server has been silent for the set time
  (10 seconds unless changed) the others start its stations from those
  copies. They stop them again when it is back.

### Joining servers

On every server:

1. On the **Access** tab, set a password and allow access from the network.
   The servers talk to each other on the page's port (8740).
2. On the **Network** tab, under *Servers*, give the server a name.
3. On the first server press **Make a new key** and copy the key it shows.
   On the others paste it and press **Use this key**.
4. Add the addresses of the other servers (`192.168.0.21:8740`).

The list shows each server as *Answering* with how many of its stations are
copied here, or why not: not answering, a different key, clocks too far
apart, or an older AirProc.

The same can be done with `POST /api/cluster`; see the [API](api.md#stations-and-servers).

### What happens when a server stops

1. After the set time with no answer, the event log on the others says so.
2. Its stations are shared out among the servers still up, in name order, so
   every server works out the same answer without talking. Each starts its
   share from the copy of the settings it keeps (`standby/` in its data
   folder), in a fresh folder under `takeover/`.
3. Those stations show in the box with *from <server>* and run like any
   other. An alert is raised for each.
4. When the server answers again for 5 seconds, the stations stop where they
   were taken over. The server's own copies are already running by then.

### Before relying on it

- A station that has been taken over can only reach inputs and outputs that
  are on the network: AES67, Livewire, web streams, Icecast. A sound card
  stays with its computer.
- There are a few seconds of silence at the takeover (the set time plus the
  start-up), and a short overlap when the home server returns.
- Changes made to a station while it runs elsewhere are not copied back.
- With **three or more servers**, a server takes over only while it can see
  more than half the group, so a server that has lost its own network does
  nothing.
- With **two servers** there is no such vote: neither can tell "the other has
  stopped" from "the link between us is down". Set *an address that must
  answer first*: something else on the network such as the router
  (`192.168.0.1:80`). Without it a broken link would have both running the
  same stations.
- The servers' clocks must agree to within 30 seconds (use NTP).
- Up to 16 taken-over stations per server, on ports 8760 to 8775 on its own
  loopback address.

### Security

Requests between servers are signed with the group key (HMAC-SHA256 over the
time, a one-off number, the method, the path, the body and the name of the
server it is for), so no password crosses the network and a recorded request
cannot be sent again, to the same server or to another one of the group.
Answers are signed too, so something else answering at a server's address
cannot pass for it. All servers of a group must run a version with this
(anything after 0.1.0's test builds): an older one is shown as "does not
prove it holds the group key" until it is updated. Give each server its own
name. The
settings copies are encrypted with a key derived from the group key, because
they hold Icecast passwords. The page itself is still plain http. Whoever has
the group key can change anything on every server: treat it like the
password, and use the group on a network you trust.

The key is kept in the same password store as the Icecast passwords (see
[Access and security](access-and-security.md#stored-passwords)).

## Tested so far

Two servers, macOS and Linux, on one network, with no audio devices:
joining, remote control, placement, takeover and give-back both ways. Not yet
with real audio through a takeover, three or more servers, or Windows.
