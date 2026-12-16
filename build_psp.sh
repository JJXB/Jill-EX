#!/bin/bash
# Build Jill-EX for the PSP inside WSL with PSPSDK.
#
#   bash build_psp.sh            configure, build and pack JillEX-PSP.zip
#   bash build_psp.sh clean      remove port/psp/build
#
# The repository can live on the Windows filesystem (/mnt/c/...) or inside
# WSL; both work.  PSPSDK defaults to ~/pspdev and can be overridden with
# PSPDEV.
set -e

ROOT="$(cd "$(dirname "$0")" && pwd)"
PORT="$ROOT/port/psp"
OUT="$PORT/build"

if [ -z "$PSPDEV" ]; then
    export PSPDEV="$HOME/pspdev"
fi
if [ ! -x "$PSPDEV/bin/psp-gcc" ]; then
    echo "psp-gcc not found under $PSPDEV - set PSPDEV to the PSPSDK root." >&2
    exit 1
fi
export PATH="$PSPDEV/bin:$PATH"
export PSPSDK="$PSPDEV/psp/sdk"

if [ "$1" = "clean" ]; then
    rm -rf "$OUT"
    echo "Cleaned $OUT"
    exit 0
fi

mkdir -p "$OUT"
export PSPDEV
PSP_CMAKE_ARGS=()
if [ -n "$PSP_VITA_COMPAT" ]; then
    PSP_CMAKE_ARGS+=("-DPSP_VITA_COMPAT=$PSP_VITA_COMPAT")
fi
cmake -S "$PORT" -B "$OUT" \
    -DCMAKE_TOOLCHAIN_FILE="$PSPDEV/psp/share/pspdev.cmake" \
    -DCMAKE_BUILD_TYPE=Release "${PSP_CMAKE_ARGS[@]}"
cmake --build "$OUT" --parallel

# --- single distributable zip ------------------------------------------------
# The archive is laid out for direct extraction at the root of the storage
# device: PSP/GAME/JillEX/EBOOT.PBP and JillEX/ (config + game manifests).
echo "[data] building JillEX-PSP.zip"
BUNDLE="$OUT/JillEX-PSP"
rm -rf "$BUNDLE"
mkdir -p "$BUNDLE/PSP/GAME/JillEX"
mkdir -p "$BUNDLE/JillEX/games" "$BUNDLE/JillEX/profiles" "$BUNDLE/JillEX/external" "$BUNDLE/JillEX/modgames"
cp "$OUT/EBOOT.PBP" "$BUNDLE/PSP/GAME/JillEX/EBOOT.PBP"
cp "$PORT/jill.ini" "$BUNDLE/JillEX/jill.ini"
cp "$ROOT"/games/*.game "$BUNDLE/JillEX/games/"
# Optional mod manifests ship in a separate, copiable folder.
if [ -d "$ROOT/modgames" ]; then
    cp "$ROOT"/modgames/*.game "$BUNDLE/JillEX/modgames/" 2>/dev/null || true
fi
cp "$ROOT"/profiles/*.profile "$BUNDLE/JillEX/profiles/"
cp "$ROOT"/profiles/*.pal "$BUNDLE/JillEX/profiles/"
cp "$PORT/PSP-DATA-README.txt" "$BUNDLE/JillEX/README.txt"
if [ -f "$ROOT/DISCLAIMER.txt" ]; then
    cp "$ROOT/DISCLAIMER.txt" "$BUNDLE/JillEX/"
fi

python3 - "$BUNDLE" "$OUT/JillEX-PSP.zip" <<'PY'
import os
import sys
import zipfile

source, target = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(target, "w", zipfile.ZIP_DEFLATED) as z:
    z.writestr("JillEX/external/", "")  # keep the empty pack folder
    for base, _dirs, files in os.walk(source):
        for name in sorted(files):
            full = os.path.join(base, name)
            z.write(full, os.path.relpath(full, source).replace(os.sep, "/"))
PY

# --- release copy ------------------------------------------------------------
RELEASES="$ROOT/Releases"
mkdir -p "$RELEASES"
# These two older, separate artifacts are superseded by the single zip.
rm -f "$RELEASES/JillEX-PSP-EBOOT.PBP" "$RELEASES/JillEX-PSP-data.zip"
cp "$OUT/JillEX-PSP.zip" "$RELEASES/JillEX-PSP.zip"

echo
echo "Built $OUT/EBOOT.PBP"
echo "Built $OUT/JillEX-PSP.zip"
echo "Copied the zip into $RELEASES"
echo
echo "Extract JillEX-PSP.zip at the root of your Memory Stick (ms0:) or PSP Go"
echo "storage (ef0:).  PSP/GAME/JillEX/EBOOT.PBP and JillEX/ land in the right"
echo "places; then add your own jillt/ and ONESIM/ folders inside JillEX/."
echo "See JillEX/README.txt in the archive for details."
