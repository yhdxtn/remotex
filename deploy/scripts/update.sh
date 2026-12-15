#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
docker compose pull --ignore-buildable
docker compose build --pull
docker compose up -d --wait

