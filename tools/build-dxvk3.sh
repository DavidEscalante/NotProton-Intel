#!/bin/sh
# Builds DXVK 3 (DirectX 9, 10 and 11) for the Intel engine and puts it in <engine>/lib/dxvk3.
#
#   build-dxvk3.sh [engine folder]
#
# A game uses it with NOTPROTON_DXVK=3 in its launch options (with NOTPROTON_D3D11=dxvk for
# DirectX 10 and 11); without that, games keep DXVK 1.10 from tools/build-dxvk.sh.
#
# DXVK 3 comes from MetalSharp's MetalVulkan, which ports it to MoltenVK, and runs on
# MetalVulkan's MoltenVK. Both target Apple GPUs; two changes make them work on AMD:
#   - tools/patch-moltenvk-robustness2.py offers VK_EXT_robustness2, which DXVK 3 requires
#     and MoltenVK reported only on Apple GPUs;
#   - dxvk-patch/dxvk3-macos.patch draws render targets of 3D textures into their depth
#     planes, since MoltenVK makes 2D views of 3D images only on Apple GPUs.
#   - dxvk-patch/dxvk3-async-pipelines.patch compiles a pipeline a draw needs in the
#     background and skips its draws until it is ready (DXVK_ASYNC=0 turns it off),
#     since MoltenVK has no graphics pipeline libraries and new shaders froze the game.
# Needs git, meson, ninja and zstd; llvm-mingw comes from tools/build-dxvk.sh.
set -eu
engine=${1:-"$HOME/Library/Application Support/notproton/engine"}
[ -d "$engine/lib/wine" ] || { echo "==> $engine is not an engine" >&2; exit 1; }
repo="$(cd "$(dirname "$0")/.." && pwd)"
commit=2119fb6ebedc2cf5818991253fa3ef0ba7df2473   # MetalVulkan v9.2, DXVK 3.2.1
release=v9.2
work="$repo/build/dxvk3"
src="$work/mv"
llvm="$repo/build/dxvk/llvm-mingw-20261202-ucrt-macos-universal"
[ -x "$llvm/bin/x86_64-w64-mingw32-clang" ] \
  || { echo "==> run tools/build-dxvk.sh first, it fetches llvm-mingw" >&2; exit 1; }
mkdir -p "$work"

fetch() {  # url sha256 file
  [ -f "$3" ] || curl -fsSL -o "$3" "$1"
  echo "$2  $3" | shasum -a 256 -c - > /dev/null \
    || { rm -f "$3"; echo "==> $(basename "$3") does not match its checksum" >&2; exit 1; }
}

# Only dxvk/ of MetalVulkan, and the submodules it builds with
if [ ! -d "$src/.git" ]; then
  git clone -q --filter=blob:none --no-checkout https://github.com/metalsharp/MetalVulkan.git "$src"
  git -C "$src" sparse-checkout set --no-cone /dxvk/ /.gitmodules
fi
git -C "$src" fetch -q --depth 1 origin "$commit"
git -C "$src" checkout -q -f "$commit"
git -C "$src" submodule update -q --init --depth 1 dxvk/include/native/directx \
  dxvk/include/vulkan dxvk/include/spirv dxvk/subprojects/libdisplay-info dxvk/subprojects/dxbc-spirv
git -C "$src/dxvk/subprojects/dxbc-spirv" submodule update -q --init --depth 1
dxbc="$src/dxvk/subprojects/dxbc-spirv"
git -C "$dxbc" apply -R --check "$src/dxvk/patches/dxbc-spirv-moltenvk.patch" 2>/dev/null \
  || git -C "$dxbc" apply "$src/dxvk/patches/dxbc-spirv-moltenvk.patch"
for p in "$repo"/dxvk-patch/dxvk3-*.patch; do git -C "$src" apply "$p"; done

for lane in x86_64:x86_64-w64-mingw32:x86_64-windows:x86_64 i386:i686-w64-mingw32:i386-windows:x86; do
  name=${lane%%:*}; rest=${lane#*:}; triple=${rest%%:*}; rest=${rest#*:}
  dir=${rest%%:*}; family=${rest#*:}
  build="$work/build.$name"
  cross="$work/cross-$name.txt"
  cat > "$cross" <<CROSS
[binaries]
c = '$triple-clang'
cpp = '$triple-clang++'
ar = 'llvm-ar'
strip = 'llvm-strip'
windres = '$triple-windres'
[host_machine]
system = 'windows'
cpu_family = '$family'
cpu = '$([ "$name" = i386 ] && echo i686 || echo x86_64)'
endian = 'little'
[properties]
needs_exe_wrapper = true
CROSS
  # macOS compiler flags would reach the Windows cross compilers
  [ -f "$build/build.ninja" ] || env -u CFLAGS -u CXXFLAGS -u LDFLAGS -u CPPFLAGS PATH="$llvm/bin:$PATH" \
    meson setup --cross-file "$cross" --buildtype release -Db_ndebug=if-release \
      "$build" "$src/dxvk" > "$work/meson.$name.log"
  env -u CFLAGS -u CXXFLAGS -u LDFLAGS -u CPPFLAGS PATH="$llvm/bin:$PATH" \
    ninja -C "$build" > "$work/ninja.$name.log"
  mkdir -p "$engine/lib/dxvk3/$dir"
  for dll in d3d9/d3d9 d3d10/d3d10core d3d11/d3d11 dxgi/dxgi; do
    "$llvm/bin/llvm-strip" -o "$engine/lib/dxvk3/$dir/${dll##*/}.dll.new" "$build/src/$dll.dll"
    mv -f "$engine/lib/dxvk3/$dir/${dll##*/}.dll.new" "$engine/lib/dxvk3/$dir/${dll##*/}.dll"
  done
done
git -C "$src" checkout -q -f "$commit"

fetch "https://github.com/metalsharp/MetalVulkan/releases/download/$release/moltenvk-$release-universal.tar.zst" \
  13b003d2174476b8f8a82fc9e9105dcd8b97b98fb38dc94e8b8382e555c0e013 "$work/moltenvk.tar.zst"
rm -rf "$work/moltenvk" && mkdir -p "$work/moltenvk"
zstd -dc "$work/moltenvk.tar.zst" | tar x -C "$work/moltenvk"
mkdir -p "$engine/lib/dxvk3/moltenvk"
# New files, not ones written over: macOS keeps a loaded path's old code signature and refuses it.
for f in "$work"/moltenvk/*/*.dylib; do rm -f "$engine/lib/dxvk3/moltenvk/${f##*/}"; done
cp "$work"/moltenvk/*/*.dylib "$work"/moltenvk/*/LICENSE* "$work"/moltenvk/*/ACKNOWLEDGEMENTS* \
  "$engine/lib/dxvk3/moltenvk/"
# MoltenVK built from source with the AMD fixes (tools/build-moltenvk-mv.sh) replaces the release's.
own="$repo/build/moltenvk-mv/out/libMoltenVK.dylib"
if [ -f "$own" ]; then
  cp "$engine/lib/dxvk3/moltenvk/libMoltenVK.dylib" "$engine/lib/dxvk3/moltenvk/libMoltenVK.dylib.metalvulkan-prebuilt"
  rm -f "$engine/lib/dxvk3/moltenvk/libMoltenVK.dylib"
  cp "$own" "$engine/lib/dxvk3/moltenvk/libMoltenVK.dylib"
fi
/usr/bin/python3 -I "$repo/tools/patch-moltenvk-robustness2.py" "$engine/lib/dxvk3/moltenvk/libMoltenVK.dylib"
cp "$src/dxvk/LICENSE" "$engine/lib/dxvk3/LICENSE.dxvk"
echo "$commit" > "$engine/lib/dxvk3/version"
echo "==> DXVK 3 (MetalVulkan $release) installed in $engine/lib/dxvk3"
