#!/bin/sh
# Lays out a downloaded Whisky Libraries folder (Wine + DXMT) as the Intel engine.
#
#   make-engine.sh <Libraries folder> <engine folder>
#
# DXMT's d3d11, dxgi and d3d10core replace Wine's own in lib/wine, marked as Wine builtins
# the way 'winebuild --builtin' does it, so a prefix needs no copies of its own. ntdll gets
# the detour that sends Steam's Windows client library to lsteamclient. Needs mingw-w64 and
# python3 with capstone.
set -eu
[ $# -eq 2 ] || { echo "usage: $0 <Libraries folder> <engine folder>" >&2; exit 1; }
src=$1
dst=$2
[ -x "$src/Wine/bin/wineserver" ] && [ -f "$src/DXMT/x64/d3d11.dll" ] \
  || { echo "==> $src does not hold Wine and DXMT" >&2; exit 1; }
[ ! -e "$dst" ] || { echo "==> $dst already exists" >&2; exit 1; }

part="$dst.part"
rm -rf "$part"
mkdir -p "$(dirname "$dst")"
cp -c -R "$src/Wine" "$part" 2>/dev/null || { rm -rf "$part"; cp -R "$src/Wine" "$part"; }

for pair in x64:x86_64-windows x32:i386-windows; do
  for f in d3d11 dxgi d3d10core; do
    out="$part/lib/wine/${pair#*:}/$f.dll"
    rm -f "$out"
    cp "$src/DXMT/${pair%%:*}/$f.dll" "$out"
    /usr/bin/python3 -I - "$out" <<'PY'
import struct, sys
with open(sys.argv[1], 'r+b') as f:
    head = f.read(64)
    if head[:2] != b'MZ' or struct.unpack_from('<I', head, 60)[0] < 96:
        sys.exit('no room for the builtin mark in ' + sys.argv[1])
    f.seek(64)
    f.write(b'Wine builtin DLL'.ljust(32, b'\0'))
PY
  done
done

patch="$(cd "$(dirname "$0")/../ntdll-patch" && pwd)"
part="$(cd "$part" && pwd)"
for spec in build.sh:detour2-intel.bin:x86_64-windows build32.sh:detour32-intel.bin:i386-windows; do
  script=${spec%%:*}
  rest=${spec#*:}
  dll="$part/lib/wine/${rest#*:}/ntdll.dll"
  "$patch/$script" "$dll" intel
  python3 "$patch/apply.py" "$dll" "$dll.patched" "$patch/${rest%%:*}"
  mv "$dll.patched" "$dll"
done
# 32-bit programs crash on AMD Ryzen Hackintoshes without this; no change on Intel.
/usr/bin/python3 -I "$(dirname "$patch")/tools/patch-wow64cpu.py" \
  "$part/lib/wine/x86_64-windows/wow64cpu.dll"

key() { /usr/libexec/PlistBuddy -c "Print :$1" "$src/WhiskyWineVersion.plist"; }
echo "$(key version:major).$(key version:minor).$(key version:patch)-dxmt$(key dxmtVersion)" > "$part/version"
mv "$part" "$dst"
echo "==> engine $(cat "$dst/version") ready in $dst"
