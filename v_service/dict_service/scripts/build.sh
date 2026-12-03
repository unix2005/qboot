#!/bin/sh
set -eu

BASE=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
ROOT=$(CDPATH= cd -- "$BASE/../.." && pwd)

QBOOT_SRC=${QBOOT_DIR:-$ROOT/qboot}
QBOOT_PREFIX=${QBOOT_PREFIX:-$BASE/.qboot}
QBOOT_BUILD=${QBOOT_BUILD_DIR:-$BASE/.qboot-build}
SERVICE_BUILD=${SERVICE_BUILD_DIR:-$BASE/build}
JOBS=${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)}

if [ ! -d "$QBOOT_SRC" ]; then
    echo "qboot source not found: $QBOOT_SRC" >&2
    echo "set QBOOT_DIR=/path/to/qboot/source" >&2
    exit 1
fi

if [ -z "${ODPI_ROOT:-}" ]; then
    for d in "$HOME/open_src/odpi-26.0.0" /home/qiao/open_src/odpi-26.0.0 \
             /usr/local/opt/odpi /usr/local; do
        if [ -f "$d/include/dpi.h" ]; then
            ODPI_ROOT=$d
            export ODPI_ROOT
            break
        fi
    done
fi

QBOOT_CONFIG="$QBOOT_PREFIX/lib/cmake/qboot/qboot-config.cmake"
if [ ! -f "$QBOOT_CONFIG" ]; then
    echo "[1/2] build and install qboot -> $QBOOT_PREFIX"
    cmake -S "$QBOOT_SRC" -B "$QBOOT_BUILD" \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$QBOOT_PREFIX" \
        -DQ_BUILD_SHARED=ON \
        -DQ_BUILD_HTTP=ON \
        -DQ_BUILD_SAMPLES=OFF \
        -DQ_BUILD_TOOLS=OFF \
        -DQ_BUILD_TESTS=OFF
    cmake --build "$QBOOT_BUILD" -j"$JOBS"
    cmake --install "$QBOOT_BUILD"
else
    echo "[1/2] reuse qboot: $QBOOT_PREFIX"
fi

echo "[2/2] build dict_service"
rm -rf "$SERVICE_BUILD"
cmake -S "$BASE" -B "$SERVICE_BUILD" \
    -DCMAKE_BUILD_TYPE=Release \
    -Dqboot_DIR="$(dirname "$QBOOT_CONFIG")"
cmake --build "$SERVICE_BUILD" -j"$JOBS"

echo "done: $SERVICE_BUILD/dict_service"
