#!/bin/sh
set -eu
[ "$#" -eq 1 ] || { printf 'Usage: sh deploy/scripts/backup.sh /absolute/file.dump\n' >&2; exit 2; }
case "$1" in /*) destination=$1 ;; *) destination=$PWD/$1 ;; esac
cd "$(dirname "$0")/../.."
umask 077
temporary=$(mktemp "$destination.XXXXXX")
trap 'rm -f "$temporary"' EXIT HUP INT TERM
docker compose exec -T postgres pg_dump -Fc -U remotex -d remotex > "$temporary"
ln "$temporary" "$destination"

