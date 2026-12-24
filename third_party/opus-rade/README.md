# Vendored Opus

`opus-1.6.1.tar.gz` is the Opus 1.6.1 release, unmodified, as published at
<https://downloads.xiph.org/releases/opus/opus-1.6.1.tar.gz>.

- SHA256: `6ffcb593207be92584df15b32466ed64bbec99109f007c82205f0194572411a1`,
  checked at build time by `third_party/opus-rade/cmake/BuildOpus.cmake`.
- It is the release and hash that RADE's own build (`rade_c` v2.0.0,
  `third_party/radae_v2/cmake/BuildOpus.cmake`) downloads. AetherSDR keeps it
  here so that no build needs the network.
- The release already contains the generated neural-network sources (FARGAN,
  LPCNet features, OSCE, DRED). There is nothing to download or generate.

Two parts of AetherSDR use it: RADE, for its speech features and vocoder, and
SmartLink compressed audio (`src/core/OpusCodec.cpp`), through the public API.

One line is changed, after extraction and only for RADE V2:
`third_party/radae_v2/cmake/PatchOpusForV2.cmake` raises `MAX_CONV_INPUTS_ALL`
in `dnn/nnet.c` to 2048. The archive itself stays as upstream shipped it.

## Updating

Follow `rade_c`: its `BuildOpus.cmake` names the release and hash RADE is built
and tested with. Replace the archive, then update `OPUS_ARCHIVE` and
`OPUS_ARCHIVE_HASH` in `third_party/opus-rade/cmake/BuildOpus.cmake`, `COMMIT`, and
this file. The patch script stops the build if Opus changed the line it edits.
