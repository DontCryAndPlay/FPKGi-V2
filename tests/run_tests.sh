#!/bin/bash
# Host tests for the pure parts (JSON + update evaluation).
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build/host
g++ -std=c++11 -O1 -Wall -Wextra -o build/host/updates_eval_test tests/updates_eval_test.cpp src/updates_eval.cpp src/json.cpp
./build/host/updates_eval_test tests/updates_eval_case.json tests/games_case.json

# Related content of a game: update + DLCs to offer, dialog options, queue order.
g++ -std=c++11 -O1 -Wall -Wextra -o build/host/related_test tests/related_test.cpp src/related.cpp src/updates_eval.cpp
./build/host/related_test

# Game metadata: store answers, DB files, HTML, locales, content ids.
g++ -std=c++11 -O1 -Wall -Wextra -DMETADATA_PURE -o build/host/metadata_test tests/metadata_test.cpp src/metadata.cpp src/json.cpp
./build/host/metadata_test

# Browse list search and filters: text folding, age/players/features, index and local summary formats.
g++ -std=c++11 -O1 -Wall -Wextra -DMETADATA_PURE -DFILTERS_PURE -o build/host/filters_test tests/filters_test.cpp src/filters.cpp src/metadata.cpp src/json.cpp
./build/host/filters_test

# Region filter: catalog codes vs config.json names, extra codes in the Regions list.
g++ -std=c++11 -O1 -Wall -Wextra -o build/host/regions_test tests/regions_test.cpp src/regions.cpp
./build/host/regions_test

# AvPlayer's memory callbacks: the syscall-free arena allocator (alignment, overlaps, coalescing, exhaustion).
g++ -std=c++11 -O1 -Wall -Wextra -o build/host/arena_test tests/arena_test.cpp
./build/host/arena_test

# Streaming copy out of the decoder's write-combined frame memory (SSE4.1 MOVNTDQA) against memcpy.
g++ -std=c++11 -O2 -o build/host/streamcopy_test tests/streamcopy_test.cpp
./build/host/streamcopy_test

# Which frame goes on which vblank: 60 fps on 59.94 Hz, 30 fps, a slow decoder, a seek, a late frame.
g++ -std=c++11 -O1 -Wall -Wextra -o build/host/pacer_test tests/pacer_test.cpp
./build/host/pacer_test

# GCN texture descriptor patching (zero-copy frames through GL_SCE_texture_resource).
g++ -std=c++11 -O1 -Wall -Wextra -o build/host/gnm_tex_test tests/gnm_tex_test.cpp
./build/host/gnm_tex_test

# Trailer frames: NV12 -> RGB, the GPU blending plan (modelled in 8 bits) and the CPU conversion vs the formula.
g++ -std=c++11 -O1 -Wall -Wextra -o build/host/yuv_test tests/yuv_test.cpp src/yuv.cpp
./build/host/yuv_test

# Where installs land on the console, and BGFT's leftovers cleanup (against a scratch directory).
g++ -std=c++11 -O1 -Wall -Wextra -DHOST_SMOKE -D_DEFAULT_SOURCE -Itests/hostsmoke/include -o build/host/install_paths_test \
  tests/install_paths_test.cpp src/install_paths.cpp src/util.cpp
./build/host/install_paths_test

# Catalog entries: which are kept, and title ids that aren't plain (cleaned, not dropped).
g++ -std=c++11 -O1 -DHOST_SMOKE -D_DEFAULT_SOURCE -Itests/hostsmoke/include -o build/host/content_parse_test tests/content_parse_test.cpp \
  src/content.cpp src/json.cpp src/util.cpp src/log.cpp src/install_paths.cpp src/i18n.cpp src/updates_eval.cpp src/config.cpp src/assets.cpp \
  src/threads.cpp -lpthread
./build/host/content_parse_test

# Self-update signature check against mbedtls 2.x (polarssl 1.3 API via compat-1.3.h).
docker run --rm -v "$PWD":/app -w /app fpkgiv2-hostsmoke:2 bash -c '
g++ -std=c++11 -O1 -Wall -DSELFUPDATE_NO_RUNTIME -Itests/hostcrypto/include -o build/host/selfupdate_test \
  tests/selfupdate_test.cpp src/selfupdate.cpp src/json.cpp src/updates_eval.cpp -lmbedcrypto && ./build/host/selfupdate_test'

# Heap wrappers (early arena, switch to the system allocator, 8 threads).
tests/heaptest/run.sh

# Download engine against a local range server with slow pieces (file must arrive intact).
tests/dltest/run.sh 2>&1 | grep -E "file intact|Download stats|BeginDownload: 0|differ"

# Socket read-ahead (select/read/close wrappers).
tests/nettrace/run.sh

# Adaptive download tuner (connections per host, profile file, old formats).
docker run --rm -v "$PWD":/app -w /app fpkgiv2-dltest:1 bash -c '
g++ -std=c++11 -O1 -g -DHOST_SMOKE -DHOST_DLTEST -D_DEFAULT_SOURCE -DLOG_FILE=\"/tmp/tuner.log\" -Itests/hostsmoke/include \
  -o /tmp/tuner_test tests/dltest/tuner_test.cpp src/tls.cpp src/threads.cpp src/log.cpp src/util.cpp -lcurl -lpthread && /tmp/tuner_test'

# Which HTTPS requests verify the certificate (src/tls_policy.hpp).
g++ -std=c++11 -O1 -Wall -Wextra -o build/host/tls_test tests/tls_test.cpp
./build/host/tls_test

# Hand-written PM4 packets of the GNM test (gnm_test=N) and the registers of its shader.
g++ -std=c++11 -O1 -Wall -Wextra -o build/host/gnm_pm4_test tests/gnm_pm4_test.cpp
./build/host/gnm_pm4_test
# The trailer's compute shader (assets/gnm/nv12_cs.ll): src/gnm_shaders.inc matches it, and its logic converts right (host JIT).
# Needs llvmlite and pyelftools (pip); skipped without them.
if python3 -c 'import llvmlite, elftools' 2>/dev/null; then
    python3 tools/gnm_shaders.py --check
    python3 tools/gnm_shader_check.py
else
    echo "gnm shaders: llvmlite/pyelftools missing, skipped"
fi

# The decoder benchmark's MP4 demux (vdec_bench=N): with VDEC_MP4=<an MP4 head> it is parsed and written as Annex-B for ffmpeg.
# Also the hostile trailers (nesting, huge tables, wrapping offsets and box sizes, absurd sizes), each in a child with a 1 GB limit and a 1 MB stack.
g++ -std=c++11 -O1 -Wall -Wextra -pthread -o build/host/vdec_mp4_test tests/vdec_mp4_test.cpp
./build/host/vdec_mp4_test ${VDEC_MP4:-} ${VDEC_MP4:+build/host/vdec_mp4_out.h264}
