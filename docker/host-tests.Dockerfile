# Image for the host tests (tests/run_tests.sh and tests/*/run.sh): g++, SDL2 + EGL/GLES headers (the UI is
# built against the host's SDL2 with the console APIs stubbed), mbedtls 2.x (checks the polarssl 1.3 API
# shim for the signed self-update), libcurl (download engine tests) and python3 (local range server).
# docker/build-images.sh tags it fpkgiv2-hostsmoke:1, fpkgiv2-hostsmoke:2 and fpkgiv2-dltest:1, the names
# the test scripts use.
FROM ubuntu:22.04
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update -qq \
    && apt-get install -y -qq --no-install-recommends g++ libsdl2-dev libfreetype-dev libmbedtls-dev \
       libcurl4-openssl-dev pkg-config python3 \
    && rm -rf /var/lib/apt/lists/*
