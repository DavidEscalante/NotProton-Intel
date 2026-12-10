#!/bin/sh
# Builds MetalVulkan's MoltenVK (the one DXVK 3 needs) from source, with NotProton's fixes for AMD
# GPUs and for building with Xcode 16 (the macOS 15 SDK).
#
#   tools/build-moltenvk-mv.sh [--install]
#
# Sources go to build/moltenvk-mv (upstream KhronosGroup MoltenVK at the commit MetalVulkan's patch
# is made against, its External dependencies, MetalVulkan's MoltenVK and SPIRV-Cross patches, then
# moltenvk-patch/*.patch). The dylib is built to build/moltenvk-mv/out/libMoltenVK.dylib with
# robustness2 offered on every GPU (tools/patch-moltenvk-robustness2.py). --install copies it over
# <engine>/lib/dxvk3/moltenvk/libMoltenVK.dylib, keeping the MetalVulkan prebuilt as
# libMoltenVK.dylib.metalvulkan-prebuilt.
set -eu

here=$(cd "$(dirname "$0")/.." && pwd)
mv_commit=2119fb6ebedc2cf5818991253fa3ef0ba7df2473   # metalsharp/MetalVulkan v9.2, as tools/build-dxvk3.sh
mvk_commit=5189f8de86ec365860f63bf1da736815cfaea5cd  # KhronosGroup/MoltenVK the patch applies to
work="$here/build/moltenvk-mv"
src="$work/MoltenVK"
dd="$work/derived"
engine="${NOTPROTON_ENGINE:-$HOME/Library/Application Support/notproton/engine}"

mkdir -p "$work/patches"
raw="https://raw.githubusercontent.com/metalsharp/MetalVulkan/$mv_commit"
for f in patches/moltenvk/metalsharp-vkmt.diff patches/spirv-cross/metalsharp.diff scripts/patch-spirv-cross.sh; do
  out="$work/patches/$(echo "$f" | tr / _)"
  [ -s "$out" ] || curl -fsSL -o "$out" "$raw/$f"
done

if [ ! -d "$src/.git" ]; then
  git clone -q --filter=blob:none https://github.com/KhronosGroup/MoltenVK.git "$src"
fi
cd "$src"
git checkout -q -f "$mvk_commit"
git clean -qfd -e External
git apply --whitespace=nowarn "$work/patches/patches_moltenvk_metalsharp-vkmt.diff"
for p in "$here"/moltenvk-patch/*.patch; do
  [ -f "$p" ] && git apply --whitespace=nowarn "$p"
done

# External dependencies at MoltenVK's pinned revisions, SPIRV-Cross with MetalVulkan's changes.
if [ ! -d External/SPIRV-Cross ]; then
  ./fetchDependencies --macos
fi
( cd External/SPIRV-Cross
  if ! grep -q BuiltInFullyCoveredEXT spirv_msl.cpp; then
    git checkout -q -f . && git apply --whitespace=nowarn "$work/patches/patches_spirv-cross_metalsharp.diff"
    bash "$work/patches/scripts_patch-spirv-cross.sh" spirv_msl.cpp
    touch "$work/.externals-stale"
  fi )
if [ -f "$work/.externals-stale" ] || [ ! -d External/build/Release/SPIRVCross.xcframework ]; then
  xcodebuild -project ExternalDependencies.xcodeproj -scheme ExternalDependencies-macOS \
    -destination "generic/platform=macOS" -configuration Release \
    -derivedDataPath "$dd-ext" MACOSX_DEPLOYMENT_TARGET=15.0 build > "$work/externals.log" 2>&1
  PROJECT_DIR="." CONFIGURATION=Release SKIP_PACKAGING="" bash -c '
    . ./Scripts/create_ext_lib_xcframeworks.sh
    . ./Scripts/package_ext_libs_finish.sh' >> "$work/externals.log" 2>&1
  rm -f "$work/.externals-stale"
fi

xcodebuild build -project MoltenVKPackaging.xcodeproj -scheme "MoltenVK Package (macOS only)" \
  -destination "generic/platform=macOS" -configuration Release MACOSX_DEPLOYMENT_TARGET=15.0 \
  GCC_PREPROCESSOR_DEFINITIONS='$(inherited) MVK_USE_METAL_PRIVATE_API=1' \
  -derivedDataPath "$dd" > "$work/moltenvk.log" 2>&1 \
  || { grep -E "error:" "$work/moltenvk.log" | sort -u | head -20; exit 1; }

mkdir -p "$work/out"
cp Package/Release/MoltenVK/dynamic/dylib/macOS/libMoltenVK.dylib "$work/out/"
python3 "$here/tools/patch-moltenvk-robustness2.py" "$work/out/libMoltenVK.dylib"
echo "built: $work/out/libMoltenVK.dylib"

if [ "${1-}" = --install ]; then
  dst="$engine/lib/dxvk3/moltenvk"
  [ -f "$dst/libMoltenVK.dylib.metalvulkan-prebuilt" ] \
    || cp "$dst/libMoltenVK.dylib" "$dst/libMoltenVK.dylib.metalvulkan-prebuilt"
  # A new file, not one written over: macOS keeps the old one's code signature for a loaded path and then refuses it.
  rm -f "$dst/libMoltenVK.dylib"
  cp "$work/out/libMoltenVK.dylib" "$dst/libMoltenVK.dylib"
  echo "installed: $dst/libMoltenVK.dylib"
fi
