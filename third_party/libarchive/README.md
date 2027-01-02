# libarchive (read-only subset)

- **Version:** 3.8.12, from `libarchive-3.8.12.tar.xz` on
  https://github.com/libarchive/libarchive/releases/tag/v3.8.12
- **SHA-256:** `eee4c0cd98fd69ca77fa1d8aaca8fc5ecbb93551f3f577ab4fa81cee86faa950`
- **License:** BSD-2-Clause and similar (`COPYING`)

Reads KDE theme downloads (RFC #8394): tar and zip archives, with gzip and xz
compression. The writers, every other format and filter, and all code that reads
or writes the file system are left out, so a download cannot reach them.

The files in `libarchive/` are unmodified. `aether_archive_config.h` and
`CMakeLists.txt` are ours. The configuration leaves out cryptography, iconv,
ACLs and extended attributes.

## Updating

1. Check the new release's SHA-256, then replace the files listed in
   `CMakeLists.txt` and the headers.
2. Build. A new internal dependency shows up as a link error.
3. Run `plasma_theme_package_test`.
4. Update the version and hash here and in `THIRD_PARTY_LICENSES`.
