#!/bin/bash
# The toolchain's libpolarssl.a was built at -O0: AES-GCM ran at 24 MB/s and TLS handshakes took
# 2.5-3 s on the console (bignum). This rebuilds the computational objects of the same version
# (PolarSSL 1.3.9, same headers/config as the toolchain) at -O2 and keeps the toolchain's
# platform objects (net, timing, entropy_poll, threading, platform, ...) as they are.
# x509_crt.c gets tools/polarssl-x509-trusted-ca.patch. Output: lib/libpolarssl-o2.a (linked instead of -lpolarssl).
set -euo pipefail
APP="$(cd "$(dirname "$0")/.." && pwd)"
TC="${OO_TC:-$APP/.toolchain}"
URL=https://github.com/Mbed-TLS/mbedtls/archive/refs/tags/polarssl-1.3.9.tar.gz
SHA=cdff95a7163da4b1952f998222c282e419c683a06c59b42eb8a79e43cbec7ff7
FAST="aes aesni arc4 asn1parse asn1write base64 bignum blowfish camellia ccm cipher cipher_wrap ctr_drbg des dhm ecdh ecdsa
      ecp ecp_curves gcm hmac_drbg md md2 md4 md5 md_wrap oid pbkdf2 pem pk pk_wrap pkcs12 pkcs5 pkparse pkwrite rsa ripemd160
      sha1 sha256 sha512 ssl_cache ssl_ciphersuites ssl_cli ssl_srv ssl_tls x509 x509_create x509_crl x509_crt x509_csr
      x509write_crt x509write_csr xtea"

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/src" "$WORK/obj"
curl -sL --max-time 120 -o "$WORK/p.tgz" "$URL"
echo "$SHA  $WORK/p.tgz" | sha256sum -c - >/dev/null
tar xzf "$WORK/p.tgz" -C "$WORK/src" --strip-components=1
# Certificate chains: stop at a trusted CA instead of following the server's chain to a cross-signed root whose old issuer is no
# longer trusted (image.api.playstation.com and Google Trust Services hosts failed that way). tools/tls_check.sh checks it.
patch -s -d "$WORK/src" -p1 < "$APP/tools/polarssl-x509-trusted-ca.patch"
(cd "$WORK/obj" && ar x "$TC/lib/libpolarssl.a")

LIST=""
for o in $FAST; do LIST="$LIST $o"; done
docker run --rm --cpus=4 -v "$TC":/oo:ro -v "$WORK":/w -w /w uob-prx-builder:1 bash -c "
set -e
for o in $LIST; do
  clang --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables -isysroot /oo -isystem /oo/include -O2 \
    -D__ORBIS__ -D__PS4__ -c src/library/\$o.c -o obj/\$o.o
done"
mkdir -p "$APP/lib"
rm -f "$APP/lib/libpolarssl-o2.a"
ar rcs "$APP/lib/libpolarssl-o2.a" "$WORK"/obj/*.o
echo "built $APP/lib/libpolarssl-o2.a"
