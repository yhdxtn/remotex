#!/bin/sh
set -eu
[ "$#" -eq 2 ] && [ "$2" = "--replace" ] || { printf 'Usage: sh deploy/scripts/restore.sh /absolute/file.dump --replace\n' >&2; exit 2; }
case "$1" in /*) source=$1 ;; *) source=$PWD/$1 ;; esac
test -s "$source"
cd "$(dirname "$0")/../.."
docker compose exec -T postgres pg_restore --list < "$source" > /dev/null
docker compose stop edge api
docker compose exec -T postgres pg_restore -U remotex -d remotex --clean --if-exists --exit-on-error --single-transaction --no-owner < "$source"
docker compose exec -T redis redis-cli FLUSHDB ASYNC
docker compose up -d --wait

