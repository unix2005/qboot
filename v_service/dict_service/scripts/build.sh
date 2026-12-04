#!/bin/sh
set -eu

BASE=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
SERVICE_BUILD=${SERVICE_BUILD_DIR:-$BASE/build}
JOBS=${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)}

if [ -z "${QBOOT_LIB:-}" ]; then
    echo "QBOOT_LIB is not set" >&2
    echo "example: export QBOOT_LIB=/home/qiao/q_c_boot/lib" >&2
    exit 1
fi

case "$QBOOT_LIB" in
    */qboot-config.cmake)
        QBOOT_CONFIG=$QBOOT_LIB
        LIBDIR=$(dirname "$QBOOT_LIB")
        ;;
    *.a|*.so|*.so.*|*.dylib)
        LIBDIR=$(dirname "$QBOOT_LIB")
        QBOOT_CONFIG=
        ;;
    *)
        if [ -d "$QBOOT_LIB/lib" ]; then
            LIBDIR=$QBOOT_LIB/lib
        else
            LIBDIR=$QBOOT_LIB
        fi
        QBOOT_CONFIG=
        ;;
esac

LIBDIR=$(CDPATH= cd -- "$LIBDIR" && pwd)

if [ -z "$QBOOT_CONFIG" ]; then
    for c in \
        "$LIBDIR/cmake/qboot/qboot-config.cmake" \
        "$LIBDIR/qboot-config.cmake" \
        "$(dirname "$LIBDIR")/lib/cmake/qboot/qboot-config.cmake"; do
        if [ -f "$c" ]; then
            QBOOT_CONFIG=$c
            break
        fi
    done
fi

if [ -z "${QBOOT_CONFIG:-}" ] || [ ! -f "$QBOOT_CONFIG" ]; then
    echo "cannot find qboot-config.cmake from QBOOT_LIB=$QBOOT_LIB" >&2
    echo "expected: $LIBDIR/cmake/qboot/qboot-config.cmake" >&2
    exit 1
fi

QBOOT_CONFIG_DIR=$(CDPATH= cd -- "$(dirname "$QBOOT_CONFIG")" && pwd)
QBOOT_CONFIG="$QBOOT_CONFIG_DIR/$(basename "$QBOOT_CONFIG")"

echo "[1/1] use installed qboot: $QBOOT_CONFIG"
echo "      lib dir: $LIBDIR"

rm -rf "$SERVICE_BUILD"
cmake -S "$BASE" -B "$SERVICE_BUILD" \
    -DCMAKE_BUILD_TYPE=Release \
    -Dqboot_DIR="$QBOOT_CONFIG_DIR"
cmake --build "$SERVICE_BUILD" -j"$JOBS"

echo "done: $SERVICE_BUILD/dict_service"
