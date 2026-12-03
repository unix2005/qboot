#!/bin/sh
set -eu

BASE=${DICT_SERVICE_URL:-http://127.0.0.1:${Q_SERVER_PORT:-8085}}

check() {
    smoke_name=$1
    smoke_url=$2
    smoke_out=$(curl -fsS --max-time 5 "$smoke_url")
    if printf '%s' "$smoke_out" | grep -q '"code":0\|"status":"up"'; then
        echo "ok   $smoke_name"
    else
        echo "FAIL $smoke_name: $smoke_out" >&2
        exit 1
    fi
}

check health "$BASE/health"
check types "$BASE/dict/types"
check search "$BASE/dict/search?size=5"
check search-filter "$BASE/dict/search?status=1&size=5"

echo "dict-service smoke passed"
