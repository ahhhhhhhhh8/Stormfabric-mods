# stormfabric-mods

[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)
[![Platform: Windows x64](https://img.shields.io/badge/Platform-Windows%20x64-blue.svg)](https://github.com/ahhhhhhhhh8/stormfabric-mods)

A collection of **20 native C++ QoL mods** for **Stormworks: Build and Rescue** built for [StormFabric-redux](https://github.com/ahhhhhhhhh8/StormFabric-redux), some ported from [swqolsuite](https://github.com/HvTcCore/swQolSuite) with native **Mod Settings** controls and no Dear ImGui dependency.

Each mod compiles to its own standalone folder (`mod.json` + `sf_<id>.dll`, prefixed to avoid Windows System32 DLL name collisions) and resolves game sites at runtime via signatures instead of hardcoded addresses.

## Included Mods (20)

| Mod ID | Category |
| --- | --- |
| `creature_zone_bypass` | Gameplay / World |
| `debug_physics_cycle` | Debug / Physics |
| `dev_mode` | Debug |
| `editor_camera_speed` | Vehicle Editor |
| `editor_placement` | Vehicle Editor |
| `editor_show_hidden` | Vehicle Editor |
| `fast_loading_animations` | Performance / UI |
| `freecam` | Camera |
| `fullscreen` | Display |
| `logic_tick` | Simulation |
| `map_lag` | Performance |
| `microcontroller_size` | Editor |
| `multithreaded_loading` | Performance |
| `pause_simulation` | Simulation |
| `physics_tick` | Simulation (1–255% speed, 1–255 Hz) |
| `property_editor` | Vehicle Editor (native `SwImageApi` panel) |
| `slider_multiplier` | Vehicle Editor |
| `transform_edit` | Vehicle Editor |
| `tsunami_magnitude` | Weather |
| `weather_events` | Weather |

## Building

### Prerequisites
- Windows x64
- MSVC (Visual Studio 2022 or Build Tools with C++ workload)
- A sibling checkout of [`StormFabric-redux`](https://github.com/ahhhhhhhhh8/StormFabric-redux) at `..\StormFabric` (for `include\sw_mod_sdk.h`)

### Build
```bat
build.bat
```

Compiled mods are written to `build\<mod_id>\` with `mod.json` and `sf_<mod_id>.dll`.

## Installing

1. Close Stormworks.
2. Copy the mod folders you want from `build\` into `<Stormworks>\mods\`.
3. Launch the game via `Launcher.exe` (with StormFabric-redux installed).
4. Enable/disable mods from **Mods** and configure them from **Mod Settings**.

## Disclaimer & License

- **Disclaimer**: Not affiliated with, endorsed by, or sponsored by Geometa. "Stormworks: Build and Rescue" is a trademark of Geometa.
- **License**: Released under the **[GNU General Public License v3.0](LICENSE)** (GPLv3).
- **Upstream Attribution**: Some of these tweaks are ported from [swqolsuite](https://github.com/HvTcCore/swQolSuite), Copyright (c) 2024 David Mahany and swqolsuite maintainers, dual-licensed under MIT and Apache-2.0. The original notices are preserved in [`LICENSE-UPSTREAM-MIT`](LICENSE-UPSTREAM-MIT) and [`LICENSE-UPSTREAM-APACHE`](LICENSE-UPSTREAM-APACHE).
