# stormfabric-mods

[![Platform: Windows x64](https://img.shields.io/badge/Platform-Windows%20x64-blue.svg)](https://github.com/ahhhhhhhhh8/stormfabric-mods)

A collection of **25 native C++ QoL mods** for **Stormworks: Build and Rescue** built for [StormFabric-redux](https://github.com/ahhhhhhhhh8/StormFabric-redux), with native **Mod Settings** controls and no Dear ImGui dependency. Some are ports of tweaks from [swQolSuite](https://github.com/HvTcCore/swQolSuite) and its fork [sw-qol-suite](https://github.com/CircuitButKerbin/sw-qol-suite); the rest were written for this repo.

Each mod compiles to its own standalone folder (`mod.json`, `sf_<id>.dll`, prefixed to avoid Windows System32 DLL name collisions, plus its license files) and resolves game sites at runtime via signatures instead of hardcoded addresses.

Installing from the game: **Mods > Download mods** uses the published `index.json` in this repo. See [`MOD_PUBLISHING.md`](MOD_PUBLISHING.md) for how releases are published.

## Included Mods (25)

### Written by ahhhhhhhhh8 — GPL-3.0-only

| Mod ID | Category |
| --- | --- |
| `creature_zone_bypass` | Gameplay / World |
| `debug_physics_cycle` | Debug / Physics |
| `freecam` | Camera |
| `logic_tick` | Simulation |
| `no_overlays` | Visuals |
| `pause_simulation` | Simulation |
| `physics_tick` | Simulation (1–255% speed, 1–255 Hz) |
| `slider_multiplier` | Vehicle Editor |
| `tsunami_magnitude` | Weather |
| `weather_events` | Weather (requires `pause_simulation`) |

### Ported from [HvTcCore/swQolSuite](https://github.com/HvTcCore/swQolSuite) — Apache-2.0 OR MIT

| Mod ID | Category |
| --- | --- |
| `dev_mode` | Debug |
| `editor_camera_speed` | Vehicle Editor |
| `editor_placement` | Vehicle Editor |
| `editor_show_hidden` | Vehicle Editor |
| `fast_loading_animations` | Performance / UI |
| `fullscreen` | Display |
| `map_lag` | Performance |
| `microcontroller_size` | Editor |
| `multithreaded_loading` | Performance |
| `property_editor` | Vehicle Editor (native `SwImageApi` panel) |
| `transform_edit` | Vehicle Editor (requires `editor_hooks`) |

### Ported from [CircuitButKerbin/sw-qol-suite](https://github.com/CircuitButKerbin/sw-qol-suite) — Apache-2.0 OR MIT

| Mod ID | Category |
| --- | --- |
| `editor_hooks` | Shared service (dependency of `editor_paint`, `transform_edit`, `vehicle_file`) |
| `editor_paint` | Vehicle Editor (requires `editor_hooks`) |
| `mirror_fix` | Vehicle Editor |
| `vehicle_file` | Vehicle Editor (requires `editor_hooks`) |

Dependencies are declared in each mod's `mod.json` under `dependencies`; the downloader pulls them in automatically.

## Building

### Prerequisites
- Windows x64
- MSVC (Visual Studio 2022 or Build Tools with C++ workload)
- A sibling checkout of StormFabric at `..\StormFabric` (for `include\sw_mod_sdk.h`)

### Build
```bat
build.bat
```

Compiled mods are written to `build\<mod_id>\` with `mod.json`, `sf_<mod_id>.dll` and the license files for that mod.

## Installing manually

1. Close Stormworks.
2. Copy the mod folders you want from `build\` into `<Stormworks>\mods\`.
3. Launch the game via `Launcher.exe` (with StormFabric installed).
4. Enable/disable mods from **Mods** and configure them from **Mod Settings**.

## Disclaimer & License

- **Disclaimer**: Not affiliated with, endorsed by, or sponsored by Geometa. "Stormworks: Build and Rescue" is a trademark of Geometa.
- **Mods written by ahhhhhhhhh8** (`creature_zone_bypass`, `debug_physics_cycle`, `freecam`, `logic_tick`, `no_overlays`, `pause_simulation`, `physics_tick`, `slider_multiplier`, `tsunami_magnitude`, `weather_events`): **[GNU General Public License v3.0 only](LICENSE)** (GPL-3.0-only). Each source file carries an `SPDX-License-Identifier: GPL-3.0-only` header, and each built mod folder ships a copy of `LICENSE`.
- **Ported mods** (`dev_mode`, `editor_camera_speed`, `editor_placement`, `editor_show_hidden`, `fast_loading_animations`, `fullscreen`, `map_lag`, `microcontroller_size`, `multithreaded_loading`, `property_editor`, `transform_edit` from HvTcCore/swQolSuite; `editor_hooks`, `editor_paint`, `mirror_fix`, `vehicle_file` from CircuitButKerbin/sw-qol-suite): **Apache-2.0 OR MIT**, the same dual license as the upstream projects, Copyright (c) 2024 David Mahany and their contributors. Each source file carries an `SPDX-License-Identifier: Apache-2.0 OR MIT` header. The original license texts are preserved verbatim in [`LICENSE-UPSTREAM-APACHE`](LICENSE-UPSTREAM-APACHE) and [`LICENSE-UPSTREAM-MIT`](LICENSE-UPSTREAM-MIT), the attribution summary is in [`NOTICE-UPSTREAM.txt`](NOTICE-UPSTREAM.txt), and each built mod folder ships copies as `LICENSE-APACHE`, `LICENSE-MIT` and `NOTICE.txt`.
- **Shared headers** in `common/`: compiled into the DLLs, not separate dependencies. `swqol_common.h`, `swqol_panel.h` and `swqol_editor_hooks.h` are dual-licensed Apache-2.0 OR MIT so they can be used by both groups of mods; `swqol_ui_queue_service.h` (used only by the GPL mods) is GPL-3.0-only.
