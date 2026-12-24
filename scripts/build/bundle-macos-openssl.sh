#!/bin/bash
# Run after macdeployqt. Release DMGs always require the pinned OpenSSL pair.
set -euo pipefail

contents="${1:?expected path to app bundle}/Contents"
frameworks="$contents/Frameworks"
deps=third_party/macos-deps
cp "$deps/share/OpenSSL-LICENSE.txt" "$contents/Resources/"

# Local Qt or MQTT can link OpenSSL directly. Keep a complete deployed pair
# together instead of replacing libraries those binaries were linked against.
if [ "${2:-}" = "--local" ]; then
    if [ -f "$frameworks/libssl.3.dylib" ] && [ -f "$frameworks/libcrypto.3.dylib" ]; then
        exit 0
    fi
    if [ -f "$frameworks/libssl.4.dylib" ] && [ -f "$frameworks/libcrypto.4.dylib" ] &&
        otool -L "$contents/PlugIns/tls/libqopensslbackend.dylib" | grep -Fq '/libssl.4.dylib '; then
        exit 0
    fi
fi

for lib in libcrypto.3.dylib libssl.3.dylib; do
    if [ -e "$frameworks/$lib" ] || [ -L "$frameworks/$lib" ]; then
        echo "ERROR: refusing to overwrite $frameworks/$lib staged by macdeployqt" >&2
        exit 1
    fi
done
for lib in libcrypto.3.dylib libssl.3.dylib; do
    cp "$deps/lib/$lib" "$frameworks/"
    # Restore the ad hoc signature after install_name_tool for the TLS probe.
    codesign --force --sign - "$frameworks/$lib"
done
