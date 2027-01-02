#!/bin/bash
# Removes AetherSDR and its DAX audio driver. Run it from Terminal, as
# yourself; it asks for sudo where it needs it:
#   bash uninstall.sh
set -euo pipefail

# As root, the settings and Keychain removal below would act on root's account.
if [ "$(id -u)" -eq 0 ]; then
    echo "Run this without sudo." >&2
    exit 1
fi

echo "Uninstalling AetherSDR..."

if pgrep -x AetherSDR >/dev/null 2>&1; then
    echo "Quit AetherSDR before uninstalling." >&2
    exit 1
fi

if [ -d "/Applications/AetherSDR.app" ]; then
    sudo rm -rf -- "/Applications/AetherSDR.app"
    echo "  Removed /Applications/AetherSDR.app"
else
    echo "  No app in /Applications; delete any copy you keep elsewhere."
fi

driver_removed=false
if [ -d "/Library/Audio/Plug-Ins/HAL/AetherSDRDAX.driver" ]; then
    sudo rm -rf -- "/Library/Audio/Plug-Ins/HAL/AetherSDRDAX.driver"
    echo "  Removed DAX virtual audio driver"
    driver_removed=true
fi

# Older DAX packages also installed libASPL development files. Remove only the
# ones the package receipt lists, so a libASPL that AetherSDR did not record is
# left alone. Upgrading to a driver-only package needs no cleanup here: macOS
# Installer deletes the files that drop out of the receipt.
if pkgutil --pkg-info com.aethersdr.dax >/dev/null 2>&1; then
    legacy_files=()
    legacy_count=0
    while IFS= read -r path; do
        case "$path" in
            usr/local/include/aspl/*|usr/local/lib/cmake/libASPL/*|usr/local/lib/libASPL.a)
                if [[ "$path" != *".."* ]] && [ -f "/$path" ]; then
                    legacy_files+=("/$path")
                    legacy_count=$((legacy_count + 1))
                fi
                ;;
        esac
    done < <(pkgutil --files com.aethersdr.dax)
    if [ "$legacy_count" -gt 0 ]; then
        sudo rm -f -- "${legacy_files[@]}"
        sudo rmdir /usr/local/include/aspl /usr/local/lib/cmake/libASPL 2>/dev/null || true
        echo "  Removed development files installed by the old DAX package"
    fi
    sudo pkgutil --forget com.aethersdr.dax >/dev/null
    echo "  Forgot the DAX package receipt"
fi

if pkgutil --pkg-info com.aethersdr.app >/dev/null 2>&1; then
    sudo pkgutil --forget com.aethersdr.app >/dev/null
    echo "  Forgot the app package receipt"
fi

if [ "$driver_removed" = true ]; then
    if sudo launchctl kickstart -kp system/com.apple.audio.coreaudiod >/dev/null 2>&1; then
        echo "  Restarted CoreAudio"
    elif sudo killall coreaudiod >/dev/null 2>&1; then
        echo "  Restarted CoreAudio"
    else
        echo "  CoreAudio could not be restarted; reboot to unload the DAX devices." >&2
    fi
fi

printf "Also remove settings, caches, downloaded models and saved passwords and tokens? [y/N] "
read -r answer || answer=""
if [ "$answer" = "y" ] || [ "$answer" = "Y" ]; then
    rm -rf -- "$HOME/Library/Preferences/AetherSDR" \
              "$HOME/Library/Caches/AetherSDR" \
              "$HOME/Library/Application Support/AetherSDR" \
              "$HOME/.config/AetherSDR"
    # Window and file-panel state that macOS keeps for the app.
    defaults delete com.aethersdr.AetherSDR >/dev/null 2>&1 || true
    for service in AetherSDR AetherSDR.aetherd; do
        while security delete-generic-password -s "$service" >/dev/null 2>&1; do
            :
        done
        # The loop also stops when a delete is refused, so look for leftovers.
        if security find-generic-password -s "$service" >/dev/null 2>&1; then
            echo "  Some saved passwords were not removed. Delete the \"$service\" items in Keychain Access." >&2
        fi
    done
    echo "  Removed user settings and caches"
fi

echo "Uninstall complete."
