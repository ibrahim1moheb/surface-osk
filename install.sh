#!/usr/bin/env bash
set -euo pipefail

echo "==> Checking build dependencies..."
for pkg in gtk4 gtk4-layer-shell-0 cairo pangocairo gio-2.0; do
    if ! pkg-config --exists "$pkg"; then
        echo "Missing pkg-config package: $pkg" >&2
        echo "Install GTK4, gtk4-layer-shell, cairo, pango, and gcc development packages first." >&2
        exit 1
    fi
done

echo "==> Building surface-osk..."
make clean all

echo "==> Installing binary and desktop entry..."
make install
make install-desktop

if [ -d "${HOME}/.config/dms" ]; then
    echo "==> Detected DankMaterialShell (DMS) — installing bar & Control Center plugin..."
    make install-dms
    if command -v dms >/dev/null 2>&1; then
        dms ipc call plugins enable surfaceOSK >/dev/null 2>&1 || true
    fi
    echo "    Add 'Surface OSK' to your top bar in DMS Settings if it is not shown automatically."
fi

echo "==> Checking permissions..."
if [ ! -w /dev/uinput ]; then
    echo "Warning: /dev/uinput is not writable by $(whoami)."
    echo "         Grant access via udev rule or your compositor session before running surface-osk."
fi
if ! id -nG | grep -qw input; then
    echo "Note: User '$(whoami)' is not in the 'input' group."
    echo "      The optional 4-finger screen tap toggle requires: sudo usermod -aG input $(whoami)"
fi

echo "==> Done! Run: surface-osk toggle"
