# Docker

The image holds the processor, its web page, the presets and the
distribution's ffmpeg. It opens no sound cards.

What works in a container:

- web-stream inputs, files and the backup folder (put them in `/data`);
- Icecast outputs;
- AES67 and Livewire, and PTP, with the host's network (`--network host`).

## Run it

    echo 'a long password' > password.txt
    docker run -d --name airproc --restart unless-stopped \
        -p 8740:8740 -v airproc-data:/data \
        -v "$PWD/password.txt:/run/secrets/airproc_password:ro" \
        -e TZ=Europe/London \
        ghcr.io/itconor/airproc:latest --password-file /run/secrets/airproc_password

Open `http://<host>:8740/` and log in. Inside a container every browser is
"from the network", so the page always asks for the password.

- The password: `--password-file <file>` (first line), or the environment
  variable `AIRPROC_PASSWORD`. At least 8 characters. It is set each time the
  container starts, so changing the file and restarting changes it.
- `/data` holds the settings, presets, uploaded audio, the backup folder and
  the event log. Keep it on a volume.
- `TZ` sets the clock the preset schedule runs on.
- Options after the image name are added to the program's own:
  `--nowplaying-file /data/nowplaying.txt`, `--ptp`, `--net-interface …`.
- The image's health check asks the page every 30 seconds.

## Compose

`docker/compose.yaml` in the source:

    cd docker
    echo 'a long password' > password.txt
    docker compose up -d

It keeps the password as a Compose secret and the data on a named volume.

## Network audio

AES67 and Livewire are multicast RTP, and PTP uses ports 319 and 320: they
need the host's network, not port mapping.

    docker run -d --name airproc --network host -v airproc-data:/data \
        -e AIRPROC_PASSWORD='a long password' \
        ghcr.io/itconor/airproc:latest --net-interface 10.0.0.20 --ptp

In Compose, replace `ports:` with `network_mode: host`. With the host's
network the page is on the host's port 8740 directly.

## Several stations

Added stations run inside the same container on ports 8741 and up, on its
own loopback address: only 8740 needs to be published. For a group of
servers, each container must be reachable from the others on its published
port; give each server the address and port the others reach it on.

## Build it yourself

    docker build -t airproc .

The build compiles the program, runs the self-test, and makes a slim image
(about 550 MB, most of it ffmpeg). The image on ghcr.io is built for
amd64 and arm64 by `.github/workflows/docker.yml` whenever a release is
published.
