#!/bin/bash
# Writes the signed self-update manifest for a FPKGi V2 package (stdout).
# usage: tools/sign_update.sh <pkg> <version> <pkg_url> <private_key.pem> [notes] > manifest.json
# The signature is ECDSA P-256 over SHA-256 of:
#   "FPKGi-V2-update\n<version>\n<pkg_url>\n<sha256 hex>\n<size>\n<notes>\n"
# (the notes are shown in the update dialog, so they are signed too; empty when not given)
set -euo pipefail
PKG="$1"; VERSION="$2"; URL="$3"; KEY="$4"; NOTES="${5:-}"
SHA=$(sha256sum "$PKG" | cut -d' ' -f1)
SIZE=$(stat -c %s "$PKG")
SIG=$(printf 'FPKGi-V2-update\n%s\n%s\n%s\n%s\n%s\n' "$VERSION" "$URL" "$SHA" "$SIZE" "$NOTES" | openssl dgst -sha256 -sign "$KEY" | base64 -w0)
python3 -I -c 'import json,sys; print(json.dumps({"version":sys.argv[1],"pkg_url":sys.argv[2],"sha256":sys.argv[3],"size":int(sys.argv[4]),"notes":sys.argv[5],"signature":sys.argv[6]}, indent=2))' \
    "$VERSION" "$URL" "$SHA" "$SIZE" "$NOTES" "$SIG"
