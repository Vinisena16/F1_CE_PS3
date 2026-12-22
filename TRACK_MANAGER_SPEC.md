# F1CE Content Manager — Track Manager MVP Specification

> **Goal:** Allow custom tracks (`spa_poc`, Suzuka East, Indy Oval, Fuji, etc.) to be imported, enabled, and reverted inside any Season Pack without breaking custom drivers, teams, cars, or other track mods.

---

## 1. Root Cause of the Community Conflict

When a user copies a custom track mod into a Season Pack with custom drivers, **the custom driver names/nationalities still appear correctly in Content Manager, but revert to stock 2006 in-game** (even after clicking *Build*).

### Exact collision in `runtime/mods.cpp` (`add_pack`, lines 105–138)
1. `add_pack()` walks the pack folder with `std::filesystem::recursive_directory_iterator(root)`.
2. Any folder ending in `.wad` is treated as an archive marker; everything before it (`DATABASE/`, `MAPS/`, `TRACKS/`, `CARS/`) is ignored.
3. Entries are stored in a **last-writer-wins** map keyed by `(archive_name, name_hash(inner_path))`:
   ```cpp
   ix.wads[m][h] = it->path();
   ```
4. Both files resolve to the **exact same key** `ix.wads["offline.wad"][name_hash("entities.bin")]`:
   - Content Manager builds: `DATABASE/offline.wad/entities.bin` (custom drivers/teams + stock tracks)
   - Track mod ships: `MAPS/offline.wad/entities.bin` (stock drivers/teams + custom track)
5. On Windows (NTFS), directory traversal is alphabetical (`DATABASE` < `MAPS`), so **`MAPS/offline.wad/entities.bin` silently overwrites `DATABASE/offline.wad/entities.bin`**.
6. For the same reason, placing **two** custom track mods in one pack causes one track's `MAPS/offline.wad/entities.bin` to overwrite the other's.

*(Note: `PATCHES/patches.txt` pit-garage patches are already safe with custom tracks because `runtime/fs.cpp:112` skips `open_patched()` whenever `USRDIR/tracks/...` overrides the file whole.)*

---

## 2. Architecture: Single Source of Truth for `entities.bin`

1. **No track mod inside a managed Season Pack may ship its own `offline.wad/entities.bin` or `update.wad/entities.bin`.**
2. `DATABASE/entities.json` is the **single source of truth** for all 5 sections (`drivers`, `teams`, `cars`, `tracks`, `countries`).
   - `tools/entities.py` (`TRACK_FIELDS`) already maps every track field needed by custom tracks (circuit/GP names, nationality, laps, length, minimap origins/scales `w[22..27]`, `w[29..35]`, reference lap times `w[46..52]`, flying lap offset `w[53]`, lap record `w[67]`).
3. `season_pack.py build` remains the **only** writer of `DATABASE/offline.wad/entities.bin`, automatically combining custom drivers/teams/cars + all active custom tracks.
4. Track assets are isolated per slot under `TRACKS/<slot_folder>/` (e.g., `TRACKS/sanmarino/`):
   - `TRACKS/<slot>/<slot>.wad/...` (`.tbf`, `.sg`, `.pvs`, `.bcam`, `.crowd`, HUD minimap `.gtf`, `TVOverlays/*.gtf`)
   - `TRACKS/<slot>/offline.wad/...` (UI `.gtf` textures and `FakeTimes/*.fkt` — **no `entities.bin`**)
   - `TRACKS/<slot>/USRDIR/tracks/<slot>/...` (loose track overrides, if used by the mod)

### Flow Summary
```
Track Mod (ZIP or folder: native track.json OR legacy MAPS/offline.wad/entities.bin)
        │
        ▼  Import (cm_backend.py / track_merge.py)
  1. Extract track-only diff (native entity_patch, or legacy diff vs stock ROM entities.bin)
  2. Snapshot current stock track row into template.json["tracks"][slot]
  3. Copy track assets to TRACKS/<slot>/ (stripping any offline.wad/update.wad entities.bin)
  4. Merge entity_patch into DATABASE/entities.json["tracks"][slot] ONLY
        │
        ▼  Build (season_pack.py build)
  5. Compile single DATABASE/offline.wad/entities.bin (custom drivers + custom tracks)
```

---

## 3. `track.json` Specification (v1)

Shipped at the root of a native Track Package (`.zip` or folder). For legacy mods without `track.json`, the importer auto-generates this structure on the fly by diffing the mod's `entities.bin` against the stock ROM.

```json
{
  "format_version": 1,
  "id": "spa_francorchamps_2006",
  "name": "Spa-Francorchamps (2006)",
  "version": "0.1",
  "author": "Vini",
  "slot": "Imola",
  "slot_folder": "sanmarino",
  "entity_patch": {
    "nationality": "Belgium",
    "circuit_name": "Circuit de Spa-Francorchamps",
    "short_name": "Spa",
    "city": "Spa-Francorchamps",
    "official_gp_name": "FORMULA 1™ Belgian Grand Prix 2006",
    "gp_name": "Belgian Grand Prix",
    "first_gp_year": 1950,
    "length_km": 6.97599983215332,
    "laps": 44,
    "map512_sector1_x": -41.39259719848633,
    "map512_sector2_x": 275.6444396972656,
    "map512_sector3_x": 11.911110877990723,
    "map512_sector1_y": 94.14286041259766,
    "map512_sector2_y": 84.71428680419922,
    "map512_sector3_y": 253.14285278320312,
    "map512_origin_x": 380.0,
    "map512_origin_y": 200.60000610351562,
    "map_hud_origin_x": 204.0,
    "map512_scale_x": 0.2574999928474426,
    "map512_scale_y": 0.25600001215934753,
    "reference_lap_times_s": [106.0, 107.2, 109.5, 113.0, 115.0, 118.0, 121.0],
    "flying_lap_start_offset": 0.05999999865889549,
    "track_length_m": 6976.0,
    "lap_record_s": 105.10800170898438
  },
  "raw_words": {}
}
```

### Field Rules
- `slot`: Exact `id` of the replaced track in `entities.bin` (`"Imola"`, `"Suzuka"`, `"Indianapolis"`, etc.).
- `slot_folder`: Lowercase track folder/WAD stem (`"sanmarino"`, `"suzuka"`, `"indianapolis"`, etc.).
- `entity_patch`: Partial dict of `TRACK_FIELDS` keys from `tools/entities.py`. Only changed fields are included; omitted fields stay untouched.
  - **Float32 precision note:** Float values are stored as exact IEEE-754 float32 decoded to Python `float` (not rounded to 6 decimals), ensuring **bit-exact** round-trip for minimap coordinates (`w[22..27]`, `w[29..35]`). In `entities.py`, `apply()` should compare `nw != r.words[i + j]` (or keep the 6-decimal tolerance only for stock-exported values) so bit-exact minimap floats are never dropped.
- `raw_words` *(optional)*: `{"<word_index>": "0xXXXXXXXX"}` escape hatch if a future track mod alters an unmapped word index outside `TRACK_FIELDS`.

### Tracking State in `template.json`
```json
"tracks": {
  "Imola": {
    "id": "spa_francorchamps_2006",
    "name": "Spa-Francorchamps (2006)",
    "version": "0.1",
    "slot_folder": "sanmarino",
    "files": ["TRACKS/sanmarino/..."],
    "stock_entity": { "...original Imola row from stock entities.bin..." }
  }
}
```
Reverting a slot deletes `TRACKS/<slot_folder>/`, restores `stock_entity` into `DATABASE/entities.json`, removes the `template.json["tracks"][slot]` entry, and rebuilds `DATABASE/offline.wad/entities.bin`.

---

## 4. MVP Integration Checklist

1. **Content Manager UI (`launcher/cm/`):** Add `TRACKS` tab listing the 19 track slots (`Stock` / `Custom`), with **Import Track (ZIP / Folder)**, **Revert to Stock**, and basic metadata editing.
2. **Backend (`tools/cm_backend.py` + `tools/track_merge.py`):** Implement `track_import` (native + legacy auto-diff) and `track_revert`.
3. **Builder (`tools/season_pack.py`):** In `cmd_build()`, warn (or offer one-click migration) if a stray `entities.bin` exists outside `DATABASE/` (e.g. `MAPS/offline.wad/entities.bin`).
4. **Runtime (`runtime/mods.cpp`):** Add `LOG_W` when `ix.wads[m]` overwrites an existing hash `h` inside the same pack so archive collisions are never silent again.

---

## 5. Validation & Edge Cases (Prototype Verified)

- **Multi-track + custom drivers (`2006_EndOfSeason_PTBR` + `spa_poc` + `indy_oval_poc`):** Both `Imola` and `Indy` track records merged **bit-exact** (including all float32 minimap words `w[22..27]`, `w[29..35]` across JSON round-trip) with **100% byte-for-byte preservation** of `drivers`, `teams`, `cars`, `countries`, and the other 17 tracks.
- **Asset-only / shared packs with no prior `DATABASE/` (verified on `2006 Tobacco` + `spa_poc` + `indy_oval_poc`):** When a pack has no `DATABASE/entities.json` or `offline.wad/entities.bin`, the importer falls back to the stock ROM's `entities.bin` as base. Verified **34/34 original files preserved (SHA-256)**, **0 WAD archive/hash collisions**, and clean removal of the generated `DATABASE/` folder on full **Revert to Stock**.

