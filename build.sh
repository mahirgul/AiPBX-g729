#!/bin/bash
# build.sh — builds codec_g729.so for the Asterisk of THIS Debian/Ubuntu system.
#
#   ./build.sh [OUTDIR]       default OUTDIR: ./out
#
# Writes   OUTDIR/<file>.so   and one manifest line in OUTDIR/<file>.manifest:
#   <asterisk package version> <os id> <os version> <arch> <file>
#
# The module must be built against the headers of the same Asterisk package
# that will load it (asterisk-dev), so one binary exists per distribution,
# architecture and Asterisk package version.
set -euo pipefail

# Pinned upstream source (GPL-3.0-or-later). Change only after reviewing it.
REPO=https://github.com/arkadijs/asterisk-g72x.git
COMMIT=5106838f3aabf8fe09fa3780a8e9d3ed4c2a0063

OUT="$(realpath -m "${1:-./out}")"
mkdir -p "$OUT"

export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq --no-install-recommends gcc git ca-certificates libc6-dev \
    asterisk-dev libbcg729-dev >/dev/null

# shellcheck disable=SC1091
. /etc/os-release
arch="$(dpkg --print-architecture)"
ast_version="$(dpkg-query -W -f='${Version}' asterisk-dev)"
file="codec_g729-${ID}${VERSION_ID:-rolling}-${arch}.so"

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
git clone --quiet "$REPO" "$work/src"
git -C "$work/src" checkout --quiet "$COMMIT"

# G72X_ASTERISK >= 160 selects the current Asterisk API.
gcc -shared -fPIC -O2 -DG72X_ASTERISK=220 -DG72X_BCG729 -DG72X_9 \
    -I/usr/include -I"$work/src" "$work/src/codec_g72x.c" \
    -o "$OUT/$file" -lbcg729
strip --strip-unneeded "$OUT/$file"

printf '%s\t%s\t%s\t%s\t%s\n' "$ast_version" "$ID" "${VERSION_ID:-rolling}" "$arch" "$file" \
    > "$OUT/$file.manifest"
echo "built $file for Asterisk $ast_version"
