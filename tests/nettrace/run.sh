#!/bin/bash
# Host test of the socket read-ahead (src/net_trace.cpp) with the same --wrap set as the eboot.
set -euo pipefail
APP="$(cd "$(dirname "$0")/../.." && pwd)"
docker run --rm -v "$APP":/app -w /app fpkgiv2-hostsmoke:1 bash -c '
g++ -std=c++11 -O1 -g -Wl,--wrap=select,--wrap=read,--wrap=close,--wrap=ssl_read -o /tmp/nt \
  tests/nettrace/nettrace_test.cpp src/net_trace.cpp -lpthread && /tmp/nt'
