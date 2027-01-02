# ☆ nx-ovlloader (HOS 16.0.0+)

[![platform](https://img.shields.io/badge/platform-Switch%201%20%7C%202-898c8c?logo=C.svg)](https://gbatemp.net/forums/nintendo-switch.283/?prefix_id=44)
[![language](https://img.shields.io/badge/language-C-ba1632?logo=C.svg)](https://github.com/topics/c)
[![ISC License](https://img.shields.io/badge/license-ISC-189c11.svg)](https://github.com/ppkantorski/nx-ovlloader/blob/master/LICENSE.md)
[![Latest Version](https://img.shields.io/github/v/release/ppkantorski/nx-ovlloader?label=latest&color=blue)](https://github.com/ppkantorski/nx-ovlloader/releases/latest)
[![GitHub Downloads](https://img.shields.io/github/downloads/ppkantorski/nx-ovlloader/total?color=6f42c1)](https://github.com/ppkantorski/nx-ovlloader/releases)
[![GitHub issues](https://img.shields.io/github/issues/ppkantorski/nx-ovlloader?color=222222)](https://github.com/ppkantorski/nx-ovlloader/issues)
[![GitHub stars](https://img.shields.io/github/stars/ppkantorski/nx-ovlloader)](https://github.com/ppkantorski/nx-ovlloader/stargazers)

**nx-ovlloader** is the loader sysmodule behind the [Ultrahand](https://github.com/ppkantorski/Ultrahand-Overlay) / Tesla overlay system on the Nintendo Switch and Nintendo Switch 2. It starts at boot, maps overlay NROs into memory and chainloads `/switch/.overlays/ovlmenu.ovl`, so overlays can be opened from any game or application.

It is based on [nx-hbloader](https://github.com/switchbrew/nx-hbloader), with an adjustable heap, recovery from overlay crashes, and self-relaunch through [nx-ovlreloader](https://github.com/ppkantorski/nx-ovlreloader) (Switch 1) or kaiHEN (Switch 2).

---

## Features

- **Overlay chainloading:** loads `/switch/.overlays/ovlmenu.ovl` (Ultrahand Overlay, or Tesla Menu on Switch 1) at boot and again whenever an overlay exits.
- **Adjustable heap:** set with Ultrahand's Overlay Memory slider (`/config/nx-ovlloader/heap_size.bin`) and applied without a reboot. Until a size is set, the default is used:

  | Console | Default heap |
  |---|---|
  | Switch 1, HOS 24.0.0+ | 6 MB |
  | Switch 1, HOS 23.x | 10 MB |
  | Switch 1, HOS 21.0.0 to 22.x | 4 MB |
  | Switch 1, HOS 20.x | 6 MB |
  | Switch 1, HOS 19.x | 10 MB |
  | Switch 1, older firmware | 6 MB |
  | Switch 2 | 48 MB (see [Switch 2](#switch-2-kaihen)) |

  If the system can't give that much memory, the loader starts with a smaller heap.
- **Crash recovery:** if an overlay crashes, the loader restarts itself and the overlay menu comes back. The exception is a menu that crashes within 10 seconds of the loader starting, so a damaged `ovlmenu.ovl` can't restart forever.
- **Load recovery:** an overlay that is missing, incomplete or still being copied is tried twice more, a second apart. If it still won't load, or is too large for the heap, the loader goes back to the overlay menu.
- **Missing menu:** if `ovlmenu.ovl` is missing, the loader looks for it for 10 seconds, then quits (Switch 1). On Switch 2, it waits until the file is there.
- **Control flags:** `/config/nx-ovlloader/exit_flag.bin` makes the loader exit when the current overlay closes, and `reload_flag.bin` makes it restart. Each is deleted as soon as it's read.
- **Auto-relaunch (Switch 1):** to restart, it uses `pmshell` to start [nx-ovlreloader](https://github.com/ppkantorski/nx-ovlreloader) (`0x420000000007E51B`), which starts nx-ovlloader again without restarting the console.
- **Rotating NRO addresses (Switch 1):** overlays are mapped within a fixed 64 GB to 256 GB window at 2 MB alignment. A random search is only used if that window runs out.
- **Load guard:** an atomic flag keeps two `loadNro()` calls from running at once.
- **Cached SD handle:** the SD card filesystem is opened once and reused, not reopened on every overlay switch.
- **Small footprint (Switch 1):** one FS session, a minimal directory cache and no CWD support, so it stays out of the way of everything else on the system.

---

## Switch 2 (kaiHEN)

On Switch 2, nx-ovlloader runs as a [kaiHEN](https://github.com/ouncebrew/kaihen) plugin instead of an Atmosphère sysmodule. kaiHEN starts it at boot, and its memory comes from the system pool, as on Switch 1.

- **Load order:** its `toolbox.json` sets a `load_priority` of 30, so kaiHEN starts it before plugins that use the default of 50.
- **Overlays:** only overlays built for Switch 2 are loaded (libultrahand marks them with `ULTR2` at the end of the file). Any other overlay goes back to the overlay menu.
- **Ultrahand Reload:** starts the loader from the homebrew menu, or restarts it if it's running.
- **Heap:** `/config/nx-ovlloader/heap_size.bin` is the loader's whole heap: 32 to 64 MB, 48 MB by default, set with Ultrahand's Overlay Memory slider. It is shared by the loader (2 MB), the overlay file and the 1080p display buffers (about 16.6 MB). The loader resizes it in place between overlays, without a restart. Values below 32 MB (such as Switch 1's 4 to 10 MB) are ignored, and values above 64 MB are capped. A larger heap always leaves the system 16 MB free.
- **Overlay cleanup:** between overlays, the loader releases what the last one left behind. If threads are still running, it has kaiHEN restart it, so the overlay system comes back on its own.
- **Logs:** none in a release build. `make ounce LOGGING=1` writes `/kaihen/ovl-loader.log` (start-up, heap changes and failures), `/kaihen/ovl-cleanup.txt` (what an overlay left behind) and `/kaihen/ovl-reload.log`. `LOGGING=2` also logs every overlay switch.

---

## Installation

### Recommended (Ultrahand full package)

The easiest way is the complete [Ultrahand Overlay](https://github.com/ppkantorski/Ultrahand-Overlay) `sdout.zip` (Switch 2: `sdout-ounce.zip`). Extract it to the root of your SD card. It includes the loader, Ultrahand Reload, `ovlmenu.ovl` and the folders they need.

### Manual Install

1. Download the zip for your console from [Releases](https://github.com/ppkantorski/nx-ovlloader/releases/latest) and extract it to the root of your SD card. It already has the right folder layout.
    - Switch 1: `nx-ovlloader.zip`
    - Switch 2: `nx-ovlloader-ounce.zip`
2. Put the overlay menu at `/switch/.overlays/ovlmenu.ovl`. This is [Ultrahand Overlay](https://github.com/ppkantorski/Ultrahand-Overlay) for your console, or Tesla Menu on Switch 1.
3. Restart the console. On Switch 1, the loader starts with Atmosphère. On Switch 2, start kaiHEN, which starts the loader.

> **Note:** on Switch 1, nx-ovlloader requires [Atmosphère](https://github.com/Atmosphere-NX/Atmosphere) and HOS 16.0.0 or later. Switch 2 requires [kaiHEN](https://github.com/ouncebrew/kaihen) v1.0.0 or later.

---

## File Layout

```
sdmc:/
├── atmosphere/                     ← Switch 1
│   └── contents/
│       ├── 420000000007E51A/       ← nx-ovlloader sysmodule (Title ID)
│       │   ├── exefs.nsp           ← sysmodule binary
│       │   ├── toolbox.json        ← sysmodule info
│       │   └── flags/
│       │       └── boot2.flag      ← starts it at boot
│       └── 420000000007E51B/       ← nx-ovlreloader sysmodule (reloads on demand)
│           └── exefs.nsp
├── kaihen/                         ← Switch 2
│   └── plugins/
│       └── nx-ovlloader/
│           ├── nx-ovlloader.nso    ← kaiHEN plugin
│           └── toolbox.json        ← load priority
├── config/
│   └── nx-ovlloader/
│       ├── heap_size.bin           ← heap size (Switch 1: 4 / 6 / 8 / 10 MB; Switch 2: 32 to 64 MB), written by Ultrahand
│       ├── exit_flag.bin           ← exit request (deleted once read)
│       └── reload_flag.bin         ← restart request (deleted once read)
└── switch/
    └── Ultrahand-Reload/
        └── Ultrahand-Reload.nro    ← restarts nx-ovlloader from the hbmenu
```

---

## Building from Source

One tree builds both consoles: `source/` is the Switch 1 sysmodule, `source/switch2/` the Switch 2 kaiHEN plugin.

### Prerequisites

- [devkitPro](https://devkitpro.org) with `devkitA64` and `libnx` (Switch 1)
- For Switch 2, also libounce and the kaiHEN SDK (`libkaihen_plugin`), as set up by [ounce-devkit](https://github.com/ouncebrew/ounce-devkit)
- The [nx-ovlreloader](https://github.com/ppkantorski/nx-ovlreloader) submodule, for both consoles: `git submodule update --init`

### Build

```sh
export DEVKITPRO=/opt/devkitpro
make            # or make nx: Switch 1
make ounce      # Switch 2
```

- `make` / `make nx` builds the sysmodule (`ovll.nsp`) and nx-ovlreloader, and lays them out in `out/` as they go on the SD card.
- `make ounce` builds `nx-ovlloader.nso` and nx-ovlreloader's Ultrahand Reload, and lays them out in `out/`.
- `make dist` (or `make ounce dist`) zips `out/` as `nx-ovlloader.zip` (or `nx-ovlloader-ounce.zip`), the names the releases use.
- `make clean` cleans both consoles; `make nx clean` / `make ounce clean` just that one.
- Both consoles use `out/`, so build one at a time.

---

## Contributing

Contributions are welcome. Open an [issue](https://github.com/ppkantorski/nx-ovlloader/issues/new) or send a [pull request](https://github.com/ppkantorski/nx-ovlloader/compare).

[![ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/X8X3VR194) [![sponsor](https://github.com/ppkantorski/ppkantorski/raw/refs/heads/main/.pics/sponsor-icon.png)](https://github.com/sponsors/ppkantorski)

---

## License

Copyright © 2017-2018 nx-hbloader Authors

Copyright © 2020-2023 WerWolv

Copyright © 2024-2027 ppkantorski

Licensed under the [ISC License](LICENSE.md).
