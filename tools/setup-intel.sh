#!/bin/bash
# Puts the Intel build of NotProton into Steam, or takes it out again.
#
#   tools/setup-intel.sh install     dylib, signatures, tool entry and bridge, then Steam.app
#   tools/setup-intel.sh uninstall   undoes all of it, games and their saves stay
#   tools/setup-intel.sh status      what is in place
#
# The Wine engine is a folder with bin/wine, bin/wineserver and lib/wine, plus a "version"
# file. It goes to ~/Library/Application Support/notproton/engine.
set -euo pipefail

repo=$(cd "$(dirname "$0")/.." && pwd)
support="$HOME/Library/Application Support/notproton"
steam_data="$HOME/Library/Application Support/Steam"
app="${STEAM_APP:-/Applications/Steam.app}"
plist="$app/Contents/Info.plist"
# Outside Steam.app, so that a new build does not change Steam's signature. macOS ties the
# Accessibility permission Steam Input needs to that signature.
dylib="$support/notproton.dylib"
old_dylib="$app/Contents/MacOS/notproton.dylib"
backup="$support/backups"
tool=notproton-intel
pb=/usr/libexec/PlistBuddy

say() { echo "==> $*"; }
die() { echo "==> $*" >&2; exit 1; }

need_steam_closed() {
  ! pgrep -x steam_osx > /dev/null || die "Steam is running. Quit it first."
}

sign() { codesign -f -s - "$1" 2>&1 | grep -v 'replacing existing signature' || true; codesign --verify "$1"; }

install_all() {
  [ "$(uname -m)" = x86_64 ] || die "This is the Intel build."
  [ -f "$repo/out/notproton.dylib" ] || die "Build it first: make dylib"
  [ -f "$plist" ] || die "There is no Steam at $app"
  need_steam_closed
  existing=$("$pb" -c 'Print :LSEnvironment:DYLD_INSERT_LIBRARIES' "$plist" 2>/dev/null || true)
  [ -z "$existing" ] || [ "$existing" = "$dylib" ] || [ "$existing" = "$old_dylib" ] || die "Steam already loads something else: $existing"

  mkdir -p "$support/signatures/macos.x86_64" "$backup"
  cp -f "$repo"/signatures/macos.x86_64/*.json "$support/signatures/macos.x86_64/"
  for f in iconmaker appinfo overlay-shim.dylib; do
    [ ! -f "$repo/out/$f" ] || cp -f "$repo/out/$f" "$support/$f"
  done
  version=$(cat "$support/engine/version" 2>/dev/null || true)
  [ -n "$version" ] || say "note: no Wine engine yet, games will not start"
  # name, build, flavor, what Steam shows. "rosetta" is what upstream calls x86_64 Wine.
  printf '%s\t%s\trosetta\t%s\n' "$tool" "${version:-none}" "NotProton (Wine + DXMT)" > "$support/tools"

  if [ ! -d "$backup/Steam.app" ]; then
    cp -Rp "$app" "$backup/Steam.app"
    say "kept an untouched copy of Steam.app in $backup"
  fi
  cp -f "$repo/out/notproton.dylib" "$dylib.new"
  sign "$dylib.new"
  mv -f "$dylib.new" "$dylib"
  if [ "$existing" = "$dylib" ] && [ ! -e "$old_dylib" ] && codesign --verify "$app" 2>/dev/null; then
    say "Steam.app is already set up, left as it is"
  else
    rm -f "$old_dylib"
    "$pb" -c 'Add :LSEnvironment dict' "$plist" 2>/dev/null || true
    "$pb" -c 'Delete :LSEnvironment:DYLD_INSERT_LIBRARIES' "$plist" 2>/dev/null || true
    "$pb" -c "Add :LSEnvironment:DYLD_INSERT_LIBRARIES string $dylib" "$plist"
    sign "$app/Contents/MacOS/steam_osx"
    sign "$app"
    /System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister -f "$app"
    say "Steam.app has a new signature. For controllers, turn Steam off and on again in"
    say "System Settings > Privacy & Security > Accessibility, or remove it there and add it."
  fi
  say "installed. Open Steam the normal way."
}

uninstall_all() {
  need_steam_closed
  if [ -d "$backup/Steam.app" ]; then
    rm -rf "$app.notproton-new"
    cp -Rp "$backup/Steam.app" "$app.notproton-new"
    rm -rf "$app"
    mv "$app.notproton-new" "$app"
    say "put back the untouched Steam.app"
  else
    say "no saved Steam.app, left $app alone"
  fi
  rm -f "$steam_data/compatibilitytools.d/$tool"/{compatibilitytool.vdf,toolmanifest.vdf,run,flavor,build}
  rmdir "$steam_data/compatibilitytools.d/$tool" 2>/dev/null || true
  rm -rf "${support:?}/signatures" "$support/tools" "$support/engine" "$support/bridge" \
    "$support/iconmaker" "$support/appinfo" "$support/overlay-shim.dylib" "$dylib" "$backup"
  say "uninstalled. Games and saves in $steam_data/steamapps are untouched."
}

status_all() {
  if [ "$("$pb" -c 'Print :LSEnvironment:DYLD_INSERT_LIBRARIES' "$plist" 2>/dev/null)" = "$dylib" ]; then
    say "Steam.app loads the dylib"
  else
    say "Steam.app is untouched, missing or set up by an older version"
  fi
  say "engine: $(cat "$support/engine/version" 2>/dev/null || echo none)"
  for f in steam.exe steamclient.dll steamclient64.dll tier0_s64.dll vstdlib_s64.dll; do
    [ -f "$support/bridge/$f" ] || say "bridge is missing $f"
  done
  [ ! -f "$support/notproton.log" ] || grep -E 'hooks installed|signatures .* resolved|input access|error' "$support/notproton.log" | tail -5
}

case "${1-}" in
  install) install_all ;;
  uninstall) uninstall_all ;;
  status) status_all ;;
  *) sed -n '2,10p' "$0"; exit 2 ;;
esac
