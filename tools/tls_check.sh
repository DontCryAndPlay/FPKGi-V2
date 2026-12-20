#!/bin/bash
# HTTPS as the console does it: builds curl 7.64.1 and PolarSSL 1.3.9 (the versions the app links, PolarSSL with
# tools/polarssl-x509-trusted-ca.patch, as tools/build_polarssl_o2.sh) for the host, then runs tools/tls_probe.c with
# assets/misc/cacert.pem and the app's curl options against hosts the app uses (must verify) and badssl.com's broken
# certificates (must fail). Needs the network. Extra "label=url" arguments are checked as must-verify too (your own hosts).
# Usage: tools/tls_check.sh [label=url ...]; exit 1 if any result is wrong.
set -euo pipefail
APP="$(cd "$(dirname "$0")/.." && pwd)"
WORK="${TLS_CHECK_WORK:-$HOME/.cache/fpkgi-tls-check}"
POLAR_URL=https://github.com/Mbed-TLS/mbedtls/archive/refs/tags/polarssl-1.3.9.tar.gz
POLAR_SHA=cdff95a7163da4b1952f998222c282e419c683a06c59b42eb8a79e43cbec7ff7
CURL_URL=https://curl.se/download/curl-7.64.1.tar.gz
CURL_SHA=432d3f466644b9416bc5b649d344116a753aeaa520c8beaf024a90cba9d3d35d
stamp="$(cat "$APP/tools/polarssl-x509-trusted-ca.patch" "$APP/tools/tls_probe.c" | sha256sum | cut -c1-16)"

if [ ! -x "$WORK/probe-$stamp" ]; then
    rm -rf "$WORK" && mkdir -p "$WORK/src/polarssl" "$WORK/src/curl" "$WORK/inst/lib" "$WORK/inst/include"
    curl -fsSL --retry 3 -o "$WORK/polarssl.tgz" "$POLAR_URL"
    curl -fsSL --retry 3 -o "$WORK/curl.tgz" "$CURL_URL"
    echo "$POLAR_SHA  $WORK/polarssl.tgz" | sha256sum -c - >/dev/null
    echo "$CURL_SHA  $WORK/curl.tgz" | sha256sum -c - >/dev/null
    tar xzf "$WORK/polarssl.tgz" -C "$WORK/src/polarssl" --strip-components=1
    tar xzf "$WORK/curl.tgz" -C "$WORK/src/curl" --strip-components=1
    patch -s -d "$WORK/src/polarssl" -p1 < "$APP/tools/polarssl-x509-trusted-ca.patch"
    make -s -C "$WORK/src/polarssl/library" -j4 CFLAGS="-O2 -fPIC -I../include -w" >/dev/null
    cp "$WORK/src/polarssl/library/libpolarssl.a" "$WORK/inst/lib/"
    cp -r "$WORK/src/polarssl/include/polarssl" "$WORK/inst/include/"
    (cd "$WORK/src/curl" && ./configure -q --prefix="$WORK/inst" --disable-shared --enable-static --without-ssl \
        --with-polarssl="$WORK/inst" --without-zlib --without-libidn2 --without-nghttp2 --without-brotli --without-librtmp \
        --without-libpsl --without-libssh2 --disable-ldap --disable-ldaps --without-ca-bundle --without-ca-path \
        --disable-manual >/dev/null && make -s -j4 -C lib >/dev/null && make -s -C lib install >/dev/null && make -s -C include install >/dev/null)
    gcc -O1 -I"$WORK/inst/include" -o "$WORK/probe-$stamp" "$APP/tools/tls_probe.c" "$WORK/inst/lib/libcurl.a" "$WORK/inst/lib/libpolarssl.a" -lpthread
fi

CA="$APP/assets/misc/cacert.pem"
P="$WORK/probe-$stamp"
bad=0
must_pass() { "$P" "$CA" "$1" "$2" || bad=1; }
must_fail() { if "$P" "$CA" "$1" "$2"; then echo "  ^ WRONG: this one must fail"; bad=1; fi; }
must_pass "github release (redirect)" "https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain/releases/download/v0.5.2/v0.5.2.tar.gz"
must_pass "raw.githubusercontent" "https://raw.githubusercontent.com/OpenOrbis/OpenOrbis-PS4-Toolchain/master/README.md"
must_pass "store data" "https://web.np.playstation.com/api/graphql/v1/op"
must_pass "store images (cross-signed root)" "https://image.api.playstation.com/"
must_pass "wikipedia" "https://en.wikipedia.org/wiki/Main_Page"
must_pass "creativecommons (cross-signed root)" "https://creativecommons.org/"
must_pass "rsa4096" "https://rsa4096.badssl.com/"
must_pass "ecc384" "https://ecc384.badssl.com/"
for arg in "$@"; do must_pass "${arg%%=*}" "${arg#*=}"; done
must_fail "self-signed" "https://self-signed.badssl.com/"
must_fail "wrong host" "https://wrong.host.badssl.com/"
must_fail "expired" "https://expired.badssl.com/"
must_fail "untrusted root" "https://untrusted-root.badssl.com/"
must_fail "incomplete chain" "https://incomplete-chain.badssl.com/"
[ "$bad" -eq 0 ] && echo "tls_check: ok" || { echo "tls_check: FAILED"; exit 1; }
