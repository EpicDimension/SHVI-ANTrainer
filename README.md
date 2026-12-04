# Advanced Native Trainer (`SHVI-ANTrainer`) — `v0.1.6`

>
> **Companion App:** [Interactive Map Companion App](https://gta.bvidda.net)
>

**Advanced Native Trainer (`SHVI-ANTrainer`)** is a ScriptHook VI fork and extended in-game trainer (`trainer.asi`) + hosted runtime (`shvi_core.dll`) for **GTA VI Story Mode**, built on [`modpapi/scripthook-vi`](https://github.com/modpapi/scripthook-vi) (ABI `1.7`, targeting Xbox Series build `1.0.2.1`, PE timestamp `1794606036`).

>
> [!IMPORTANT]
> **Story Mode / Offline Only · No Game Files Included.**
> This repository contains **only source code and NativeDB metadata**. It contains **no** game executables, archives, assets, shaders, screenshots, decompiled scripts, encryption keys, or anti-cheat/DRM bypasses. An online guard fails closed and permanently disables plugin execution for the session if an online mode or anti-cheat client is detected.
>

---

## What's New in `v0.1.6`

- Aligned `shvi-cli` (`v0.1.6`), SDK defaults, install scripts, and GitHub release metadata with `EpicDimension/SHVI-ANTrainer`.
- Cleaned repository assets (removed preview image binaries under `assets/`) and tracked `README.md` with finalized license, content-policy, and upstream attribution notices.
- Tested alongside `VIctory.NIVIDA` `v0.1.6` hosted runtime loading (`shvi\shvi_core.dll` via `VICTORY_LOAD_DLLS`).

---

## Core Features (Through `v0.1.5` Baseline)

### 1. Hosted Runtime (`src/core/` → `shvi_core.dll`)

- **Hosted Startup (`victory_on_title_mapped`):** Designed to load directly under a compatible VIctory-based host (`shvi\shvi_core.dll` via `VICTORY_LOAD_DLLS` or host auto-load, with `SHVI_DIR` support), without external DLL injectors.
- **Safety & Scheduling:** SEH-safe native-mutex recovery, main-thread script tick pinning (`PostWorldDagSync`), fail-closed online guard (`joaat("Story000")`), SEH-guarded HUD/minimap visibility control (`VI_SET_MINIMAP_VISIBLE`), and ASI plugin hot-reload (`Ctrl+Shift+F11` or `shvi\reload.now`).
- **Generic Loader & Multi-Target SDK:** Includes `dinput8.dll` proxy loader (`src/loader/`), portable engine (`src/engine/`), PS5 runtime/payload (`platforms/ps5/`), simulator (`tools/sim/`), and `shvi` CLI (`tools/shvi-cli/`).

### 2. Advanced Native Trainer (`samples/trainer/` → `trainer.asi`)

- **10 Organized Categories + Confidence Gating:** `Player`, `Weapons`, `Vehicle`, `Spawn`, `Teleport`, `Time`, `Weather`, `World`, `Interiors`, `Misc`, plus `Settings`.
- Every feature is gated at runtime against the active native table (`native_exists`, ABI `1.5`) and NativeDB confidence levels (`N/A`, `LOCKED`, `EXP`, `BLOCKED`).
- **Smoothed Invisible Freecam (`F6` / Controller `R1+L1`):**
- High-precision `steady_clock` delta smoothing (EMA) to stay fluid even at 20–30 FPS, automatic minimap/HUD suppression (restored on exit/detach), relaxed streaming sync, safe landing, crosshair zip, streaming focus & load sphere, live look-speed and FOV sliders, freeze clock, pause world, and freecam spotlight.
- **Custom Model Spawner:**
- Spawn peds, vehicles, and objects by model name or 64-bit key using the modal text-input widget and clipboard paste (`shvi::ui::TextInput` / `TextQueue`), backed by ABI `1.7` pinned async `Task<T>` handles.
- **Interiors & IPLs (`ipls.txt`):**
- 64-bit `MurmurHash3_x64_128` hashing of plain-text IPL and interior type names, `[Sections]` and `Label=0xHASH` parsing in `ipls.txt`, interior pinning/retention, entity sets, room forcing, world states, `R1` aimed entity inspector, and status-pill interior badge.
- **Teleports & Bookmarks (`teleports.ini`, `bookmarks.ini`):**
- Direct coordinate text input and clipboard copy/paste (`x, y, z`), saved `teleports.ini` slots, and **5-column `bookmarks.ini`** (`x, y, z, heading, pitch`) preserving user FOV — directly compatible with exports from the Interactive Map Companion App.
- **PC-Friendly Controls & Persistent Config (`trainer.ini`):**
- **`F4`** opens/closes the trainer menu.
- **Numpad-only PC navigation:** `Numpad 8 / 2 / 4 / 6` navigate and adjust values, **`Numpad 5`** selects/applies (`Int` / `Float` / `Choice` require Select to apply), **`Numpad 0`** goes back — keeping Arrow keys, `Enter`, and `Backspace` free so they never collide with the host's `F1` menu.
- Persistent defaults stored in `shvi\trainer.ini` (with status line enabled by default).

---

## Installation (Under a Compatible VIctory Host)

1. Copy the built `shvi\` folder into your game directory beside the host executable:
   - `shvi\shvi_core.dll`
   - `shvi\plugins\trainer.asi`
   - `shvi\natives\1794606036.json` *(use `nativedb\db\1794606036\native_table_full.json` for full trainer coverage)*
2. Optionally place `bookmarks.ini`, `teleports.ini`, `ipls.txt`, or `trainer.ini` inside `shvi\`.
3. Launch the compatible host (hosts that support auto-loading `shvi\shvi_core.dll` or `VICTORY_LOAD_DLLS` start `shvi_core.dll` automatically; set `VICTORY_LOAD_DLLS=0` to boot without mods).
4. Press **`F4`** to open the trainer menu (`Numpad 8/2/4/6`, `5` select, `0` back) and **`F6`** (or `R1+L1`) to toggle Freecam.


---

## Build & Test (Windows x64)

Requires Visual Studio 2022 or 2026 (MSVC, MASM) and CMake >= 3.24 (`MinHook`, `Dear ImGui`, `Zydis`, and `Zycore` are fetched at configure time, pinned by commit).

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64        
cmake --build build --config Release        
ctest --test-dir build -C Release --output-on-failure        
cmake --install build --config Release --prefix dist
```

Other targets and documentation:

- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) — Core layers (`A`–`G`) and scanner/invoker architecture
- [docs/TRAINER.md](docs/TRAINER.md) — Trainer feature gating, categories, and verification notes
- [docs/NATIVEDB.md](docs/NATIVEDB.md) — NativeDB structure, confidence levels, and build census
- [docs/SDK.md](docs/SDK.md) — C/C++ plugin SDK, `shvi` CLI, simulator, and PS5 builds
- [docs/SCRIPT_MODDING.md](docs/SCRIPT_MODDING.md) — Script runtime model and detour design
- [platforms/ps5/README.md](platforms/ps5/README.md) — PS5 runtime and loader payload

---

## Legal, Content Policy & Licenses

- **No Proprietary Game Content:** This repository contains no game binaries, archives, textures, shaders, scripts, screenshots, decryption keys, or DRM/anti-cheat bypasses.
- **NativeDB Data (`CC BY 4.0`):** Metadata under [`nativedb/db/`](nativedb/db/) is licensed under [Creative Commons Attribution 4.0 International (CC BY 4.0)](nativedb/db/LICENSE). See [`nativedb/README.md`](nativedb/README.md).

> 
> *Attribution & Modification Notice:* Adapted from GTA VI NativeDB in [ScriptHook VI (`modpapi/scripthook-vi`)](https://github.com/modpapi/scripthook-vi), licensed under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).
> **Modifications have been made** in this fork (extended Xbox Series native prologue bindings, math natives, and build `1794606036` coverage updates).
> 

- **Game String Ownership Notice:** Entity, vehicle, ped, weapon, loadout, model key, and script name strings under `nativedb/db/1794606036/names/` (and derived hash tables) originate from the game and **belong exclusively to their respective owners** (Rockstar Games / Take-Two Interactive). The CC BY 4.0 license covers only the database selection, schema, and hash-matching metadata, and grants no rights over third-party trademarks or game IP.
- **Host Integration Patch (`GPL-3.0-or-later`):** [`hosts/victory/load_host_dlls.patch`](hosts/victory/load_host_dlls.patch) patches a GPL-3.0 host and is licensed under **GPL-3.0-or-later**.
- **Core / Trainer Code Notice:** Upstream [`modpapi/scripthook-vi`](https://github.com/modpapi/scripthook-vi) does not provide a root `LICENSE` file for the hook/SDK/trainer code; this fork asserts no additional license over upstream code and preserves all upstream attributions.
- **Trademarks:** Not affiliated with or endorsed by Rockstar Games, Take-Two Interactive, Microsoft, or Sony Interactive Entertainment.

---

## Credits & Upstream Attributions

- **Third-party libraries fetched at build time:** [MinHook](https://github.com/TsudaKageyu/minhook), [Dear ImGui](https://github.com/ocornut/imgui), and [Zydis / Zycore](https://github.com/zyantific/zydis).
- **[`modpapi/scripthook-vi`](https://github.com/modpapi/scripthook-vi)** — Original ScriptHook VI architecture, C/C++ ABI & SDK, NativeDB, trainer framework, simulator, PS5 target, and upstream PRs (`#1`–`#10`).
- **`Kiloutre`** — PR [`#9`](https://github.com/modpapi/scripthook-vi/pull/9) (Xbox math natives & quaternion `w` preservation) and PR [`#10`](https://github.com/modpapi/scripthook-vi/pull/10) (extended-prologue Xbox native bindings).

 
