# NotProton on Intel Macs

This branch is an unofficial port of [NotProton](https://github.com/NotProtonNot/NotProton) to
Intel Macs with an AMD GPU. Upstream supports Apple Silicon and CrossOver. This port runs
natively on x86_64 and uses a free Wine with [DXMT](https://github.com/3Shain/dxmt) instead of
CrossOver. Please do not report problems with it to the NotProton, DXMT or Whisky projects.

## Status

Early, and tested on one computer only: an Intel Core i9-10900KF with a Radeon RX 6950 XT
(a Hackintosh), macOS 15.7.5, Steam client build 1794536281. An AMD Ryzen 5 5500 Hackintosh
with a Radeon RX 6600 also runs 32-bit programs, after a fix to Wine's `wow64cpu.dll` that
`tools/make-engine.sh` applies (`tools/patch-wow64cpu.py`); without it they crash on AMD
processors.

| Game | Result |
| --- | --- |
| METAL SLUG 3 | plays |
| Quake (2021) | plays, in DirectX 11 mode |
| Dumpster Gang (Unreal Engine) | plays, without volumetric fog |
| Battlezone: Combat Commander | plays, only a short session so far |
| Alice: Madness Returns (DirectX 9, 32-bit) | plays, through DXVK; slows down with PhysX on, as on Windows |

What does not work:

- DirectX 12 games, and kernel anti-cheat.
- Vulkan: the one game tried in Vulkan mode, Quake, drew black.
- Controller rumble and Steam's CEG DRM, which are not ported. The NotProton app is not either.
- The Steam overlay is off. `NOTPROTON_OVERLAY=1` turns it on, untested.

DXMT itself calls its support for AMD GPUs experimental.

## Installing

There is no installer, so it has to be built. You need Xcode's command line tools and:

    brew install mingw-w64 bison
    pip3 install capstone

1. Build the library that goes into Steam:

       make dylib

2. Download `Libraries.tar.gz` (479 MB) from
   [frankea/Whisky v4.8.7](https://github.com/frankea/Whisky/releases/tag/v4.8.7), which holds
   Wine 11.19 and DXMT 0.80, and unpack it. Its sha256 is
   `c0255fda329db7feaf5e6bf1bca4a80236a2f12cd8a48f470517c4162114c372`. Then:

       tools/make-engine.sh path/to/Libraries "$HOME/Library/Application Support/notproton/engine"

3. Build and place the bridge between Windows games and Steam. This downloads the Wine and
   Proton sources and Valve's Windows client files:

       export PATH="/usr/local/opt/bison/bin:$PATH"
       bridge/setup-wine-tree.sh
       CX_ROOT="$HOME/Library/Application Support/notproton/engine" lsteamclient/build.sh --install
       steam-shim/build.sh --install
       bridge/fetch-valve.sh --install

4. Optional, for DirectX 9 games: build DXVK. Without it they use Wine's own DirectX 9, which
   draws with OpenGL and is slow. This needs `brew install meson ninja glslang zstd` and
   downloads DXVK-macOS, llvm-mingw (for 32-bit games) and a newer MoltenVK:

       tools/build-dxvk.sh

5. Open Steam once so that it updates itself, quit it, and run:

       tools/setup-intel.sh install

   This changes `/Applications/Steam.app` and signs it ad hoc. An untouched copy is kept in
   `~/Library/Application Support/notproton/backups`. The library itself stays outside Steam.app,
   so installing a newer build does not sign Steam again.

Windows games in the library then have an Install button. `tools/setup-intel.sh uninstall` puts
Steam back and removes the engine and the bridge, and leaves games and saves alone.

## Controllers

Games see a controller as an Xbox pad. For the ones that read a PlayStation controller
themselves, start Steam with `NOTPROTON_RAW_CONTROLLERS=1`.

Steam Input (button remapping, the desktop layout) needs Steam allowed in System Settings >
Privacy & Security > Accessibility. Without it games read the controller directly. macOS ties
that permission to the signature, so after `tools/setup-intel.sh install` says that Steam.app has
a new signature, remove Steam from that list and add it again.

Some generic pads with an Xbox layout report themselves as a PlayStation 4 controller, so Steam
shows the wrong buttons. To have Steam treat one as an Xbox 360 controller, put its USB id in a
file and restart Steam:

    echo 054c:09cc >> "$HOME/Library/Application Support/notproton/xbox-controllers"

`hidutil list` shows the ids. A real PlayStation 4 controller with the same id is then an Xbox one
to Steam too. Delete the file to undo it.

If the Home button opens the Games folder in Launchpad instead of Big Picture, turn off "Press
Home button to open Launchpad" in System Settings > Game Controllers.

## When a game does not work

Logs are in `~/Library/Application Support/Steam/steamapps/compatdata/<app id>`:
`notproton-run.log` is the launch and `notproton-wine.log` is the game's own output.

A game with sound and a black picture is often using Vulkan. Look for a DirectX 11 setting or
launch option.

Launch options that change how a game draws, put before `%command%`:

- `NOTPROTON_D3D11=dxvk` sends DirectX 10 and 11 through DXVK instead of DXMT.
- `NOTPROTON_D3D9=wined3d` sends DirectX 9 back to Wine's own, when DXVK draws a game wrong.
- `MTL_HUD_ENABLED=1` shows Apple's frame rate overlay.

## How it differs from upstream

- `dylib/core/x64_hook.c` and `dylib/util/x64.h` are a small x86_64 hook engine and decoder, used
  in place of Dobby. `make x64hookcheck` tests them.
- `dylib/resolver/anchor_x64.h`, `dylib/feats/compat_x64.h` and `dylib/feats/webui_x64.h` find
  Steam's functions and structure offsets in x86_64 code, with the signatures in
  `signatures/macos.x86_64`.
- `dylib/feats/compat_run_x64.sh` is the launch script, with the settings for single games and
  for Unreal Engine.
- `ntdll-patch` is upstream's, with a fix for builds that keep the module pointer in `ebx`.

The licenses are upstream's, see `LICENSE` and `NOTICE`.
