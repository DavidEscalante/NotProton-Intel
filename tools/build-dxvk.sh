#!/bin/sh
# Builds DXVK (DirectX 9, 10 and 11) for the Intel engine and puts it in <engine>/lib/dxvk.
#
#   build-dxvk.sh [engine folder]
#
# Wine draws DirectX 9 with OpenGL, which is slow on macOS. DXVK draws it with Vulkan,
# which MoltenVK turns into Metal. DirectX 10/11 stay on DXMT unless a game asks for DXVK
# (NOTPROTON_D3D11=dxvk). Gcenx's DXVK-macOS ships only DirectX 10/11, so this
# builds its 1.10.x source with dxvk-patch/dxvk-macos.patch:
#   - DirectX 9 stops asking for geometry shaders and cull distances, which Metal lacks;
#   - Wine's __wine_dbg_output is called as cdecl (DXVK said stdcall, which unbalances
#     the 32-bit stack once a compiler addresses locals from it);
#   - two header fixes so it builds with current MinGW and clang.
# 64-bit uses Homebrew's mingw-w64. 32-bit uses llvm-mingw (fetched below): Homebrew's
# i686 compiler throws C++ exceptions with SJLJ, which costs every function call, and
# made 32-bit games spend a good part of each frame in that bookkeeping.
# Its shaders also need a newer MoltenVK than the engine's (1.4.2 drops the shadow sampler
# DXVK binds next to each texture, which draws black), so this fetches MetalVulkan's
# MoltenVK into <engine>/lib/dxvk/moltenvk; the run script loads it only for DirectX 9.
# Needs git, meson, ninja, glslang, zstd and mingw-w64.
set -eu
engine=${1:-"$HOME/Library/Application Support/notproton/engine"}
[ -d "$engine/lib/wine" ] || { echo "==> $engine is not an engine" >&2; exit 1; }
repo="$(cd "$(dirname "$0")/.." && pwd)"
commit=8f1e28deed3ad30802f7e1bdff428ec14e6e7817
work="$repo/build/dxvk"
src="$work/src"
mkdir -p "$work"

fetch() {  # url sha256 file
  [ -f "$3" ] || curl -fsSL -o "$3" "$1"
  echo "$2  $3" | shasum -a 256 -c - > /dev/null \
    || { rm -f "$3"; echo "==> $(basename "$3") does not match its checksum" >&2; exit 1; }
}

llvm_ver=20261202
llvm="$work/llvm-mingw-$llvm_ver-ucrt-macos-universal"
if [ ! -x "$llvm/bin/i686-w64-mingw32-clang++" ]; then
  fetch "https://github.com/mstorsjo/llvm-mingw/releases/download/$llvm_ver/llvm-mingw-$llvm_ver-ucrt-macos-universal.tar.xz" \
    cbf33e0d169989c45f250c01e22f6db85471def1c53474a9b408419de2f2e4fa "$work/llvm-mingw.tar.xz"
  tar xf "$work/llvm-mingw.tar.xz" -C "$work"
fi

if [ ! -d "$src/.git" ]; then
  rm -rf "$src"
  git clone -q https://github.com/Gcenx/DXVK-macOS.git "$src"
fi
git -C "$src" checkout -q -f "$commit"
git -C "$src" apply "$repo/dxvk-patch/dxvk-macos.patch"

for arch in 64:x86_64-windows 32:i386-windows; do
  bits=${arch%%:*}; dir=${arch#*:}
  if [ "$bits" = 64 ]; then
    cross="$src/build-win64.txt"; path="$PATH"; strip=x86_64-w64-mingw32-strip
  else
    cross="$repo/dxvk-patch/cross-i686-llvm-mingw.txt"; path="$llvm/bin:$PATH"
    strip="$llvm/bin/i686-w64-mingw32-strip"
  fi
  build="$work/build.$bits"
  # a build folder set up with another compiler is set up again
  [ -f "$build/build.ninja" ] && [ "$(cat "$build/.cross" 2>/dev/null)" = "$cross all" ] \
    || { rm -rf "$build"; PATH="$path" meson setup --cross-file "$cross" --buildtype release \
           --prefix "$work/out.$bits" "$build" "$src" > "$work/meson.$bits.log"
         echo "$cross all" > "$build/.cross"; }
  PATH="$path" ninja -C "$build" install > "$work/ninja.$bits.log"
  mkdir -p "$engine/lib/dxvk/$dir"
  for dll in d3d9 d3d11 dxgi d3d10core; do
    cp "$work/out.$bits/bin/$dll.dll" "$engine/lib/dxvk/$dir/$dll.dll.new"
    "$strip" "$engine/lib/dxvk/$dir/$dll.dll.new"
    mv -f "$engine/lib/dxvk/$dir/$dll.dll.new" "$engine/lib/dxvk/$dir/$dll.dll"
  done
done
git -C "$src" checkout -q -f "$commit"

fetch https://github.com/metalsharp/MetalVulkan/releases/download/v8.0/moltenvk-v8.0-universal.tar.zst \
  847fdb519fc0ded25463f104280bbde70d1fa98fd502780777f6d45d879c1bbd "$work/moltenvk.tar.zst"
rm -rf "$work/moltenvk" && mkdir -p "$work/moltenvk" "$engine/lib/dxvk/moltenvk"
zstd -dc "$work/moltenvk.tar.zst" | tar x -C "$work/moltenvk"
cp "$work"/moltenvk/*/libMoltenVK.dylib "$work"/moltenvk/*/LICENSE.MoltenVK "$engine/lib/dxvk/moltenvk/"
echo "$commit" > "$engine/lib/dxvk/version"
echo "==> DXVK ($(echo $commit | cut -c1-7)) installed in $engine/lib/dxvk"
