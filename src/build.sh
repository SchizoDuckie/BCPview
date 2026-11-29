#!/bin/sh
# Build bcpview.wlx64 with MinGW-w64 (works in WSL/Linux).
#   sudo apt install g++-mingw-w64-x86-64
set -e
cd "$(dirname "$0")"
x86_64-w64-mingw32-g++ -std=c++17 -O2 -Wall -Wextra -Wno-unused-parameter -Wno-cast-function-type \
  -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0601 -static -static-libgcc -static-libstdc++ -shared -s \
  -o ../bcpview.wlx64 plugin.cpp model.cpp \
  -lole32 -loleaut32 -lcomdlg32 -lshell32 -luuid -lcomctl32 -luxtheme -lgdi32 -luser32
echo "built ../bcpview.wlx64"
