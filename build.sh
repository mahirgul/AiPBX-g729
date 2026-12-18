#!/bin/bash
# build.sh — builds self-contained codec_g729.so for the Asterisk of THIS Debian/Ubuntu system.
#
#   ./build.sh [OUTDIR]       default OUTDIR: ./out
#
# Writes   OUTDIR/<file>.so   and one manifest line in OUTDIR/<file>.manifest:
#   <asterisk package version> <os id> <os version> <arch> <file>
#
# The module bundles Bcg729 1.1.2 statically with hidden symbols (no runtime
# libbcg729-0 dependency) and must be built against the headers of the same
# Asterisk package that will load it (asterisk-dev).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OUT="$(realpath -m "${1:-$ROOT/out}")"
mkdir -p "$OUT"

export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq --no-install-recommends gcc make libc6-dev asterisk-dev >/dev/null

# shellcheck disable=SC1091
. /etc/os-release
arch="$(dpkg --print-architecture)"
ast_version="$(dpkg-query -W -f='${Version}' asterisk-dev)"
file="codec_g729-${ID}${VERSION_ID:-rolling}-${arch}.so"

make -C "$ROOT" clean all >/dev/null
cp "$ROOT/codec_g729.so" "$OUT/$file"
strip --strip-unneeded "$OUT/$file"

printf '%s\t%s\t%s\t%s\t%s\n' "$ast_version" "$ID" "${VERSION_ID:-rolling}" "$arch" "$file" \
    > "$OUT/$file.manifest"
echo "built $file for Asterisk $ast_version"
