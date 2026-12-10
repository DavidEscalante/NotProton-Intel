#!/bin/sh
# notproton CrossOver compatibility tool shim
#
# The Intel version. compat_run.sh runs games in a CrossOver build; this runs them in a free
# Wine with DXMT, in $np_support/engine. The line above is how the dylib recognises a run
# script it wrote, so it stays as it is.
set -e

verb="${1-}"
shift || true

case "$verb" in
  getcompatpath) printf '%s\n' "${STEAM_COMPAT_DATA_PATH-}"; exit 0 ;;
  # Icon and Dock work that compat_run.sh does and this does not.
  shortcut-icons | shortcut-fix | game-tile | game-untile) exit 0 ;;
  waitforexitandrun | run | runinprefix) ;;
  *) echo "notproton: unknown verb '$verb'" >&2; exit 1 ;;
esac

np_support="$HOME/Library/Application Support/notproton"
engine="$np_support/engine"
bridge="$np_support/bridge"
wine="$engine/bin/wine"
wineserver="$engine/bin/wineserver"

[ -n "${STEAM_COMPAT_DATA_PATH-}" ] || { echo "notproton: no STEAM_COMPAT_DATA_PATH" >&2; exit 1; }
mkdir -p "$STEAM_COMPAT_DATA_PATH"
log="$STEAM_COMPAT_DATA_PATH/notproton-run.log"
[ "$(stat -f %z "$log" 2>/dev/null || echo 0)" -le 262144 ] || : > "$log"
say() { echo "=== $*" >> "$log"; }

# $1 is a title and $2 the text. Neither may hold a quote or a backslash.
fail() {
  say "$1: $2"
  osascript -e "display alert \"$1\" message \"$2\" as critical giving up after 60" > /dev/null 2>&1 || true
  exit 1
}

{
  echo "=== notproton run (Intel) $(date)"
  echo "verb=$verb"
  for a in "$@"; do printf '  [%s]\n' "$a"; done
  echo "cwd=$(pwd)"
  env | grep -E '^(STEAM_COMPAT_|Steam|SDL_|WINE|DXMT_|MTL_|NOTPROTON_)' | sort || true
} >> "$log" 2>&1

[ -x "$wine" ] && [ -x "$wineserver" ] \
  || fail "Wine is not set up" "The Wine engine for NotProton is missing. Run the Intel setup script again."
for f in steam.exe steamclient.dll steamclient64.dll tier0_s64.dll vstdlib_s64.dll; do
  [ -f "$bridge/$f" ] \
    || fail "Steam files are missing" "NotProton needs $f to connect games to Steam. Run the Intel setup script again."
done

app_id="${STEAM_COMPAT_APP_ID-}"
case "$app_id" in '' | 0 | *[!0-9]*) app_id="${SteamAppId-}" ;; esac
case "$app_id" in '' | 0 | *[!0-9]*) app_id=$(basename "$STEAM_COMPAT_DATA_PATH") ;; esac
case "$app_id" in *[!0-9]*) app_id=0 ;; esac
# Helpers such as install scripts must not register as the running game.
if [ "$verb" = waitforexitandrun ]; then
  export SteamAppId="${SteamAppId:-$app_id}" SteamGameId="${SteamGameId:-$app_id}"
fi

export WINEPREFIX="$STEAM_COMPAT_DATA_PATH/pfx"
export WINEDEBUG="${WINEDEBUG:-err+all,fixme-all}"
export WINEMSYNC="${WINEMSYNC:-1}"
export WINESERVER="$wineserver"
export WINELOADER="$wine"
export PATH="$engine/bin:$PATH"
export DXMT_LOG_PATH="${DXMT_LOG_PATH:-$STEAM_COMPAT_DATA_PATH}"
# d3d11, dxgi and d3d10core are DXMT's, installed in the engine as builtins.
overrides="dxgi,d3d11,d3d10core=b;steamclient,steamclient64=n;lsteamclient=b;winemenubuilder.exe=d"
export WINEDLLOVERRIDES="${WINEDLLOVERRIDES:+$WINEDLLOVERRIDES;}$overrides"
export STEAM_COMPAT_CLIENT_INSTALL_PATH="${STEAM_COMPAT_CLIENT_INSTALL_PATH:-$HOME/Library/Application Support/Steam/Steam.AppBundle/Steam/Contents/MacOS}"

# Steam has games ignore the pads it stands in for with its own. It cannot make its own without
# the Accessibility permission, and then the game would be left with none.
if [ "${NOTPROTON_INPUT_ACCESS-}" = 0 ] && [ -n "${SDL_GAMECONTROLLER_IGNORE_DEVICES-}" ]; then
  say "Steam Input has no permission, the game reads the controller itself"
  unset SDL_GAMECONTROLLER_IGNORE_DEVICES SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT
fi

# Steam's overlay is a Metal hook that this has not been tried with, so it is opt-in.
unset DYLD_INSERT_LIBRARIES
inserts=""
if [ "${NOTPROTON_OVERLAY-}" = 1 ] && [ -n "${STEAM_DYLD_INSERT_LIBRARIES-}" ]; then
  inserts="$STEAM_DYLD_INSERT_LIBRARIES"
  if [ -f "$np_support/overlay-shim.dylib" ]; then
    export NOTPROTON_OVERLAY_SHIM="$np_support/overlay-shim.dylib"
    inserts="$NOTPROTON_OVERLAY_SHIM:$inserts"
  fi
fi

exec 8>> "$STEAM_COMPAT_DATA_PATH/.notproton-prefix.lock"
/usr/bin/lockf -s -t 120 8 || fail "The game is busy" "Another launch is still preparing this game."

# Copies what $1 holds into $2 without replacing anything, then sets $1 aside.
merge_aside() {
  mkdir -p "$2"
  # Links to the Mac's own folders. Only the links go.
  find "$1" -maxdepth 2 -type l -delete
  # cp -n reports a file it skipped as a failure.
  cp -Rpn "$1/" "$2/" 2>> "$log" || true
  aside="$1.before-notproton"
  [ ! -e "$aside" ] || aside="$aside.$$"
  mv "$1" "$aside"
  say "moved $1 into $2"
}

# Steam Cloud reads and writes users/steamuser, as under Proton, and this Wine calls its user
# "crossover". The folders are real ones, because Wine would link them to the Mac's own.
lay_out_profile() {
  users="$WINEPREFIX/drive_c/users"
  profile="$users/steamuser"
  mkdir -p "$profile"
  for name in crossover "$(id -un)"; do
    if [ "$name" = steamuser ] || [ -L "$users/$name" ]; then continue; fi
    [ ! -d "$users/$name" ] || merge_aside "$users/$name" "$profile"
    ln -s steamuser "$users/$name"
  done
  for folder in Documents Desktop Downloads Music Pictures Videos Templates \
    AppData/Local AppData/Roaming "Local Settings"; do
    [ ! -L "$profile/$folder" ] || rm -f "$profile/$folder"
    mkdir -p "$profile/$folder"
  done
  # The names from before Vista, which some games' cloud settings still use.
  for pair in "My Documents:Documents:Documents" "Application Data:AppData/Roaming:AppData/Roaming" \
    "Local Settings/Application Data:AppData/Local:../AppData/Local"; do
    old="$profile/${pair%%:*}"
    rest=${pair#*:}
    if [ -L "$old" ]; then
      [ "$(readlink "$old")" != "${rest#*:}" ] || continue
      rm -f "$old"
    elif [ -d "$old" ]; then
      merge_aside "$old" "$profile/${rest%%:*}"
    fi
    ln -s "${rest#*:}" "$old"
  done
}
lay_out_profile

engine_id=$(cat "$engine/version" 2>/dev/null || echo unknown)
if [ ! -f "$WINEPREFIX/system.reg" ] \
  || [ "$(cat "$WINEPREFIX/.notproton-engine" 2>/dev/null)" != "$engine_id" ]; then
  say "setting up the prefix with $engine_id"
  WINEDLLOVERRIDES="mscoree,mshtml=d;$WINEDLLOVERRIDES" "$wine" wineboot -u >> "$log" 2>&1 8>&- \
    || fail "Windows setup failed" "Wine could not prepare the folder for this game. See notproton-run.log."
  "$wineserver" -w 8>&- || true
  printf '%s\n' "$engine_id" > "$WINEPREFIX/.notproton-engine"
  lay_out_profile
fi

# Wine hands PlayStation and Switch pads to games as they are, and most games only know Xbox
# pads. With DisableHidraw they all go through SDL and show up as one.
hidraw_off=1
[ "${NOTPROTON_RAW_CONTROLLERS-}" != 1 ] || hidraw_off=0
settings_id="2-$hidraw_off"
if [ "$(cat "$WINEPREFIX/.notproton-settings" 2>/dev/null)" != "$settings_id" ]; then
  settings="$WINEPREFIX/drive_c/notproton-settings.reg"
  printf '%s\r\n' 'Windows Registry Editor Version 5.00' '' \
    '[HKEY_LOCAL_MACHINE\Software\Microsoft\Windows NT\CurrentVersion\AeDebug]' '"Auto"="0"' '' \
    '[HKEY_CURRENT_USER\Software\Wine\WineDbg]' '"ShowCrashDialog"=dword:00000000' '' \
    '[HKEY_LOCAL_MACHINE\System\CurrentControlSet\Services\WineBus]' "\"DisableHidraw\"=dword:0000000$hidraw_off" '' \
    '[HKEY_LOCAL_MACHINE\Software\Classes\steam]' '"URL Protocol"=""' '' \
    '[HKEY_LOCAL_MACHINE\Software\Classes\steam\shell\open\command]' \
    '@="\"C:\\Program Files (x86)\\Steam\\steam.exe\" \"%1\""' '' > "$settings"
  if "$wine" reg import 'C:\notproton-settings.reg' >> "$log" 2>&1 8>&-; then
    printf '%s\n' "$settings_id" > "$WINEPREFIX/.notproton-settings"
  else
    say "registry settings not imported"
  fi
  rm -f "$settings"
  # Wine only reads the controller setting when it starts.
  "$wineserver" -w 8>&- || true
fi

place() {
  cmp -s "$1" "$2" && return 0
  mkdir -p "$(dirname "$2")"
  rm -f "$2"
  cp -p "$1" "$2" || fail "Steam files could not be copied" "NotProton could not write into the folder for this game."
}
prefix_steam="$WINEPREFIX/drive_c/Program Files (x86)/Steam"
for f in steam.exe steamclient.dll steamclient64.dll tier0_s64.dll vstdlib_s64.dll; do
  place "$bridge/$f" "$prefix_steam/$f"
done
place "$bridge/steam.exe" "$WINEPREFIX/drive_c/windows/system32/steam.exe"
place "$engine/lib/wine/x86_64-windows/lsteamclient.dll" "$prefix_steam/lsteamclient.dll"
place "$engine/lib/wine/x86_64-windows/lsteamclient.dll" "$WINEPREFIX/drive_c/windows/system32/lsteamclient.dll"
if [ -d "$WINEPREFIX/drive_c/windows/syswow64" ]; then
  place "$engine/lib/wine/i386-windows/lsteamclient.dll" "$WINEPREFIX/drive_c/windows/syswow64/lsteamclient.dll"
  [ ! -f "$bridge/legacycompat/Steam.dll" ] \
    || place "$bridge/legacycompat/Steam.dll" "$WINEPREFIX/drive_c/windows/syswow64/Steam.dll"
fi
# Steam runs a game's install script with Windows programs the macOS client does not have.
legacy="$STEAM_COMPAT_CLIENT_INSTALL_PATH/legacycompat"
for f in "$bridge/legacycompat"/*; do
  [ ! -f "$f" ] || place "$f" "$legacy/${f##*/}"
done
mkdir -p "$WINEPREFIX/drive_c/windows/system32/config"

# DirectX 9 goes through DXVK (Vulkan, then Metal) when tools/build-dxvk.sh has put it in the
# engine: Wine's own d3d9 draws with OpenGL, which is slow on macOS. NOTPROTON_D3D9=wined3d
# in a game's launch options goes back to Wine's.
# DirectX 10/11 stay on DXMT (straight to Metal); NOTPROTON_D3D11=dxvk in a game's launch
# options sends them through DXVK instead, for games DXMT draws badly or slowly.
# NOTPROTON_DXVK=3 uses DXVK 3 (tools/build-dxvk3.sh) instead of 1.10, with its own MoltenVK
# for DirectX 9 and 11 alike.
dxvk="$engine/lib/dxvk"
[ "${NOTPROTON_DXVK-}" != 3 ] || [ ! -f "$engine/lib/dxvk3/x86_64-windows/d3d11.dll" ] \
  || dxvk="$engine/lib/dxvk3"
dxvk_dlls=""
[ "${NOTPROTON_D3D9:-dxvk}" = wined3d ] || [ ! -f "$dxvk/x86_64-windows/d3d9.dll" ] \
  || dxvk_dlls="d3d9"
[ "${NOTPROTON_D3D11:-dxmt}" != dxvk ] || [ ! -f "$dxvk/x86_64-windows/d3d11.dll" ] \
  || dxvk_dlls="$dxvk_dlls d3d11 dxgi d3d10core"
for dll in $dxvk_dlls; do
  place "$dxvk/x86_64-windows/$dll.dll" "$WINEPREFIX/drive_c/windows/system32/$dll.dll"
  [ ! -d "$WINEPREFIX/drive_c/windows/syswow64" ] \
    || place "$dxvk/i386-windows/$dll.dll" "$WINEPREFIX/drive_c/windows/syswow64/$dll.dll"
  export WINEDLLOVERRIDES="$WINEDLLOVERRIDES;$dll=n"
done
case " $dxvk_dlls " in *" d3d9 "*) ;; *) export WINEDLLOVERRIDES="$WINEDLLOVERRIDES;d3d9=b" ;; esac
if [ -n "$dxvk_dlls" ]; then
  export DXVK_LOG_PATH="${DXVK_LOG_PATH:-$STEAM_COMPAT_DATA_PATH}"
  export DXVK_STATE_CACHE_PATH="${DXVK_STATE_CACHE_PATH:-$STEAM_COMPAT_DATA_PATH}"
  # A shader DXVK has not seen yet is compiled in the background and its objects skipped
  # for those frames, instead of the game stopping until it is ready (DXVK_ASYNC=0 to stop).
  export DXVK_ASYNC="${DXVK_ASYNC:-1}"
  export MVK_CONFIG_SHOULD_MAXIMIZE_CONCURRENT_COMPILATION="${MVK_CONFIG_SHOULD_MAXIMIZE_CONCURRENT_COMPILATION:-1}"
  # Wine opens libMoltenVK.dylib by name, so a folder in DYLD_LIBRARY_PATH picks which one.
  # DirectX 9 needs the newer one (the engine's draws its shadow lookups black). DirectX 11
  # keeps the engine's: with the newer one it ran at half speed and crashed in 2 of 4 runs.
  # DXVK 3 is built for its MoltenVK and uses it for both.
  case "${dxvk##*/} $dxvk_dlls " in "dxvk "*" d3d11 "*) ;; *)
    [ ! -f "$dxvk/moltenvk/libMoltenVK.dylib" ] \
      || export DYLD_LIBRARY_PATH="$dxvk/moltenvk${DYLD_LIBRARY_PATH:+:$DYLD_LIBRARY_PATH}" ;;
  esac
  say "DXVK $(cut -c1-7 "$dxvk/version" 2>/dev/null) for:$(echo " $dxvk_dlls" | sed 's/ dxgi d3d10core//')"
fi
exec 8>&-

game_log="$STEAM_COMPAT_DATA_PATH/notproton-wine.log"
start() {
  # env is a protected binary and would drop DYLD_INSERT_LIBRARIES.
  if [ -n "$inserts" ]; then export DYLD_INSERT_LIBRARIES="$inserts"; fi
  exec "$@"
}

# shellcheck disable=SC2016 # a Windows path
shim='c:\windows\system32\steam.exe'
if [ "$verb" != waitforexitandrun ]; then
  status=0
  if [ "$verb" = runinprefix ]; then "$wine" "$@" >> "$log" 2>&1 || status=$?
  else "$wine" "$shim" "$@" >> "$log" 2>&1 || status=$?
  fi
  say "helper exited $status"
  exit "$status"
fi

stop() {
  "$wineserver" -k >> "$log" 2>&1 || true
  "$wineserver" -w >> "$log" 2>&1 || true
}
# Steam's Stop button signals this script.
trap 'say "stopped by Steam"; stop; exit 143' TERM INT HUP

# Quake picks Vulkan, which draws black on AMD here. DirectX 11 goes through DXMT.
case "$app_id:${1##*/}" in
  2310:[Qq]uake_x64_steam.exe) set -- "$@" +r_rhirenderfamily d3d11 ;;
esac

# Two parts of Unreal Engine that DXMT cannot draw on AMD, each with a setting around it:
# - The colour table is built with a geometry shader that fails to link, which leaves
#   everything but the menus black. A compute shader can build it instead.
# - Volumetric fog fails to compile and turns about every other frame black. Unreal switches
#   it on with high shadow quality. Without it the plain height fog is drawn.
# The engine deletes an Engine.ini it has nothing of its own in, so this runs at every launch.
unreal_settings() {
  for bin in "${STEAM_COMPAT_INSTALL_PATH:-/nonexistent}"/*/Binaries/Win64 \
    "${STEAM_COMPAT_INSTALL_PATH:-/nonexistent}"/*/*/Binaries/Win64; do
    [ -d "$bin" ] || continue
    root=${bin%/Binaries/Win64}
    project=${root##*/}
    # Content/Paks is what tells a game's folder from the engine's and from plugins.
    [ -d "$root/Content/Paks" ] || continue
    for platform in Windows WindowsNoEditor; do
      ini="$WINEPREFIX/drive_c/users/steamuser/AppData/Local/$project/Saved/Config/$platform/Engine.ini"
      if [ -f "$ini" ]; then
        case "$(head -c 2 "$ini" | od -An -tx1 | tr -d ' ')" in fffe | feff) continue ;; esac
      fi
      mkdir -p "${ini%/*}"
      for setting in r.PostProcessing.PreferCompute=1 r.VolumetricFog=0; do
        # Leaves a choice already made alone.
        if LC_ALL=C grep -qF "${setting%=*}=" "$ini" 2>/dev/null; then continue; fi
        printf '\r\n[SystemSettings]\r\n%s\r\n' "$setting" >> "$ini"
        say "Unreal Engine: $setting for $project ($platform)"
      done
    done
  done
}
unreal_settings || say "Unreal Engine settings could not be written"

say "launching: $*"
(start "$wine" "$shim" "$@") > "$game_log" 2>&1 &
game=$!
/usr/bin/caffeinate -d -i -w "$game" > /dev/null 2>&1 &
status=0
wait "$game" || status=$?
say "game exited $status"
stop
exit "$status"
