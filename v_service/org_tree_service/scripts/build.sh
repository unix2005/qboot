#!/bin/sh
set -eu

BASE=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
BUILD_DIR="$BASE/build"

QBOOT_LIB=${QBOOT_LIB:-/home/qiao/work/qboot/qboot/.install}
JOBS=${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)}

if [ -f "$QBOOT_LIB/lib/cmake/qboot/qboot-config.cmake" ]; then
    QBOOT_CMAKE_DIR="$QBOOT_LIB/lib/cmake/qboot"
elif [ -f "$QBOOT_LIB/qboot-config.cmake" ]; then
    QBOOT_CMAKE_DIR="$QBOOT_LIB"
else
    echo "cannot find qboot-config.cmake under QBOOT_LIB=$QBOOT_LIB" >&2
    echo "example: export QBOOT_LIB=/home/qiao/work/qboot/qboot/.install" >&2
    exit 1
fi

echo "[1/3] cmake configure with qboot: $QBOOT_CMAKE_DIR"
cmake -S "$BASE" -B "$BUILD_DIR" \
    -DCMAKE_BUILD_TYPE=Release \
    -Dqboot_DIR="$QBOOT_CMAKE_DIR"

echo "[2/3] compile"
cmake --build "$BUILD_DIR" --parallel "$JOBS"

echo "[3/3] done: $BUILD_DIR/org_tree_service"
