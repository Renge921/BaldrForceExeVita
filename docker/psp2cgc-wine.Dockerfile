# Wine container for running Sony's psp2cgc.exe Cg -> GXP shader compiler on Linux/WSL.
# Matches ref/mh3-wii/docker/psp2cgc-wine.Dockerfile.
FROM debian:bookworm-slim

ENV DEBIAN_FRONTEND=noninteractive
ENV WINEPREFIX=/tmp/wine
ENV WINEDEBUG=-all

RUN dpkg --add-architecture i386 \
    && apt-get update \
    && apt-get install -y --no-install-recommends \
        wine \
        wine32:i386 \
        ca-certificates \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /work
ENTRYPOINT ["wine"]
