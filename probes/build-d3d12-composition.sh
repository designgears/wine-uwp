#!/usr/bin/env bash
# Build probe-d3d12-composition.exe into $UWP_BIN/build-probes against our Wine build (its import libraries and headers)
set -euo pipefail
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd); . "$here/../env.sh"
mkdir -p "$UWP_BIN/build-probes"
"$WINE_BUILD/tools/winegcc/winegcc" -B"$WINE_BUILD/tools/winegcc" --winebuild "$WINE_BUILD/tools/winebuild/winebuild" \
  -b x86_64-windows --wine-objdir "$WINE_BUILD" -I"$WINE_BUILD/include" -I"$WINE_SRC/include" -I"$WINE_SRC/include/msvcrt" -mconsole \
  -o "$UWP_BIN/build-probes/probe-d3d12-composition.exe" "$here/probe-d3d12-composition.c" \
  -ld3d12 -ld3d11 -ldxgi -ld2d1 -lcombase -luser32 -lgdi32 -ldxguid -luuid -lucrtbase -lkernel32
