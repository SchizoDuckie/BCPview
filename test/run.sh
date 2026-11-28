#!/bin/sh
# run.sh <host.exe> <plugin> <file> [search] [maxrows]
export XDG_RUNTIME_DIR=/run/user/0 WINEPREFIX=/tmp/wpnew WINEDEBUG=-all
xvfb-run -a wine "$@" 2>&1 | grep -v "X connection"
