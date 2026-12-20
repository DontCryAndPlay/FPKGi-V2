#!/bin/bash
# FPKGi V2 native: compiles eboot.bin in the uob-prx-builder container, then builds and
# validates the FPKG on the host (PkgTool.Core pkg_build fails inside the container: libssl).
set -euo pipefail

APP="$(cd "$(dirname "$0")" && pwd)"
TC="${OO_TC:-$APP/.toolchain}"
PKGTOOL="$TC/bin/linux/PkgTool.Core"
CREATE_GP4="$TC/bin/linux/create-gp4"

TITLE="FPKGi V2"
VERSION="2.00"
TITLE_ID="PKGI13337"
CONTENT_ID="ED1633-PKGI13337_00-0000000000000000"

cd "$APP"

if [ "${1:-}" = "clean" ]; then
    rm -rf build eboot.bin pkg.gp4 sce_sys/param.sfo ./*.pkg
    exit 0
fi

# PolarSSL at -O2 (the toolchain's is -O0): built once into lib/.
[ -f lib/libpolarssl-o2.a ] || tools/build_polarssl_o2.sh

echo "== 1/4 eboot.bin (docker, 4 CPUs, nice) =="
docker run --rm --cpus=4 -v "$TC":/oo:ro -v "$APP":/app -w /app -e OO_PS4_TOOLCHAIN=/oo \
    uob-prx-builder:1 nice -n 10 make -j4 eboot.bin

echo "== 2/4 param.sfo =="
SFO=sce_sys/param.sfo
rm -f "$SFO"
"$PKGTOOL" sfo_new "$SFO"
"$PKGTOOL" sfo_setentry "$SFO" APP_TYPE --type Integer --maxsize 4 --value 1
"$PKGTOOL" sfo_setentry "$SFO" APP_VER --type Utf8 --maxsize 8 --value "$VERSION"
# ATTRIBUTE 0x2: "Enter Button Assignment for the common dialog: Cross button" (psdevwiki / LibOrbisPkg): the system
# keyboard (IME dialog) confirms with Cross like the app's own UI, whatever the console's enter-button setting.
"$PKGTOOL" sfo_setentry "$SFO" ATTRIBUTE --type Integer --maxsize 4 --value 2
# "gde" as every Piglet (GLES2) title: with "gd" Piglet's eglGetDisplay fails (renderer "gpu").
"$PKGTOOL" sfo_setentry "$SFO" CATEGORY --type Utf8 --maxsize 4 --value 'gde'
"$PKGTOOL" sfo_setentry "$SFO" CONTENT_ID --type Utf8 --maxsize 48 --value "$CONTENT_ID"
"$PKGTOOL" sfo_setentry "$SFO" DOWNLOAD_DATA_SIZE --type Integer --maxsize 4 --value 0
"$PKGTOOL" sfo_setentry "$SFO" SYSTEM_VER --type Integer --maxsize 4 --value 0
"$PKGTOOL" sfo_setentry "$SFO" TITLE --type Utf8 --maxsize 128 --value "$TITLE"
"$PKGTOOL" sfo_setentry "$SFO" TITLE_ID --type Utf8 --maxsize 12 --value "$TITLE_ID"
"$PKGTOOL" sfo_setentry "$SFO" VERSION --type Utf8 --maxsize 8 --value "$VERSION"

echo "== 3/4 pkg.gp4 + pkg_build =="
FILES="eboot.bin sce_sys/about/right.sprx sce_sys/param.sfo sce_sys/icon0.png sce_sys/pic0.png sce_sys/pic1.png sce_sys/pic0.dds sce_sys/pic1.dds"
for f in sce_module/*.prx assets/fonts/* assets/images/* assets/lang/*.json assets/misc/*; do
    [ "$f" = assets/lang/en.json ] && continue # English is the source text in the code; en.json is only the key list
    FILES="$FILES $f"
done
rm -f pkg.gp4 "$CONTENT_ID.pkg"
"$CREATE_GP4" -out pkg.gp4 --content-id="$CONTENT_ID" --files "$FILES"
# create-gp4 only declares assets/{audio,fonts,images,misc,videos}: add assets/lang (the translations).
sed -i 's|^\(\s*\)<dir targ_name="images" />|&\n\1<dir targ_name="lang" />|' pkg.gp4
grep -q 'targ_name="lang"' pkg.gp4 || { echo "pkg.gp4: assets/lang dir not added" >&2; exit 1; }
"$PKGTOOL" pkg_build pkg.gp4 .

echo "== 4/4 pkg_validate =="
VALIDATE_LOG=build/pkg_validate.log
mkdir -p build
"$PKGTOOL" pkg_validate "$CONTENT_ID.pkg" | tee "$VALIDATE_LOG"
if grep -qiE "fail|error|invalid" "$VALIDATE_LOG"; then
    echo "pkg_validate reported problems" >&2
    exit 1
fi
# The published name (releases, the signed manifest's URL): FPKGi-V2_<version>.pkg; the Content ID inside is the same.
cp "$CONTENT_ID.pkg" "FPKGi-V2_$VERSION.pkg"
ls -la "$APP/$CONTENT_ID.pkg" "$APP/FPKGi-V2_$VERSION.pkg"
