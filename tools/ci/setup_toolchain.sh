#!/bin/bash
# Prepares what the PS4 build needs outside this repository (same recipe as the "build-prx" job of
# UnityOrbisBridge, with every download pinned):
#   1. docker image uob-prx-builder:1 (clang/lld 12, make, cmake)         -> docker/uob-prx-builder.Dockerfile
#   2. $OO_TC (default <repo>/.toolchain): OpenOrbis PS4 Toolchain v0.5.3 (public release, llvm-12 build)
#      + the libraries V2 links: zlib_partial, PolarSSL 1.3.9 (AES-NI patch), curl 7.64.1, libjbc
#   3. the prebuilt modules the package ships, copied from that toolchain into the tree (they are not in
#      the repository): sce_module/libc.prx, sce_module/libSceFios2.prx, sce_sys/about/right.sprx
# Needs: docker, curl, unzip, tar, git, sha256sum. Safe to re-run: $OO_TC/.fpkgi-ready marks a finished toolchain.
set -euo pipefail

APP="$(cd "$(dirname "$0")/../.." && pwd)"
TC="${OO_TC:-$APP/.toolchain}"
JOBS="${JOBS:-4}"

OO_URL=https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain/releases/download/v0.5.3/toolchain-llvm-12.zip
OO_SHA256=75d1267d1ec29300e9b578d620d7a55fe678a8c0faeaeeb416a67e6d692352d2
OOSDK_REPO=https://github.com/bucanero/oosdk_libraries
OOSDK_COMMIT=5b86e2d25e674f64b8dce9aee319a9f8aa6a09ea
JBC_REPO=https://github.com/bucanero/ps4-libjbc
JBC_COMMIT=835fe016ff0ae5dd89b9249f39cc0fe093fd07dd
# CMake toolchain file for curl (bucanero/SDL-PS4, branch ps4)
CMAKE_URL=https://raw.githubusercontent.com/bucanero/SDL-PS4/c3b571b78a7d97d70c621d149b464ad80310788a/cmake/openorbis.cmake
CMAKE_SHA256=7a05c9a9f12a417c4ea6f68febad2e42d10a62ad1a9e0ec191a68c094814da5d

fetch_commit() { # repo commit dir
    git init -q "$3"
    git -C "$3" remote add origin "$1"
    git -C "$3" fetch -q --depth 1 origin "$2"
    git -C "$3" checkout -q FETCH_HEAD
}

echo "== 1/3 docker image uob-prx-builder:1"
"$APP/docker/build-images.sh" builder

if [ ! -f "$TC/.fpkgi-ready" ]; then
    echo "== 2/3 toolchain in $TC"
    case "$TC" in "$APP"/*|/tmp/*|"$HOME"/*) ;; *) echo "refusing to prepare $TC" >&2; exit 2 ;; esac
    WORK="$(mktemp -d)"
    trap 'rm -rf "$WORK"' EXIT
    curl -fsSL --retry 3 -o "$WORK/tc.zip" "$OO_URL"
    echo "$OO_SHA256  $WORK/tc.zip" | sha256sum -c - >/dev/null
    unzip -q "$WORK/tc.zip" -d "$WORK/tc"
    tar xzf "$WORK/tc/toolchain-llvm-12.tar.gz" -C "$WORK/tc"
    rm -rf "$TC"
    mv "$WORK/tc/OpenOrbis/PS4Toolchain" "$TC"

    mkdir -p "$WORK/src"
    fetch_commit "$OOSDK_REPO" "$OOSDK_COMMIT" "$WORK/src/oosdk_libraries"
    fetch_commit "$JBC_REPO" "$JBC_COMMIT" "$WORK/src/ps4-libjbc"
    # clang -cc1 does not predefine __GNUC__, which polarssl's aesni.h needs to compile AES-NI in.
    git -C "$WORK/src/oosdk_libraries" apply "$APP/tools/ci/polarssl-aesni.patch"
    cp "$WORK/src/oosdk_libraries/build_rules.mk" "$TC/build_rules.mk"
    mkdir -p "$WORK/assets"
    curl -fsSL --retry 3 -o "$WORK/assets/openorbis.cmake" "$CMAKE_URL"
    echo "$CMAKE_SHA256  $WORK/assets/openorbis.cmake" | sha256sum -c - >/dev/null

    docker run --rm --cpus="$JOBS" -e OO_PS4_TOOLCHAIN=/oo -e JOBS="$JOBS" \
        -v "$TC":/oo -v "$WORK/src":/src:ro -v "$WORK/assets":/assets:ro \
        uob-prx-builder:1 nice -n 10 bash -euxo pipefail -c '
            mkdir -p /tmp/w && cp -a /src/oosdk_libraries /src/ps4-libjbc /tmp/w/
            cd /tmp/w/oosdk_libraries/zlib_partial   && make install
            cd /tmp/w/oosdk_libraries/polarssl-1.3.9 && make install
            cd /tmp/w/oosdk_libraries/curl-7.64.1
            rm -rf orbis && mkdir orbis && cd orbis
            export POLARSSL_INCLUDE_DIRS=/oo/include POLARSSL_LIBRARY=/oo/lib/libpolarssl.a
            cmake --toolchain /assets/openorbis.cmake .. -DCMAKE_USE_POLARSSL=1 -DUSE_UNIX_SOCKETS=0 \
                  -DENABLE_THREADED_RESOLVER=0 -DENABLE_IPV6=0
            make -j"$JOBS" libcurl
            cp lib/libcurl.a /oo/lib
            cp -R ../include/curl /oo/include/
            cd /tmp/w/ps4-libjbc && make install
        ' >"$WORK/libs.log" 2>&1 || { tail -40 "$WORK/libs.log" >&2; echo "toolchain libraries failed" >&2; exit 1; }
    for f in lib/libz.a lib/libpolarssl.a lib/libcurl.a lib/libjbc.a include/curl/curl.h include/zlib.h include/libjbc.h \
             bin/linux/PkgTool.Core bin/linux/create-gp4 bin/linux/create-fself src/modules/libc.prx; do
        [ -s "$TC/$f" ] || { echo "missing $TC/$f after the toolchain setup" >&2; exit 1; }
    done
    touch "$TC/.fpkgi-ready"
else
    echo "== 2/3 toolchain cached: $TC"
fi

echo "== 3/3 prebuilt modules from the toolchain"
mkdir -p "$APP/sce_module" "$APP/sce_sys/about"
cp "$TC/src/modules/libc.prx" "$TC/src/modules/libSceFios2.prx" "$APP/sce_module/"
cp "$TC/src/modules/right.sprx" "$APP/sce_sys/about/right.sprx"
echo "toolchain ready: OO_TC=$TC"
