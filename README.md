# Delicious in Skyrim

Source code of **Delicious in Skyrim** – an inn, garden, forest and kitchen mod for Skyrim Special Edition / Anniversary Edition.

Copyright (C) 2026 LencevioX. Released under the **GNU General Public License v3** (see `LICENSE`).
The mod itself (plugin, models, textures, sounds) is published on Nexus Mods; third-party assets in that download keep their own terms.

## Contents
- `src/` – SKSE plugin **DeliciousCore.dll** (C++, CommonLibSSE-NG, built with xmake for SE 1.5.97 and AE 1.6.x)
- `papyrus/` – Papyrus sources of the plugin's scripts
- `config/` – default `DeliciousCore.json`
- `RandomSpawnFramework/` – the included spawn framework (DLL source + Papyrus)

## Build
```
xmake f -m release --skyrim_se=y --skyrim_ae=y --skyrim_vr=n
xmake build
```
Needs CommonLibSSE-NG (MIT) via xmake packages. `src/MagelightUI_API.h` is MIT licensed (see `src/MagelightUI_API.LICENSE.txt`).
