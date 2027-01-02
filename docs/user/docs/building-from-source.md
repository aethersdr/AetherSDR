---
title: "Building from Source"
slug: "/building-from-source"
description: "Most operators should use the pre-built downloads on Installation."
---

Most operators should use the pre-built downloads on [Installation](./installation.md). Build from source if you want to test a branch, develop AetherSDR, or package it for a distribution.

The authoritative instructions are in the repository and are kept current with every change. This page is a summary:

- [README: Building from Source](https://github.com/aethersdr/AetherSDR#building-from-source): dependency lines and the quick build
- [docs/BUILDING.md](https://github.com/aethersdr/AetherSDR/blob/main/docs/BUILDING.md): Windows 11 and macOS step-by-step, what each dependency enables, distro notes, GPU rendering and Wayland
- [BUILD-OPTIONS.md](https://github.com/aethersdr/AetherSDR/blob/main/BUILD-OPTIONS.md): every compile-time switch, its default and its prerequisites

## Requirements

### Qt 6.12

Every source build needs **Qt 6.12**, the same Qt every release is built with. Few distributions package it yet, so the repository provides a script that installs exactly the release Qt plus qtkeychain into a per-user cache that CMake finds on its own:

- Linux and macOS: `scripts/setup/setup-qt.sh`
- Windows: `scripts\setup\setup-qt.ps1`

The script checks your machine before downloading (about 2 GB): glibc 2.34+ on x86_64 or 2.38+ on aarch64, Xcode 16+ on macOS, a working `python3 -m venv` (on Debian, Ubuntu and Raspberry Pi OS: `sudo apt install python3-venv`) and enough free disk space. Re-running it is a no-op once Qt is installed. A distribution Qt that is already 6.12 or newer also works.

Machines the release Qt cannot support cannot build AetherSDR from source: Linux below those glibc versions, CPU architectures Qt publishes no binaries for, and Macs below macOS 14.5 (Xcode 16 needs 14.5).

### GCC 16 (Linux)

Building with GNU compilers needs **GCC 16** or newer, the compiler every release is built with; Clang needs version 23 or newer on Linux. CMake stops at configure, and says why, with an older compiler or with a libstdc++ older than GCC 16's. Arch, Fedora 44 and newer, and Debian testing ship GCC 16, and Ubuntu 26.04 and newer have it as `g++-16`. On Ubuntu 22.04 and 24.04, Debian 13 and Raspberry Pi OS, `.github/docker/fetch-gcc.sh` installs the toolchain the releases use, after checking its SHA-256. [docs/BUILDING.md](https://github.com/aethersdr/AetherSDR/blob/main/docs/BUILDING.md#compiler-gcc-16) has the steps. The prebuilt AppImages do not need it.

### Dependencies

Everything except Qt and qtkeychain comes from the system. Copy the current line for your distribution from the [README](https://github.com/aethersdr/AetherSDR#dependencies). It covers Arch / CachyOS / Manjaro, Debian / Ubuntu / Linux Mint, Fedora and macOS (Homebrew), and includes FFTW, RTL-SDR, PortAudio, hidapi, PipeWire and the X11/xcb libraries Qt's binaries need.

Optional libraries enable optional features; the build succeeds without them and the corresponding feature is left out. [docs/BUILDING.md](https://github.com/aethersdr/AetherSDR/blob/main/docs/BUILDING.md#what-each-dependency-enables) has the dependency-to-feature table.

On macOS, do not also install Homebrew's `qt`. Two Qt installations visible to CMake at once break the build.

### Windows toolchain

You need Visual Studio 2022 **17.14 or newer** with the C++ workload, CMake 3.25+, Ninja, Git and Python 3.

## Setup

### Build on Linux and macOS

```bash
git clone https://github.com/aethersdr/AetherSDR.git
cd AetherSDR
scripts/setup/setup-qt.sh            # Qt 6.12 (cached per user) + qtkeychain
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build -j$(nproc)
./build/AetherSDR
```

### macOS development identity

A locally built app can use its own macOS permission identity while a downloaded release remains installed. Add `-DAETHER_MACOS_ADHOC_SIGN=ON -DAETHER_MACOS_BUNDLE_IDENTIFIER=com.aethersdr.AetherSDR.dev` when configuring your development build. Use a different identifier for each build you want macOS to treat as a separate app.

With development signing enabled, the complete **AetherSDR** target signs bundled helpers and libraries first, then signs and verifies the finished app bundle. Launch that `.app` with `open -n /path/to/AetherSDR.app`, then allow its **Local Network** request. The downloaded release keeps its own permissions. See [macOS](./macos.md#allowing-local-network-access).

This option defaults to **OFF** and is only for ad-hoc local development signing. Production Apple signing, notarization and release CI use their existing workflow with this option disabled. Xcode retains its own signing path.

This uses an ad-hoc signature. macOS may ask for privacy or Keychain approval again after a rebuild; this does not provide a stable signing identity across builds. See [Apple’s code-signing requirements](https://developer.apple.com/documentation/technotes/tn3127-inside-code-signing-requirements).

The signing hook runs when the app links. If you change only bundle metadata or rebuild a bundled helper, force a full relink or re-sign the complete app before launching it.

### Build on Windows 11

From an MSVC developer prompt:

```bat
powershell -File scripts\setup\setup-qt.ps1
powershell -File scripts\setup\setup-fftw.ps1
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build --target AetherSDR
```

See [docs/BUILDING.md § Windows 11](https://github.com/aethersdr/AetherSDR/blob/main/docs/BUILDING.md#windows-11) for the full sequence, including the optional dependency scripts.

### Install (optional, Linux)

```bash
sudo cmake --install build
```

This installs the binary, `aetherd` (the headless engine, started as `AetherSDR --aetherd`), a desktop entry and the icon. The installed binary keeps using the Qt it was built with. `setup-qt.sh` keeps older Qt installs until you run it with `--prune`, so rebuild and reinstall AetherSDR before pruning.

## Developing AetherSDR

AetherSDR is C++20 and Qt 6. Key source directories:

- `src/core/`: protocol, audio, networking and the radio backends
- `src/models/`: radio, slice, meter and transmit models
- `src/gui/`: widgets, applets and dialogs

Start with [AGENTS.md](https://github.com/aethersdr/AetherSDR/blob/main/AGENTS.md), the canonical project guide, and [docs/DEVELOPER-GUIDE.md](https://github.com/aethersdr/AetherSDR/blob/main/docs/DEVELOPER-GUIDE.md) for architecture and conventions. See [Contributing Guide](./contributing-guide.md) before opening a pull request.

### Check a local aetherd display stream

Build the optional probe with `cmake --build build --target aetherd_display_probe`.
Replace `build` with your configured build directory. With a local daemon
running under your account and already connected to a radio, run the probe
from the build directory using the daemon's default socket name.

```sh
./aetherd_display_probe --socket aetherd-v1 --seconds 10 --plot display.pgm
```

If you started the daemon with `--socket`, use that name in place of
`aetherd-v1`. Choose a new file name. Add `--pan ID` if you own more than
one panadapter. The probe leaves the radio connected when it exits.

The grayscale image shows the last spectrum above a history of waterfall
rows. Each uses its own frequency span and normalized intensity. A headless
radio may supply a small, nearly flat spectrum until a display size is
configured. This diagnostic does not configure the radio or enable spectrum
on a paired network desktop. If the session disconnects, start a fresh probe
after reconnecting. See the [local display contract](https://github.com/aethersdr/AetherSDR/blob/main/docs/aetherd-local-display-v1.md)
for supported platforms and limits.

## Reference

### Build options

[BUILD-OPTIONS.md](https://github.com/aethersdr/AetherSDR/blob/main/BUILD-OPTIONS.md) lists every switch and is checked against the build files, so it stays accurate. A few you may want:

| Option | Default | Purpose |
|--------|---------|---------|
| `CMAKE_BUILD_TYPE` | — | `RelWithDebInfo` for normal use, `Debug` for development |
| `AETHER_GPU_SPECTRUM` | ON | QRhi GPU spectrum and waterfall. Needs Qt's private GUI headers; without them the CPU renderer is built. |
| `ENABLE_RTL` | ON | Experimental receive-only RTL-SDR backend, when `librtlsdr` and single-precision FFTW are found |
| `REQUIRE_RTL` | OFF | Fail configure if the RTL backend cannot be built. Official release packages set this and `ENABLE_RTL` to ON. |
| `ENABLE_ASR` | ON | Copy Assist on-device speech-to-text |
| `ENABLE_NVIDIA_AFX` | ON | BNR NVIDIA GPU noise removal (x86-64 Linux and Windows) |
| `AETHER_FETCH_QT` | OFF | Run the Qt setup script during configure if the pinned Qt is missing |
| `USE_SYSTEM_*` | OFF | For distribution packagers: use system zlib, libmspack, libmosquitto, RtMidi, libwhisper, SQLite or libzstd instead of the bundled copies |
| `LOWER_CASE_BINARY_NAME` | OFF | Lower-case executable name on Linux |

Builds honor `SOURCE_DATE_EPOCH` for reproducible output.

## Troubleshooting

### The build still uses an old Qt after you installed Qt 6.12

An existing build directory remembers the Qt it first found.

1. Reconfigure from scratch: `cmake --fresh -B build`.
2. Build again.

### `setup-qt.sh` stops because `python3 -m venv` does not work

Debian, Ubuntu and Raspberry Pi OS ship Python without the `venv` module.

1. Run `sudo apt install python3-venv`.
2. Run `scripts/setup/setup-qt.sh` again.

### The macOS build fails with two Qt installations

Homebrew's `qt` is installed alongside the Qt from `setup-qt.sh`, and CMake sees both.

1. Remove Homebrew's Qt: `brew uninstall qt`.
2. Reconfigure with `cmake --fresh -B build` and build again.

## See also

- [Installation](./installation.md)
- [Contributing Guide](./contributing-guide.md)
- [AI-Assisted Development](./ai-assisted-development.md)
- [GPU Rendering](./gpu-rendering.md)
- [docs/BUILDING.md](https://github.com/aethersdr/AetherSDR/blob/main/docs/BUILDING.md)
- [BUILD-OPTIONS.md](https://github.com/aethersdr/AetherSDR/blob/main/BUILD-OPTIONS.md)
