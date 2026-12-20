#!/bin/bash
# Downloads a 48 MB file from a local range server with slow pieces through the real download
# engine (8 connections, 1 MB pieces) and checks it arrived intact and that slow ranges were split.
set -euo pipefail
APP="$(cd "$(dirname "$0")/../.." && pwd)"
docker run --rm -v "$APP":/app -w /app fpkgiv2-dltest:1 bash -c '
set -e
mkdir -p /user/data/FPKGi /tmp/dl
printf "connections=8\npiece_mb=1\ncurl_buffer_kb=64\n" > /user/data/FPKGi/download_options.txt
head -c 50331648 /dev/urandom > /tmp/dl/src.bin
python3 -I tests/dltest/server.py /tmp/dl/src.bin 8765 4 &
sleep 1
g++ -std=c++11 -O1 -g -DHOST_SMOKE -DHOST_DLTEST -D_DEFAULT_SOURCE -DLOG_FILE=\"/tmp/dl/dl.log\" -Itests/hostsmoke/include \
  -o /tmp/dl/dltest tests/dltest/dltest.cpp src/download.cpp src/tls.cpp src/threads.cpp src/log.cpp src/util.cpp -lcurl -lpthread
time /tmp/dl/dltest http://127.0.0.1:8765/file.bin /tmp/dl/out.bin
cmp /tmp/dl/src.bin /tmp/dl/out.bin && echo "file intact"
grep -E "Download stats|rescue" /tmp/dl/dl.log | tail -3'
