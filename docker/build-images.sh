#!/bin/bash
# Builds the local docker images the build and test scripts expect:
#   uob-prx-builder:1                      compiler (build.sh, tools/build_polarssl_o2.sh)
#   fpkgiv2-hostsmoke:1, :2, fpkgiv2-dltest:1   host tests (tests/run_tests.sh, tests/*/run.sh)
# usage: docker/build-images.sh [builder|tests]   (no argument: both)
set -euo pipefail
DIR="$(cd "$(dirname "$0")" && pwd)"
what="${1:-all}"
if [ "$what" = all ] || [ "$what" = builder ]; then
    docker build -q -t uob-prx-builder:1 -f "$DIR/uob-prx-builder.Dockerfile" "$DIR"
fi
if [ "$what" = all ] || [ "$what" = tests ]; then
    docker build -q -t fpkgiv2-hostsmoke:1 -t fpkgiv2-hostsmoke:2 -t fpkgiv2-dltest:1 -f "$DIR/host-tests.Dockerfile" "$DIR"
fi
