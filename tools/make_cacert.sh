#!/bin/bash
# Writes assets/misc/cacert.pem, the CA certificates HTTPS verifies against (src/tls.hpp), from the curl project's extract of
# Mozilla's root store (cacert.pem from the curl website, checked against its .sha256): the PEM blocks only, with the extract's date.
# Usage: tools/make_cacert.sh <downloaded cacert.pem>
set -euo pipefail
APP="$(cd "$(dirname "$0")/.." && pwd)"
IN="${1:?usage: $0 <cacert.pem>}"
date="$(grep -m1 -o 'as of: .*' "$IN" | sed 's/^as of: //')"
out="$APP/assets/misc/cacert.pem"
mkdir -p "$(dirname "$out")"
{
    echo "# Mozilla's CA certificates (the curl project's extract, $date): PEM blocks only, written by tools/make_cacert.sh."
    awk '/-----BEGIN CERTIFICATE-----/ { on = 1 } on { print } /-----END CERTIFICATE-----/ { on = 0 }' "$IN"
} > "$out"
echo "$out: $(grep -c 'BEGIN CERTIFICATE' "$out") certificates, $(stat -c %s "$out") bytes"
