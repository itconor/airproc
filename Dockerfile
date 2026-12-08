# AirProc in a container: the processor and its web page, no sound cards.
#
#   docker build -t airproc .
#   docker run -d --name airproc -p 8740:8740 -v airproc-data:/data \
#       -e AIRPROC_PASSWORD='a long password' airproc
#
# Then open http://<host>:8740/ and log in.  Inputs and outputs that work in
# a container: web streams, Icecast, files and the backup folder (put them in
# /data), and AES67 / Livewire with --network host.  See docs/docker.md.

FROM debian:bookworm-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends g++ cmake make && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY . .
# .git is not copied in; the commit shown on the About page comes from here.
ARG AIRPROC_COMMIT=""
RUN cmake -S . -B /build -DCMAKE_BUILD_TYPE=Release -DAIRPROC_WEB_DIR=web -DAIRPROC_COMMIT="$(echo "$AIRPROC_COMMIT" | cut -c1-7)" \
 && cmake --build /build -j"$(nproc)" \
 && { /build/airproc_selftest > /build/selftest.log; rc=$?; grep -v '^ok' /build/selftest.log; exit $rc; }

FROM debian:bookworm-slim
RUN apt-get update && apt-get install -y --no-install-recommends ffmpeg ca-certificates curl tzdata \
 && rm -rf /var/lib/apt/lists/* \
 && useradd --system --home-dir /data --shell /usr/sbin/nologin airproc \
 && mkdir -p /data && chown airproc:airproc /data
COPY --from=build /build/airproc /build/airproc-offline /build/airproc-tune /opt/airproc/
COPY web /opt/airproc/web
COPY presets /opt/airproc/presets
COPY LICENSE /opt/airproc/LICENSE.txt
USER airproc
VOLUME /data
EXPOSE 8740
HEALTHCHECK --interval=30s --timeout=5s --start-period=20s \
  CMD curl -fs -o /dev/null http://127.0.0.1:8740/api/access || exit 1
ENTRYPOINT ["/opt/airproc/airproc", "--audio-backend", "null", "--bind", "0.0.0.0", "--port", "8740", "--data", "/data", "--web", "/opt/airproc/web"]
