# Building

FPKGi V2 is cross-compiled with the OpenOrbis PS4 Toolchain (clang/lld 12) inside docker; the package is then
assembled and validated on the host with the toolchain's `PkgTool.Core`.

Requirements: Linux x86-64, `docker`, `git`, `curl`, `unzip`, `openssl`, `python3`, `g++` (host tests), and
OpenSSL 1.1 on the host (`libssl1.1`): the toolchain's `PkgTool.Core`, which `build.sh` runs on the host to assemble
the package, does not start with OpenSSL 3 only ("No usable version of libssl was found"; Ubuntu 22.04 and later
ship only 3, the `.deb` of libssl1.1 from Ubuntu's focal security archive works).

```sh
docker/build-images.sh           # docker images: compiler (uob-prx-builder:1) and host tests (fpkgiv2-*)
tools/ci/setup_toolchain.sh      # OpenOrbis toolchain + libraries -> .toolchain/, prebuilt modules -> sce_module/
./build.sh                       # eboot.bin, param.sfo, pkg.gp4, ED1633-PKGI13337_00-0000000000000000.pkg (+ FPKGi-V2_<version>.pkg), pkg_validate
tests/run_tests.sh               # host tests
```

`setup_toolchain.sh` is the reproducible version of what the local compiler image and toolchain directory
contain. Everything it downloads is pinned (version or commit, plus SHA-256 where the file is not a git commit):

| Piece | Source |
|---|---|
| Toolchain | OpenOrbis PS4 Toolchain release v0.5.3, `toolchain-llvm-12.zip` (sha256 `75d1267d...`) |
| zlib (partial), PolarSSL 1.3.9, curl 7.64.1 | `bucanero/oosdk_libraries` at commit `5b86e2d`, with `tools/ci/polarssl-aesni.patch` (defines `__GNUC__` so AES-NI is compiled in) |
| libjbc | `bucanero/ps4-libjbc` at commit `835fe01` |
| `libc.prx`, `libSceFios2.prx`, `right.sprx` | copied from the toolchain's `src/modules/` into the tree (not stored in the repository) |
| `lib/libpolarssl-o2.a` | `tools/build_polarssl_o2.sh` rebuilds the computational objects of PolarSSL 1.3.9 at `-O2` (the toolchain's library is `-O0`), from the public tarball, SHA-256 checked, with `tools/polarssl-x509-trusted-ca.patch` (certificate chains stop at a trusted CA, so a server's cross-signed root doesn't fail); `build.sh` runs it when the file is missing |

The toolchain location is `OO_TC` (default `.toolchain` in the repository). `build.sh` sets the package name,
title id and version at the top (`VERSION`, `TITLE_ID`, `CONTENT_ID`); `VERSION` must equal `SELF_VERSION` in
`src/selfupdate.hpp`.

## Tests

`tests/run_tests.sh` runs, on the host: update evaluation, related content, metadata parsing, search and filters,
regions, install paths, the self-update signature check (against mbedtls with the polarssl 1.3 API shim), the
video colour conversion model, the memory arena and copy helpers, the heap wrappers, the download engine against a
local range server, the socket read-ahead and the adaptive download tuner, which HTTPS requests verify their certificate,
and the trailer's compute shader (`src/gnm_shaders.inc` up to date, its logic run on the host; needs `llvmlite` and
`pyelftools`, skipped without them).

`tools/tls_check.sh` (needs the network) builds the app's curl and PolarSSL for the host and checks, with
`assets/misc/cacert.pem` and the app's options, that the hosts the app uses verify and that badssl.com's broken
certificates (self-signed, wrong host, expired, untrusted root, incomplete chain) are refused.

`tests/hostsmoke/run.sh` (about 8 minutes, needs ImageMagick's `convert`) builds the real UI against the host's SDL2
with the console APIs stubbed, drives it with scripted button presses in several languages and themes and leaves a
screenshot of every screen in `tests/hostsmoke/out/` (`HOSTSMOKE_GPU=1` draws the same runs through the GPU renderer
on Mesa). `python3 tools/i18n_check.py --fonts` validates the
translations in `assets/lang/` (keys, placeholders, plural forms, glyph coverage; needs `fonttools`).

## Releases

See [SELF-UPDATE.md](SELF-UPDATE.md): the workflow in `.github/workflows/build.yml` does all of the above on a
GitHub runner and publishes the package.
