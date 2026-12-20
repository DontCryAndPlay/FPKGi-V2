#!/bin/bash
# Re-signs the self-update test fixtures with a throwaway TEST key (never the production key) and writes its public half to
# tests/selfupdate_test_public_key.txt, which tests/selfupdate_test.cpp verifies against. Run it when tests/games_case.json changes
# (the manifests pin its sha256 and size).
#   usage: tests/resign_selfupdate_fixtures.sh [test_private_key.pem]
# Without a key argument a fresh one is made in a temporary directory and thrown away: the fixtures stay valid, nothing can sign anything else.
set -euo pipefail
cd "$(dirname "$0")/.."
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
KEY="${1:-$TMP/test.pem}"
[ -f "$KEY" ] || openssl ecparam -name prime256v1 -genkey -noout | openssl pkcs8 -topk8 -nocrypt -out "$KEY"
openssl pkey -in "$KEY" -pubout -out tests/selfupdate_test_public_key.txt
URL=https://example.org/FPKGi-V2-2.01.pkg
tools/sign_update.sh tests/games_case.json 2.01 "$URL" "$KEY" test > tests/selfupdate_manifest_ok.json
# valid signature for another version: the manifest claims 9.99
python3 -I -c 'import json,sys; d=json.load(open(sys.argv[1])); d["version"]="9.99"; print(json.dumps(d, indent=2))' \
    tests/selfupdate_manifest_ok.json > tests/selfupdate_manifest_tampered.json
# notes with several lines, accents and a character outside the BMP: signed bytes and parsed bytes must be the same
tools/sign_update.sh tests/games_case.json 2.01 "$URL" "$KEY" $'Arreglos:\n- teclado, ñ, €\n- 😀' > tests/selfupdate_manifest_notes.json
