#!/usr/bin/env bash
# Make the desktop open a staged app's own links (shapr3d:...) with the app, as installing it does on Windows: every
# uap:Protocol in its AppxManifest.xml becomes this user's x-scheme-handler, which hands the link to the app running in
# WINEPREFIX (activate-uri.sh). A sign-in in the default browser then comes back to the app by itself.
#
# Usage: ./register-protocols.sh STAGE_DIR            (WINEPREFIX: the prefix the app runs in)
#        ./register-protocols.sh --remove STAGE_DIR
set -euo pipefail
. "$(dirname "${BASH_SOURCE[0]:-$0}")/./env.sh"
here=$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")" && pwd)
remove=; [ "${1:-}" = --remove ] && { remove=1; shift; }
manifest=${1:?usage: $0 [--remove] STAGE_DIR}/AppxManifest.xml
apps=${XDG_DATA_HOME:-$HOME/.local/share}/applications
name=$(grep -oPm1 '<Identity[^>]*?\sName="\K[^"]+' "$manifest")
title=$(grep -oPm1 '<DisplayName>\K[^<]+' "$manifest") || true
case $title in ''|ms-resource:*) title=$name ;; esac
prefix=$(cd "$WINEPREFIX" && pwd)
mapfile -t schemes < <(grep -oP '<uap\d*:Protocol\b[^>]*?\sName="\K[a-z][a-z0-9+.-]*' "$manifest" | sort -u)
[ ${#schemes[@]} -gt 0 ] || { echo "$name declares no protocols"; exit 0; }
file=$apps/wineuwp-url-$name.desktop
if [ -n "$remove" ]; then rm -f "$file"; echo "removed $file"
else
  mkdir -p "$apps"
  { printf '[Desktop Entry]\nType=Application\nName=%s\nNoDisplay=true\n' "$title"
    printf 'Exec=env "WINEPREFIX=%s" "%s/activate-uri.sh" %%u\n' "$prefix" "$here"
    printf 'MimeType='; printf 'x-scheme-handler/%s;' "${schemes[@]}"; echo; } > "$file"
  for s in "${schemes[@]}"; do xdg-mime default "${file##*/}" "x-scheme-handler/$s"; echo "$s: -> $title in $prefix"; done
fi
command -v update-desktop-database > /dev/null && update-desktop-database -q "$apps" || true
