#!/usr/bin/env bash
set -euo pipefail
repo=$(cd "$(dirname "$0")/../.." && pwd)
build=$(realpath -m "${1:-$repo/build/linux}")
mkdir -p "$build"
if [[ $(dpkg --print-architecture) != amd64 ]]; then
    echo "Build this package in Debian 13 amd64" >&2
    exit 1
fi
if [[ -n "${RXLINK:-}" ]]; then
    engine=$(realpath "$RXLINK")
else
    engine="$build/rxlink"
    (cd "$repo/server" && CGO_ENABLED=0 go build -trimpath -ldflags '-s -w' -o "$engine" ./cmd/rxlink)
fi
test -x "$engine"
cmake -S "$repo/client" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr -DRXLINK="$engine" \
    -DRX_LINUX_VIEWER_PROBE=OFF -DRX_WINDOWS_PROBE=OFF -DRX_PORTABLE=OFF
cmake --build "$build" --parallel "${JOBS:-2}"
stage=$(mktemp -d "$build/pkg.XXXXXXXX")
DESTDIR="$stage" cmake --install "$build" --strip
version=$(awk -F= '/^CMAKE_PROJECT_VERSION:STATIC=/{print $2}' "$build/CMakeCache.txt")
test -n "$version"
mkdir -p "$stage/usr/lib/remotex" "$stage/DEBIAN"
mv "$stage/usr/bin/"{RemoteX,rxlink} "$stage/usr/lib/remotex/"
ln -s ../lib/remotex/RemoteX "$stage/usr/bin/RemoteX"
doc="$stage/usr/share/doc/remotex"
mkdir -p "$doc"
cp "$repo/LICENSE" "$doc/copyright"
cp "$repo/docs/licensing.md" "$repo/third_party/licenses/Moonlight-"*.txt "$repo/third_party/dependencies/go.json" "$doc/"
cp "$repo/third_party/moonlight/enet/LICENSE" "$doc/ENet-MIT.txt"
cp "$repo/third_party/moonlight/nanors/LICENSE" "$doc/nanors-MIT.txt"
cp "$repo/docs/linux.md" "$doc/"
cp -R "$repo/third_party/dependencies/go" "$doc/"
cat >"$stage/DEBIAN/control" <<EOF
Package: remotex
Version: $version
Architecture: amd64
Section: net
Priority: optional
Maintainer: RemoteX contributors <noreply@github.com>
Homepage: https://github.com/yhdxtn/remotex
Depends: libc6 (>= 2.41), libstdc++6, libgcc-s1, libqt6widgets6 (>= 6.8), libqt6network6 (>= 6.8), libqt6gui6 (>= 6.8), libqt6core6t64 (>= 6.8), qt6-qpa-plugins, libsecret-1-0, libglib2.0-0t64, libsodium23, libsystemd0, libssl3t64, libexpat1, libavcodec61, libavutil59, libswscale8, libopus0, libsdl2-2.0-0, ca-certificates
Recommends: gnome-keyring | keepassxc, fonts-noto-cjk, fonts-dejavu-core, sunshine
Description: RemoteX remote desktop client for X11
 Integrated Moonlight viewer and authorized Sunshine host management.
 Host mode requires systemd-logind and Sunshine with X11 capture.
EOF
chmod 755 "$stage" "$stage/DEBIAN" "$stage/usr/lib/remotex/"{RemoteX,rxlink}
dpkg-deb --root-owner-group --build "$stage" "$build/remotex_${version}_amd64.deb"
