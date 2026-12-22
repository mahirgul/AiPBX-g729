#!/bin/bash
# SPDX-FileCopyrightText: 2026 Mahir Gul and AiPBX Contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# build.sh — builds self-contained codec_g729.so for the Asterisk of THIS Debian/Ubuntu system.
#
#   ./build.sh [OUTDIR]       default OUTDIR: ./out
#
# Writes   OUTDIR/<file>.so   and one manifest line in OUTDIR/<file>.manifest:
#   <asterisk package version> <os id> <os version> <arch> <file> <module_gen>
#
# The module bundles Bcg729 1.1.2 (with AiPBX stability/safety fixes) statically
# with hidden symbols (no runtime libbcg729-0 dependency) and must be built
# against the headers of the same Asterisk package that will load it (asterisk-dev).
set -euo pipefail

MODULE_GEN=3
ROOT="$(cd "$(dirname "$0")" && pwd)"
OUT="$(realpath -m "${1:-$ROOT/out}")"
mkdir -p "$OUT"

if ! command -v gcc >/dev/null 2>&1 || ! command -v make >/dev/null 2>&1 \
    || ! command -v strip >/dev/null 2>&1 || ! [ -f /usr/include/asterisk/translate.h ]; then
    if [ "$(id -u)" -ne 0 ]; then
        echo "build.sh: missing build dependencies (gcc, make, binutils, libc6-dev, asterisk-dev); install them with sudo apt-get install or run build.sh as root" >&2
        exit 1
    fi
    export DEBIAN_FRONTEND=noninteractive
    apt_wait="${APT_LOCK_WAIT:-120}"
    apt-get -o "DPkg::Lock::Timeout=$apt_wait" update -qq
    apt-get -o "DPkg::Lock::Timeout=$apt_wait" install -y -qq --no-install-recommends \
        gcc make libc6-dev asterisk-dev >/dev/null
fi

# shellcheck disable=SC1091
. /etc/os-release
arch="$(dpkg --print-architecture)"
ast_version="$(dpkg-query -W -f='${Version}' asterisk-modules 2>/dev/null || true)"
if [ -z "$ast_version" ]; then
    ast_version="$(dpkg-query -W -f='${Version}' asterisk-dev)"
fi
file="codec_g729-${ID}${VERSION_ID:-rolling}-${arch}.so"

trap 'make -C "$ROOT" clean >/dev/null 2>&1 || true' EXIT
jobs="$(nproc 2>/dev/null || echo 1)"
make -C "$ROOT" clean >/dev/null
make -C "$ROOT" -j"$jobs" WERROR="${WERROR:-}" all >/dev/null
cp "$ROOT/codec_g729.so" "$OUT/$file"
strip --strip-unneeded "$OUT/$file"

printf '%s\t%s\t%s\t%s\t%s\t%s\n' "$ast_version" "$ID" "${VERSION_ID:-rolling}" "$arch" "$file" "$MODULE_GEN" \
    > "$OUT/$file.manifest"
echo "built $file (gen $MODULE_GEN) for Asterisk $ast_version"
