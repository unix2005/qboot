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

if [ "${SMOKE_WRITE:-0}" = "1" ]; then
    smoke_id=
    cleanup_write() {
        if [ -n "$smoke_id" ]; then
            curl -fsS -X DELETE "$BASE/dict/$smoke_id" >/dev/null 2>&1 || true
        fi
    }
    trap cleanup_write EXIT

    smoke_code="QBOOT_SMOKE_$(date +%s)"
    smoke_body=$(printf '{"dictType":"QBOOT_TEST","dictCode":"%s","dictLabel":"smoke","dictSort":100,"parentId":0,"isDefault":0,"isStatus":1,"createBy":"qboot","extJson":"{}"}' "$smoke_code")
    smoke_create=$(curl -fsS -X POST -H 'Content-Type: application/json' -d "$smoke_body" "$BASE/dict")
    smoke_id=$(printf '%s' "$smoke_create" | python3 -c 'import sys,json; print(json.load(sys.stdin)["data"]["id"])')

    smoke_update=$(printf '{"dictType":"QBOOT_TEST","dictCode":"%s","dictLabel":"smoke-updated","dictSort":101,"parentId":0,"isDefault":0,"isStatus":0,"modifyBy":"qboot","extJson":"{}"}' "$smoke_code")
    curl -fsS -X PUT -H 'Content-Type: application/json' -d "$smoke_update" "$BASE/dict/$smoke_id" >/dev/null
    curl -fsS -X DELETE "$BASE/dict/$smoke_id" >/dev/null
    echo "ok   write: create/update/delete"
    smoke_id=
fi

echo "dict-service smoke passed"
