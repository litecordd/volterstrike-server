#!/bin/bash
# Volter Strike local server for macOS - double-click to start.
cd "$(dirname "$0")" || exit 1
BIN="./VolterStrikeServer-mac"
if [ ! -x "$BIN" ] || [ vs_server.c -nt "$BIN" ]; then
    echo "First start: building the server (takes a few seconds)..."
    if ! xcode-select -p >/dev/null 2>&1; then
        echo
        echo "macOS needs Apple's free Command Line Tools once."
        echo "An installer window opens now: click Install, wait until it finishes,"
        echo "then double-click VolterStrikeServer.command again."
        xcode-select --install >/dev/null 2>&1
        read -n 1 -s -r -p "Press any key to close..."
        exit 1
    fi
    if ! cc -O2 -o "$BIN" vs_server.c; then
        read -n 1 -s -r -p "Build failed. Press any key to close..."
        exit 1
    fi
fi
exec "$BIN" "$@"
