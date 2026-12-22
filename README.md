# Simple Footprints

An SKSE plugin for Skyrim Special Edition / Anniversary Edition that leaves footprints on soft ground (snow, mud,
dirt, sand, gravel, grass, ash) and kicks up small puffs of snow and ash, for the player, nearby NPCs and animals.

Lightweight by design: no ESP, no scripts, no save data of its own. Everything is created in memory at startup and
played through the game's own impact and decal system, so the engine decides the ground material and handles
lighting, fading and the decal budget like it does for any other decal.

## Features

- **Footprints** for boots or bare feet (by what's worn), with a look tuned per surface. Stone, wood, metal, ice,
  carpet and water never take prints, and neither do objects such as bridges, rocks and trees.
- **Puffs** on snow and ash that follow how fast you move (walk, run, sprint), plus an optional landing puff after a
  jump. Lit like the game's own weather effects, so they darken at night. None while sneaking.
- **NPCs and creatures** within about 30 m: people, draugr, Falmer, rieklings, horses, deer, elk, cows, goats,
  bristlebacks, wolves, dogs, foxes, bears, sabre cats, skeevers, trolls and hagravens, each with a fitting print.
  Creatures are recognised by skeleton, so modded races that reuse a vanilla skeleton are covered too.
- **Settings** in an INI and, if SKSE Menu Framework is installed, an in-game page.

## Requirements

- [SKSE](https://skse.silverlock.org/) for your game version
- [Address Library for SKSE Plugins](https://www.nexusmods.com/skyrimspecialedition/mods/32444)
- Optional: SKSE Menu Framework, for the in-game settings page

## Settings

`Data/SKSE/Plugins/SimpleFootprints.ini` (the in-game page writes the same file):

| Key | Default | Meaning |
|---|---|---|
| `bEnabled` | 1 | Master switch |
| `fSize` | 24 | Footprint length in game units (creature prints scale with it) |
| `fMinSpacing` | 30 | Minimum distance between two of your prints of the same foot |
| `fMinStepInterval` | 0.12 | Minimum seconds between two of your prints of the same foot |
| `bVerboseLog` | 0 | Log every step to `SimpleFootprints.log` (troubleshooting) |
| `bSnow` … `bAsh` | 1 | Which soft surfaces take footprints |
| `bPuffSnow`, `bPuffAsh` | 1 | Puffs on snow / ash |
| `bLandingPuff` | 1 | Bigger puff when landing from a jump |
| `bNPCFootprints` | 1 | Footprints and puffs for nearby NPCs and creatures |

## Compatibility and uninstalling

- Works with any landscape textures and with skeleton replacers that keep the vanilla bone names.
- Prints share the game's decal limit (`uMaxDecals` in `Skyrim.ini`); raise it if your own prints fade too soon in busy places.
- Safe to remove at any time: it adds nothing to saves itself. Prints the engine kept in a save simply stop showing.

## Building

Requirements: Visual Studio 2022 or later with the C++ workload (includes CMake, Ninja and vcpkg).

```powershell
git clone --recurse-submodules <this repo>
.\build.ps1          # builds the DLL and packages dist\SimpleFootprints-<version>.zip, ready for a mod manager
```

Everything the build downloads (vcpkg packages and caches) stays inside the repository folder. All shipped assets
are in `data/`, so Python is only needed to change them:

```powershell
python -m venv .venv
.venv\Scripts\pip install -r tools\requirements.txt
.venv\Scripts\python tools\make_footprints.py        # after editing textures_src\footprint_*_depth.png
.venv\Scripts\python tools\make_creature_prints.py   # after editing textures_src\creature_*_depth.png
.venv\Scripts\python tools\make_puff.py "C:\...\Skyrim Special Edition\Data"   # after changing the puff settings in it
```

`make_puff.py` rebuilds the puff meshes from the vanilla `ImpactArrowWood.nif`, read from your game's archives.

### Layout

| Path | Contents |
|---|---|
| `src/` | The plugin (CommonLibSSE-NG). `Footprints` places prints, `Particles` plays puffs, `Creatures` holds the per-skeleton profiles, `Settings` / `UI` the INI and menu page |
| `data/` | Files shipped in the mod: textures, puff meshes, default INI |
| `textures_src/` | Depth maps the textures are made from (white = pressed deepest, heel at the top) |
| `tools/make_footprints.py`, `tools/make_creature_prints.py` | Depth maps → diffuse and normal DDS (BC3), plus preview sheets |
| `tools/make_puff.py` | Builds the puff meshes and `src/PuffData.h` from the vanilla mesh (uses `bsa_extract.py`, `nif_info.py`) |
| `extern/` | CommonLibSSE-NG (submodule) and the SKSE Menu Framework header |

## License

MIT, see [LICENSE](LICENSE). The puff meshes are edited copies of a vanilla Skyrim mesh (Bethesda's asset, used as
usual for Skyrim mods). CommonLibSSE-NG and the SKSE Menu Framework header keep their own licenses.
