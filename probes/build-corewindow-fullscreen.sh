#!/usr/bin/env bash
# Build probe-corewindow-fullscreen.exe into $UWP_BIN/build-probes against our Wine build (its import libraries and headers)
set -euo pipefail
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd); . "$here/../env.sh"
mkdir -p "$UWP_BIN/build-probes"
"$WINE_BUILD/tools/winegcc/winegcc" -B"$WINE_BUILD/tools/winegcc" --winebuild "$WINE_BUILD/tools/winebuild/winebuild" \
  -b x86_64-windows --wine-objdir "$WINE_BUILD" -I"$WINE_BUILD/include" -I"$WINE_SRC/include" -I"$WINE_SRC/include/msvcrt" -mconsole \
  -o "$UWP_BIN/build-probes/probe-corewindow-fullscreen.exe" "$here/probe-corewindow-fullscreen.c" \
  -ld3d11 -ldxgi -luser32 -ldxguid -luuid -lucrtbase -lkernel32
