#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
if [ "$#" -ne 1 ] || ! printf '%s' "$1" | grep -Eq '^[A-Za-z0-9.-]+\.[A-Za-z]{2,}$'; then
    printf 'Usage: sh deploy/scripts/init-env.sh remote.example.com\n' >&2
    exit 2
fi
postgres_password=$(openssl rand -hex 32)
postgres_admin_password=$(openssl rand -hex 32)
turn_secret=$(openssl rand -hex 32)
umask 077
set -C
cat > .env <<EOF
PUBLIC_DOMAIN=$1
POSTGRES_PASSWORD=$postgres_password
POSTGRES_ADMIN_PASSWORD=$postgres_admin_password
OPEN_REGISTRATION=false
TURN_EXTERNAL_IP=127.0.0.1
TURN_SECRET=$turn_secret
EOF


