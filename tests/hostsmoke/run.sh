#!/bin/bash
# Builds the UI against host SDL2/FreeType with console APIs stubbed, runs a scripted session
# with the dummy video driver and converts the screenshots to PNG (tests/hostsmoke/out).
set -euo pipefail
APP="$(cd "$(dirname "$0")/../.." && pwd)"
# HOSTSMOKE_ONLY="de,ja,switch" runs just those language tours and keeps the other screenshots.
# HOSTSMOKE_GPU=1 draws through the GLES2 backend (Mesa, host_gpu.cpp) instead of SDL's software renderer.
[ -n "${HOSTSMOKE_ONLY:-}" ] || rm -rf "$APP/tests/hostsmoke/out"
rm -rf "$APP/tests/hostsmoke/work" && mkdir -p "$APP/tests/hostsmoke/out" "$APP/tests/hostsmoke/work"
cp -r "$APP/tests/hostsmoke/data" "$APP/tests/hostsmoke/work/data"
# SANITIZE="-fsanitize=address,undefined" (or thread) builds and runs it under the sanitizers.
docker run --rm --cpus=4 -e SANITIZE="${SANITIZE:-}" -e HOSTSMOKE_ONLY="${HOSTSMOKE_ONLY:-}" -e HOSTSMOKE_GPU="${HOSTSMOKE_GPU:-}" -e HOSTSMOKE_FREE_GB="${HOSTSMOKE_FREE_GB:-}" -e ASAN_OPTIONS=detect_leaks=0:abort_on_error=1 \
    -e UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 -e TSAN_OPTIONS=halt_on_error=0:second_deadlock_stack=1 \
    -v "$APP":/app -w /app fpkgiv2-hostsmoke:1 nice -n 10 bash -c '
set -e
g++ -std=c++11 -O1 -g -Wall $SANITIZE ${SANITIZE:+-fno-omit-frame-pointer} -DHOST_SMOKE -D_DEFAULT_SOURCE \
  -DFPKGI_DIR=\"/app/tests/hostsmoke/work/data/\" -DLOG_FILE=\"/app/tests/hostsmoke/work/smoke.log\" \
  -DAPP0_DIR=\"/app\" -DHOSTSMOKE_COVER=\"/app/sce_sys/icon0.png\" -DHOSTSMOKE_OUT=\"/app/tests/hostsmoke/out\" \
  -Itests/hostsmoke/include $(pkg-config --cflags sdl2) \
  -o tests/hostsmoke/work/smoke tests/hostsmoke/smoke_main.cpp tests/hostsmoke/stubs.cpp \
  src/ui.cpp src/splash.cpp src/assets.cpp src/threads.cpp src/gfx.cpp src/covers.cpp src/content.cpp src/config.cpp src/json.cpp src/updates_eval.cpp src/related.cpp src/util.cpp src/log.cpp src/i18n.cpp src/metadata.cpp src/filters.cpp src/regions.cpp src/install_paths.cpp src/video.cpp src/yuv.cpp \
  src/render.cpp tests/hostsmoke/host_gpu.cpp \
  $(pkg-config --libs sdl2) -lEGL -lGLESv2 -lpthread
SDL_VIDEODRIVER=dummy timeout 1800 tests/hostsmoke/work/smoke'
# FULLRES=1 keeps the 1920x1080 size (to check edges).
SCALE=50%; [ -n "${FULLRES:-}" ] && SCALE=100%
for f in "$APP"/tests/hostsmoke/out/*.bmp; do convert "$f" -resize "$SCALE" "${f%.bmp}.png" && rm "$f"; done
ls "$APP/tests/hostsmoke/out"
