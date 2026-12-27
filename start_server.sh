#!/bin/sh
# Volter Strike local server for Linux: ./start_server.sh  (needs a C compiler: gcc or clang)
cd "$(dirname "$0")" || exit 1
if [ ! -x ./vs_server ] || [ vs_server.c -nt ./vs_server ]; then cc -O2 -o vs_server vs_server.c || exit 1; fi
exec ./vs_server "$@"
