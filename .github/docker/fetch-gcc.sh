#!/bin/sh
# fetch-gcc.sh: install the GCC that AetherSDR builds with, from this
# repository's gcc-16.2.0 prerelease.
#
#   fetch-gcc.sh [DIR]
#
# Downloads the toolchain archive for this machine (x86_64 or aarch64) named in
# gcc-toolchain.env, refuses it unless its SHA-256 is the pinned one, unpacks
# it as DIR/gcc-16 (DIR defaults to /opt, so run it as root there), and remakes
# GCC's fixed headers from this machine's own system headers. The toolchain
# was built on Ubuntu 22.04 and runs on glibc 2.35 or newer.
#
# Used by the CI image (Dockerfile), both AppImage legs (appimage.yml) and
# source builders (docs/BUILDING.md). It needs curl, sha256sum, tar and zstd.
# Elsewhere, or to build the same toolchain yourself, see build-gcc.sh.

set -eu

here=$(dirname "$(readlink -f "$0")")
# shellcheck source=.github/docker/gcc-toolchain.env
. "$here/gcc-toolchain.env"

dest=${1:-/opt}

case $(uname -m) in
    x86_64) arch=x86_64; sha=$GCC_TOOLCHAIN_SHA256_X86_64 ;;
    aarch64 | arm64) arch=aarch64; sha=$GCC_TOOLCHAIN_SHA256_AARCH64 ;;
    *)
        echo "fetch-gcc.sh: no published toolchain for $(uname -m); build one with build-gcc.sh" >&2
        exit 1
        ;;
esac

archive="gcc-toolchain-$arch.tar.zst"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

curl -fsSL --retry 3 -o "$work/$archive" "$GCC_TOOLCHAIN_URL/$archive"
echo "$sha  $work/$archive" | sha256sum -c -

mkdir -p "$dest"
tar -C "$dest" -I zstd -xf "$work/$archive"
root="$dest/gcc-${GCC_TOOLCHAIN_VERSION%%.*}"

# GCC keeps fixed copies of a few system headers. The archive's were made from
# Ubuntu 22.04's glibc; mkheaders remakes them from this machine's, which must
# be done after every header the build will use is installed.
set -- "$root"/libexec/gcc/*/*/install-tools/mkheaders
"$1" "$root"

"$root/bin/g++" --version | head -n 1
