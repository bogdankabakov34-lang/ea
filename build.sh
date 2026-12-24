#!/bin/sh
# Cross-compile ascii-video.exe from Linux (or run on Windows with zig installed).
# Needs Zig 0.13+ - it ships the mingw-w64 headers/import libs we link against.
set -e
ZIG=${ZIG:-zig}
$ZIG cc -target x86_64-windows-gnu -O2 -Wall -Wextra \
    -o release/ascii-video.exe src/win_main.c \
    -lmfplat -lmfreadwrite -lole32 -lshlwapi -lshell32 -lcomdlg32 -luser32 -lcomctl32 -lwinmm -lm
ls -la release/ascii-video.exe
