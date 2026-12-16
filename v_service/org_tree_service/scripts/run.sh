#!/bin/sh
set -eu

DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
BASE=$(CDPATH= cd -- "$DIR/.." && pwd)

BIN=${ORG_TREE_SERVICE_BIN:-$BASE/build/org_tree_service}
CFG=${ORG_TREE_SERVICE_CONF:-$BASE/conf/org_tree_service.ini}
MAPPER_DIR=${Q_MAPPER_DIR:-$BASE/mapper}
LOG_DIR=${Q_LOG_DIR:-$BASE/logs}

if [ ! -x "$BIN" ]; then
    echo "org_tree_service not found: $BIN" >&2
    echo "run 'sh scripts/build.sh' first" >&2
    exit 1
fi
if [ ! -f "$CFG" ]; then
    echo "config not found: $CFG" >&2
    exit 1
fi

mkdir -p "$LOG_DIR"
export Q_MAPPER_DIR="$MAPPER_DIR"
export Q_LOG_DIR="$LOG_DIR"

if [ -n "${ORACLE_CLIENT_LIB_DIR:-}" ]; then
    LD_LIBRARY_PATH=$ORACLE_CLIENT_LIB_DIR${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}
    export LD_LIBRARY_PATH
fi

echo "config : $CFG" >&2
echo "mapper : $MAPPER_DIR" >&2
echo "listen : ${Q_SERVER_PORT:-from conf}" >&2

exec "$BIN" "$CFG" "$@"
