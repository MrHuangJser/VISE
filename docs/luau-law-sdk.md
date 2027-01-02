# VISE Luau Law, Ped Evidence & Raycast SDK (`1.0.2.1`)

First-class Luau runtime modules built over verified GTA VI Xbox Series `1.0.2.1` ABIs and VISE core built-in natives (`VISE::_LAW_*`, `VISE::_POOL_*`, `VISE::_GET_OUTFIT_COLLECTION_ITEM`, `VISE::_GET/SET_VEHICLE_PLATE_TEXT`).

See [law-peds-world-1.0.2.1.md](re-deep/law-peds-world-1.0.2.1.md) for the underlying binary disassembly proof and struct offsets.

---

## Verified 1.0.2.1 ABI Traps Handled Automatically

- **16-byte Ped `scrGuid` handles:** `PLAYER::SET_PLAYER_WANTED_LEVEL`, `GET_PLAYER_WANTED_LEVEL`, `CLEAR_PLAYER_WANTED_LEVEL`, `SET_POLICE_IGNORE_PLAYER`, `SET_EVERYONE_IGNORE_PLAYER`, and `LAW::*` ped queries accept a 16-byte `Ped` handle (defaulting to the local player ped when `ped` is `nil` or omitted).
- **6-star cap (`0..6`):** `stars`, `set_stars`, `max_stars`, and `set_max_stars` clamp strictly to `[0, 6]`.
- **Recognition skipped-cell trap (`+0x20`):** `LAW::_GET_RECOGNITION_STATE_FOR_PED_APPEARANCE`, `_IDENTITY`, and `_VEHICLE` skip argument cell `+0x20`. `vise.law.recognition()` packs all 7 cells with `+0x20 = 0` and decodes `3` as recognized (`1` as unrecognized).
- **Incident IDs vs player index:** `vise.law.set_dispatch_cops(id, enabled)` passes an `incidentId` to `PLAYER::SET_DISPATCH_COPS_FOR_PLAYER` (`0x7042B9CCAD69C9EC`). `vise.law.incident()` uses `LAW::_GET_WANTED_INCIDENT_RADIUS(id)` for `response_radius` (not `_GET_WANTED_INCIDENT_RESPONSE_RADIUS`, which expects a wanted level `1..6`).
- **48-byte AVX2-aligned incident location descriptor:** `vise.law.insert_location(id, x, y, z)` passes a zero-initialized `alignas(16)` 48-byte descriptor (`vmovaps [rsi]` + `vmovups ymm0/ymm1`), preventing access violations and stack over-reads.
- **Per-ped difficulty:** `vise.law.set_difficulty()` wraps `LAW::_SET_WANTED_LEVEL_DIFFICULTY_FOR_PED` (`[0.0, 1.0]`), never `PLAYER::SET_WANTED_LEVEL_DIFFICULTY`.
- **Trespassing area mask:** `vise.law.is_trespassing(ped?, area_mask?)` defaults `area_mask` to `7` (all 3 area flags, since passing `0` always returns `false`).
- **Dead stub omitted:** `LAW::_BLOCK_LAW_RESPONSE_FOR_ENTITY` (`0x21066F23131802B8`) is an inline no-op stub and is intentionally not wrapped.
- **16-byte SIMD alignment:** `vise.raycast.ground_z`, `vise.raycast.probe`, and `vise.raycast.from_camera` use `alignas(16)` vector output buffers for `vmovaps` safety and never expose raw out-pointers to Luau.

---

## `vise.law`

### Wanted & Difficulty
| Function | Signature | Notes |
| :--- | :--- | :--- |
| `vise.law.stars` | `(ped?) -> number` | `0..6`; falls back to `VISE::_LAW_GET_PED_STATE`. |
| `vise.law.set_stars` | `(ped?, level) -> boolean` | Immediate; clamps `0..6`. Also accepts `set_stars(level)`. |
| `vise.law.max_stars` | `() -> number` | Global cap (`0..6`). |
| `vise.law.set_max_stars` | `(n) -> boolean` | Clamps `0..6`. |
| `vise.law.score` | `(ped?) -> number` | Raw `CPedECS_C4A + 0x5F28` score. |
| `vise.law.clear` | `(ped?) -> boolean` | Clears wanted level and all 3 incident slots. |
| `vise.law.set_difficulty` | `(ped?, f32) -> boolean` | Strict `[0.0, 1.0]` range. |

### Incidents, Recognition & Heat
| Function | Signature | Notes |
| :--- | :--- | :--- |
| `vise.law.incident` | `(ped?, slot?, include_inactive?) -> table` | Returns `{ id, active, evasion_state, spotted, lost_track, time_since_last_seen, pursuers, last_saw_ped, search_radius, response_radius }`. |
| `vise.law.recognition` | `(ped?, jurisdiction?) -> table` | Returns `{ appearance, identity, vehicle, appearance_recognized, identity_recognized, vehicle_recognized }`. `jurisdiction` accepts a u32 hash or JOAAT32 string (`0` = ped's current jurisdiction). |
| `vise.law.configure_clothing_heat` | `(slot, id, enabled) -> boolean` | Wraps `LAW::_CONFIGURE_CLOTHING_HEAT`. |
| `vise.law.apply_appearance_heat` | `(slot, id, enabled) -> boolean` | Wraps `LAW::_APPLY_APPEARANCE_HEAT`. |

### Crime Cleanup, Suppression & Ignore Flags
| Function | Signature | Notes |
| :--- | :--- | :--- |
| `vise.law.absolve_crimes` | `(ped?, faction?, other?) -> boolean` | 5-cell ABI (`other` defaults to null 16B handle). |
| `vise.law.absolve_recognition` | `(ped?, faction?, other?) -> boolean` | 5-cell ABI (`other` defaults to null 16B handle). |
| `vise.law.clear_crime_record` | `(ped?, flag?) -> boolean` | Wraps `LAW::_CLEAR_CRIME_RECORD_FOR_PED`. |
| `vise.law.discard_crimes` | `(ped?) -> boolean` | Wraps `LAW::_DISCARD_CRIMES_OF_PED`. |
| `vise.law.end_response` | `(ped?) -> boolean` | Ends active law response controller on `CPedECS_C4A`. |
| `vise.law.suppress_crime_this_frame` | `(ped?, max_sev?, crime_hash?, min_sev?, flags?) -> boolean` | `0 <= min_sev <= max_sev < 9` (`max_sev` defaults to `8`). |
| `vise.law.set_ignore` | `(ped?, opts) -> boolean` | Keys: `police`, `everyone`, `law`, `all_law`, `all_police`, `force_law`, `ambient`, `witnesses`, `witness_reports`, `detection`, `reactions`, `ped_crimes`, `arrest` (`true` disables law arrest). |

### Incident Controls & World Queries
| Function | Signature | Notes |
| :--- | :--- | :--- |
| `vise.law.set_escape_time` | `(id, sec, include_inactive?) -> boolean` | Converts seconds to integer milliseconds for `CIncident+0xB1C4`. |
| `vise.law.reset_escape_time` | `(id, include_inactive?) -> boolean` | Resets incident escape timer to tuning default. |
| `vise.law.set_last_seen` | `(id, x, y, z) -> boolean` | Sets last-seen world coordinates on incident `id`. |
| `vise.law.set_area_radius` | `(id, radius, include_inactive?) -> boolean` | Sets search/wanted area radius (`>= 0`). |
| `vise.law.set_dispatch_delay` | `(id, sec) -> boolean` | Sets dispatch delay seconds (`>= 0`). |
| `vise.law.set_active_pursuit` | `(id, bool) -> boolean` | Toggles active pursuit flag on incident `id`. |
| `vise.law.set_chase_enabled` | `(id, bool) -> boolean` | Toggles `CIncident+0x2C24` chase flag. |
| `vise.law.set_search_enabled` | `(id, bool) -> boolean` | Toggles dispatch search phase. |
| `vise.law.set_dispatch_cops` | `(id, bool) -> boolean` | Wraps `PLAYER::SET_DISPATCH_COPS_FOR_PLAYER(incidentId, bool)`. |
| `vise.law.insert_location` | `(id, x, y, z) -> number` | Returns `u32` location ID (`0` on failure). |
| `vise.law.remove_location` | `(id, location_id?) -> boolean` | Removes location `location_id` (default `0`) from incident `id`. |
| `vise.law.escalate` | `(id, include_inactive?) -> boolean` | Escalates incident response level. |
| `vise.law.jurisdiction` | `(ped?) -> number` | Returns `u32` jurisdiction hash. |
| `vise.law.is_in_crime_area` | `(ped?, faction_type?) -> boolean` | Checks active crime area by faction type hash/id. |
| `vise.law.is_trespassing` | `(ped?, area_mask?) -> boolean` | Default `area_mask = 7`. |
| `vise.law.witnesses_active` | `(ped?) -> boolean` | True when witnesses are actively reporting/tracking `ped`. |
| `vise.law.threat_state` | `(ped?) -> number` | Reads `CPedECS_C4A+0xCC80` threat state. |
| `vise.law.flags` | `(ped?) -> number?` | Reads raw `CPedECS_C4A+0x10` bitmask via `VISE::_LAW_GET_PED_FLAGS`. |
| `vise.law.get_cops_in_radius` | `(x, y, z, radius, max?) -> { handle }` | Walks `VISE::_POOL_SNAPSHOT(0)` + `PED::_IS_PED_A_COP`, sorted closest-first (`max` default `32`, cap `128`). |

### `vise.law.DISPATCH_TYPE`
Read-only enum table matching `DispatchType` (`0xC1FB74DB`):
`INVALID=0`, `POLICE_AUTOMOBILE=1`, `POLICE_HELICOPTER=2`, `FIRE=3`, `SWAT_AUTOMOBILE=4`, `AMBULANCE=5`, `POLICE_RIDERS=6`, `POLICE_ROADBLOCK=7`, `SWAT_HELICOPTER=8`, `POLICE_BOAT=9`, `ON_FOOT=10`, `POLICE_DOGS=11`, `POLICE_PLANE=13`.

---

## `vise.ped` (Blood, Evidence, Perception & Outfit Fingerprint)

| Function | Signature | Notes |
| :--- | :--- | :--- |
| `vise.ped.is_bloody` | `(ped?) -> boolean` | `PED::_IS_BLOODY`. |
| `vise.ped.is_dirty` | `(ped?) -> boolean` | `PED::_IS_DIRTY`. |
| `vise.ped.fade_damage_zone` | `(ped?, zone, rate) -> boolean` | `PED::_FADE_PED_DAMAGE_BY_ZONE`. |
| `vise.ped.clear_blood` | `(ped?) -> boolean` | `PED::CLEAR_PED_BLOOD_DAMAGE`. |
| `vise.ped.clear_blood_zone` | `(ped?, zone) -> boolean` | `PED::CLEAR_PED_BLOOD_DAMAGE_BY_ZONE`. |
| `vise.ped.apply_blood_zone` | `(ped?, amount, p2?, p3?, max_cap?) -> boolean` | `PED::APPLY_PED_BLOOD_DAMAGE_BY_ZONE` (defaults `p2=0, p3=0, max_cap=2.0`). |
| `vise.ped.dirt_level` | `(ped?) -> number` | `PED::_GET_PED_DIRT_LEVEL`. |
| `vise.ped.set_dirt_level` | `(ped?, level) -> boolean` | Clamped `[0.0, 1.0]`. |
| `vise.ped.wetness_level` | `(ped?) -> number` | `PED::_GET_PED_WETNESS_LEVEL`. |
| `vise.ped.set_wetness_level` | `(ped?, level) -> boolean` | Clamped `[0.0, 1.0]`. |
| `vise.ped.seeing_range` | `(ped?) -> number` | `PED::_GET_PED_SEEING_RANGE`. |
| `vise.ped.is_cop` | `(ped?) -> boolean` | `PED::_IS_PED_A_COP`. |
| `vise.ped.outfit_fingerprint` | `(ped?) -> string?` | Order-independent `"0x%016llX"` digest of equipped outfit + worn collection item/variant pairs (automatically releases temporary outfit collection). |

---

## `vise.raycast`

| Function | Signature | Notes |
| :--- | :--- | :--- |
| `vise.raycast.has_los` | `(ent_a, ent_b, flag_a?, flag_b?) -> boolean` | 6-cell `ENTITY::HAS_ENTITY_CLEAR_LOS_TO_ENTITY`. |
| `vise.raycast.has_los_to_coord` | `(ent, x, y, z, flag_a?, flag_b?) -> boolean` | 6-cell `ENTITY::HAS_ENTITY_CLEAR_LOS_TO_COORD`. |
| `vise.raycast.ground_z` | `(x, y, z) -> (found, z, nx, ny, nz)` | Lock-free 16-byte aligned `MISC::GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD`. |
| `vise.raycast.probe` | `(x1, y1, z1, x2, y2, z2, flags?, ignore_entity?, options?) -> ViseRaycastHit` | Synchronous LOS shapetest returning `{ hit, coords, normal, entity, material }`. |
| `vise.raycast.from_camera` | `(max_dist?, flags?, ignore_entity?, options?) -> ViseRaycastHit` | Casts forward from `CAMERA::GET_GAMEPLAY_CAM_COORD/ROT(2)` (radians; ignores local player ped by default). |

---

## `vise.vehicle` Plate Helpers

- `vise.vehicle.get_plate(veh) -> string?`: Reads the live 1..8 character ASCII plate text via `VISE::_GET_VEHICLE_PLATE_TEXT`.
- `vise.vehicle.set_plate(veh, text) -> boolean`: Validates 1..8 printable ASCII chars and updates both the live plate shader and cached `CVehicleModComponent` via `VISE::_SET_VEHICLE_PLATE_TEXT`.

---

## Cross-Mod Events (`vise.events`)

Polling only activates while at least one script subscribes to the event (zero per-tick overhead otherwise):

- **`"vise.law.wanted_changed"`** — emitted when the local player ped's star level (`0..6`) transitions:
  ```luau
  vise.events.on("vise.law.wanted_changed", function(ev)
      vise.log(string.format("Wanted %d -> %d (score=%d, incident=%d)",
          ev.from, ev.to, ev.score, ev.incident_id))
  end)
  ```
- **`"vise.law.bloody_changed"`** — emitted when the local player ped's bloody evidence state transitions:
  ```luau
  vise.events.on("vise.law.bloody_changed", function(ev)
      vise.log("Bloody state changed: " .. tostring(ev.bloody))
  end)
  ```
