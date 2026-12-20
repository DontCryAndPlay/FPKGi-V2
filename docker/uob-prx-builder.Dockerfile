# Compiler image for the PS4 build (build.sh, tools/build_polarssl_o2.sh, tools/ci/setup_toolchain.sh):
# Ubuntu 22.04 with clang/lld 12 (the OpenOrbis toolchain targets LLVM 12), make and cmake (curl).
# Tag it uob-prx-builder:1 (docker/build-images.sh does).
FROM ubuntu:22.04
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update -qq \
    && apt-get install -y -qq --no-install-recommends clang-12 lld-12 llvm-12 make cmake binutils ca-certificates \
    && rm -rf /var/lib/apt/lists/* \
    && for t in clang clang++ ld.lld llvm-ar llvm-ranlib llvm-strip; do ln -sf "$(command -v $t-12)" /usr/local/bin/$t; done
