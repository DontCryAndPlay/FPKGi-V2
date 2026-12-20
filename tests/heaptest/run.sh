#!/bin/bash
# Host test of the heap wrappers (src/libc_locks.cpp) with glibc as the "system" allocator.
set -euo pipefail
APP="$(cd "$(dirname "$0")/../.." && pwd)"
docker run --rm -v "$APP":/app -w /app fpkgiv2-hostsmoke:1 bash -c '
g++ -std=c++11 -O1 -g -DHOST_SMOKE -D_DEFAULT_SOURCE -DLOG_FILE=\"/tmp/heaptest.log\" -Itests/hostsmoke/include \
  -Wl,--wrap=malloc,--wrap=free,--wrap=calloc,--wrap=realloc,--wrap=posix_memalign,--wrap=memalign \
  -Wl,--wrap=fopen,--wrap=fdopen,--wrap=fclose,--wrap=fflush,--wrap=__cxa_atexit \
  -o /tmp/heaptest tests/heaptest/heap_test.cpp src/libc_locks.cpp src/threads.cpp src/log.cpp -ldl -lpthread 2>&1 | grep -E "error" || true
/tmp/heaptest
/tmp/heaptest bench
/tmp/heaptest bench cache'
