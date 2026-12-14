#!/usr/bin/env bash
# build-gcc.sh: build the GCC that AetherSDR's CI image and release AppImages
# compile with, from GNU's release source.
#
#   build-gcc.sh OUTPUT.tar.zst
#
# Writes a relocatable toolchain whose root directory is gcc-<major> (gcc-16),
# meant to be unpacked into /opt, and prints the archive's SHA-256.
#
# After unpacking on any other distribution, run the toolchain's
#   libexec/gcc/<target>/<version>/install-tools/mkheaders
# once. GCC keeps "fixed" copies of a few system headers (on 22.04, glibc's
# bits/floatn.h), and copies made from 22.04's glibc would shadow the host's
# own; mkheaders remakes them from the host's headers.
#
# Source builds require GCC 16 (CMakeLists.txt enforces it). Neither Ubuntu
# 22.04 nor 24.04 ships it. The ubuntu-toolchain-r/test PPA's gcc-16 is a
# pre-release snapshot (16-20260315), so this script builds the release from
# GNU's tarball instead. The tarball is pinned by SHA-512, and its signature by
# Richard Biener (GCC release manager) was checked against the GNU keyring when
# the pin was set.
#
# Run it on Ubuntu 22.04. The toolchain's libstdc++ and libgcc_s are what the
# AppImages bundle, and a library built against glibc 2.35 runs on 22.04 and
# on everything newer. One build therefore serves the jammy x86_64 AppImage,
# the noble aarch64 AppImage and the noble CI image without raising either
# image's glibc floor.
#
# Nothing in CI runs it. The CI image and both AppImage legs download the
# archives it built, published on this repository's gcc-16.2.0 prerelease
# (fetch-gcc.sh, pinned in gcc-toolchain.env). Run it to build those archives
# for a new GCC release, or on a machine the published ones do not serve.
#
# Needs: build-essential curl ca-certificates xz-utils bzip2 m4 file zstd

set -euo pipefail

GCC_VERSION=16.2.0
GCC_SHA512=c51c30ca7422d0cbecf504b2e0f33c3aca31e0f90a76b65217f465163fa6fa17b3f5de39e145c47e5bab90ac0ce7fff3b03c8d553ae36e01faaea5a50f8648d1
GCC_URLS=(
  "https://ftp.gnu.org/gnu/gcc/gcc-${GCC_VERSION}/gcc-${GCC_VERSION}.tar.xz"
  "https://gcc.gnu.org/pub/gcc/releases/gcc-${GCC_VERSION}/gcc-${GCC_VERSION}.tar.xz"
)
PREFIX="/opt/gcc-${GCC_VERSION%%.*}"

out=${1:?usage: build-gcc.sh OUTPUT.tar.zst}
case "$out" in /*) ;; *) out="$PWD/$out" ;; esac

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"

for url in "${GCC_URLS[@]}"; do
  curl -fsSL --retry 3 -o "gcc-${GCC_VERSION}.tar.xz" "$url" && break
done
echo "${GCC_SHA512}  gcc-${GCC_VERSION}.tar.xz" | sha512sum -c -
tar -xJf "gcc-${GCC_VERSION}.tar.xz"

# GMP, MPFR, MPC, ISL and gettext, built in-tree, so the compiler links them
# statically and the toolchain runs on any glibc 2.35+ distribution. The
# script checks each archive against contrib/prerequisites.sha512, which comes
# from the verified tarball.
(cd "gcc-${GCC_VERSION}" && ./contrib/download_prerequisites)

# Upstream GCC's defaults are not Ubuntu's, and everything this replaces was
# built by Ubuntu's GCC. These options restore what configure can:
#   --enable-default-pie, --enable-default-ssp  PIE and -fstack-protector-strong
#   --enable-linker-build-id  a build ID in every binary, which
#                             scripts/build/split-debug-symbols.sh keys on
# The specs file written after the install restores the rest.
mkdir build
cd build
"../gcc-${GCC_VERSION}/configure" \
  --prefix="$PREFIX" \
  --with-pkgversion="AetherSDR toolchain ${GCC_VERSION}" \
  --enable-languages=c,c++ \
  --disable-multilib \
  --disable-bootstrap \
  --disable-nls \
  --enable-checking=release \
  --enable-default-pie \
  --enable-default-ssp \
  --enable-linker-build-id
make -j"$(nproc)"
make DESTDIR="$work/stage" install-strip

root="$work/stage$PREFIX"

# Ubuntu patches its GCC to default to _FORTIFY_SOURCE=3 when optimizing,
# -fstack-clash-protection, -fcf-protection on x86_64, --as-needed (except
# under a sanitizer) and -z now for PIE executables (`gcc -dumpspecs` on
# 24.04). Upstream has no configure switch for them; a specs file in GCC's
# library directory, which GCC reads in place of its built-in specs, adds the
# same spec strings. Each yields to an explicit choice (-U_FORTIFY_SOURCE,
# -D_FORTIFY_SOURCE=N, -fno-stack-clash-protection, -fcf-protection=none).
# --as-needed matters beyond hardening: without it every library on a link
# line becomes a DT_NEEDED, and the AppImage would need more of the host.
# Defaults rather than CFLAGS, because CFLAGS in the environment replaces the
# optimization flags autoconf packages pick for themselves (FFTW's among them).
cet=
case $(uname -m) in x86_64) cet=' %{!fcf-protection*:-fcf-protection}' ;; esac
specs="$root/lib/gcc/$("$root/bin/gcc" -dumpmachine)/${GCC_VERSION}/specs"
"$root/bin/gcc" -dumpspecs | awk \
  -v cpp=' %{!O0:%{O*:%{!D_FORTIFY_SOURCE=*:%{!U_FORTIFY_SOURCE:-D_FORTIFY_SOURCE=3}}}}' \
  -v cc1=" %{!fno-stack-clash-protection:-fstack-clash-protection}$cet" \
  -v link=' %{!fsanitize=*:--as-needed} %{static|shared|r:;!no-pie:-z now}' '
    prev == "*cpp_unique_options:" { $0 = $0 cpp; n++ }
    prev == "*cc1_options:" { $0 = $0 cc1; n++ }
    prev == "*link:" { $0 = $0 link; n++ }
    { print; prev = $0 }
    END { if (n != 3) exit 1 }' > "$specs"
driver=$("$root/bin/g++" -### -O2 -x c++ /dev/null -o /dev/null 2>&1)
grep -q -- '-D_FORTIFY_SOURCE=3.*-fstack-clash-protection' <<< "$driver"
grep -q -- '--as-needed.* -z now' <<< "$driver"

"$root/bin/g++" --version | head -n 1
tar --sort=name --owner=0 --group=0 --numeric-owner \
  -C "$(dirname "$root")" -cf - "$(basename "$root")" | zstd -T0 -19 -q -o "$out" -f
chmod 644 "$out"
sha256sum "$out"
