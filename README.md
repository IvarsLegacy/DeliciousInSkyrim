# Delicious in Skyrim

Source code of **Delicious in Skyrim** – an inn, garden, forest and kitchen mod for Skyrim Special Edition / Anniversary Edition.

Copyright (C) 2026 LencevioX. Released under the **GNU General Public License v3** (see `LICENSE`).
The mod itself (plugin, models, textures, sounds) is published on Nexus Mods; third-party assets in that download keep their own terms.

## Contents
- `src/` – SKSE plugin **DeliciousCore.dll** (C++, CommonLibSSE-NG, built with xmake for SE 1.5.97 and AE 1.6.x)
- `papyrus/` – Papyrus sources of the plugin's scripts
- `config/` – default `DeliciousCore.json`
- `RandomSpawnFramework/` – the included spawn framework (DLL source + Papyrus)
- `views/` – HTML/CSS/JS sources of the in-game menus (cooking, garden, ledger, skills, story, HUD). In the mod each view is shipped as one `index.html` with its CSS and JS inlined; icons and pictures are in the Nexus download (`PrismaUI/views/DeliciousInSkyrim/<view>/icons/...`).

## Build
```
xmake f -m release --skyrim_se=y --skyrim_ae=y --skyrim_vr=n
xmake build
```
Needs CommonLibSSE-NG (MIT) via xmake packages.

### Skyrim 1.7 (beta)
The same sources build against alandtse's CommonLibSSE-NG 22.x (knows 1.7 and the format-5 Address Library): `tools/build17.ps1` copies `build17cfg/xmake.lua` into `build17/` and builds there (define `DIS_BUILD17` switches the few API differences in `src/pch.h`). Set `COMMONLIB17_PATH` to your CommonLibSSE-NG checkout.
 `src/MagelightUI_API.h` is MIT licensed (see `src/MagelightUI_API.LICENSE.txt`).
