# liblzma (decoder only)

- **Version:** 5.8.5, from `xz-5.8.5.tar.xz` on
  https://github.com/tukaani-project/xz/releases/tag/v5.8.5
- **SHA-256:** `753b33d20371fc0765e202763ef7771000b255fcb0b73951cf8c2baa86be47d2`
- **License:** 0BSD (`COPYING.0BSD`)

Unpacks `.tar.xz` theme downloads for the bundled libarchive (RFC #8394). Only
the LZMA decoders and the CRC32, CRC64 and SHA-256 checks are included. There is
no encoder, no threading, and no BCJ or delta filter.

All source files are unmodified. `sysdeps/` holds the headers from upstream's
`src/common/`. `CMakeLists.txt` is ours and replaces upstream's build scripts.

## Updating

Check the new release's SHA-256, replace the files, build, run
`plasma_theme_package_test`, and update this file and `THIRD_PARTY_LICENSES`.
