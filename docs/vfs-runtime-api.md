# VISE Runtime VFS Event Bus & Tuning Presets API

`vise-vfs.asi` exposes live override, streaming, declarative XML patch (`.vpatch.json`), conflict, and tuning preset (`preset.json`) control over the VISE ABI 1.3 host event bus. Both `vise-console.asi` and Luau scripts (`require("vfs_presets")`) use this single bridge so the in-game console, Pause/Extensions menu, and Luau mods stay synchronized.

## Host Event Bus Contract (`vise.vfs.*`)

### Inbound Events (handled by `vise-vfs.asi`)

| Event | Payload (UTF-8 JSON) | Behavior |
| :--- | :--- | :--- |
| `vise.vfs.query` | Optional object: `{"view":"status"\|"presets", "reply_console":bool, "request_id":"..."}` (empty payload defaults to `"status"`) | Emits `vise.vfs.state` with live Layer 1/2 stats, XML patch/conflict telemetry, and discovered presets. When `reply_console` is `true` (or `source == "console"`), also prints formatted lines via `vise.console.print`. |
| `vise.vfs.rescan` | Optional object: `{"reply_console":bool, "request_id":"..."}` | Queues a full hot-rescan of `mods/`, `mods/stream/`, active `packages/*/`, XML presets, and `.vpatch.json` files on the script tick thread, then emits `vise.vfs.state` (`reason: "rescan"`). |
| `vise.vfs.preset.set` | Required object: `{"id":"<slug>", "enabled":true\|false, "rescan":true, "reply_console":bool, "request_id":"..."}` | Toggles preset `<id>`, enforces radio-group exclusion, persists `mods/.vise_presets.json` atomically, syncs `vise-menu` toggle states, and triggers hot-rescan (unless `"rescan": false`). Emits `vise.vfs.state` (`reason: "preset_set"`). |

Preset IDs must match `vise_vfs::xml_presets::detail::is_slug`: 1–64 ASCII characters matching `^[a-z0-9][a-z0-9_-]*$`.

### Outbound Event (`vise.vfs.state`)

`vise-vfs.asi` emits `vise.vfs.state` at startup (`reason: "init"`), after every rescan or menu/bus preset toggle, and in reply to `vise.vfs.query`. Payloads are bounded within `VISE_EVENT_MAX_PAYLOAD_BYTES` (32 KiB) and follow schema `vise.vfs.state.v1`:

```json
{
  "schema": "vise.vfs.state.v1",
  "ok": true,
  "reason": "query",
  "request_id": "vfs_query_1",
  "error": "",
  "generation": 2,
  "rescan_pending": false,
  "layer1": {
    "hook": "active",
    "enabled": true,
    "files": 12,
    "mounts_count": 2,
    "mounts": ["common", "platform"],
    "total_bytes": 123456,
    "lookups": 500,
    "hits": 42,
    "rewrites": 42,
    "awc_banks": 1,
    "case_collisions": 0,
    "skipped_long_paths": 0,
    "skipped_symlinks": 0
  },
  "layer2": {
    "hook": "active",
    "enabled": true,
    "files": 8,
    "bound": 6,
    "pending": 1,
    "failed": 1,
    "mount_intercepts": 4,
    "addons": 2,
    "late_replacements": 0,
    "skipped_loaded": 0,
    "stem_collisions": 0,
    "anim_clip_dicts": 1,
    "anim_network_defs": 0,
    "anim_frame_filters": 0
  },
  "patches": {
    "enabled": true,
    "generation": 2,
    "files_seen": 4,
    "files_ok": 3,
    "targets": 2,
    "warnings": 0,
    "errors": 0,
    "skipped": 1,
    "applied_targets": 1,
    "binary_skips": 0,
    "runtime_failures": 0,
    "conflict_count": 0,
    "conflicts": [],
    "messages": []
  },
  "presets": [
    {
      "id": "hardcore-police",
      "title": "Hardcore Police",
      "description": "Aggressive wanted response.",
      "group": "wanted-witness",
      "enabled": true,
      "default_enabled": false,
      "mod_relative": "patches/hardcore-police",
      "patch_count": 1,
      "patches": ["police.vpatch.json"]
    }
  ],
  "counts": {
    "overrides": 12,
    "stream_files": 8,
    "patches_ok": 3,
    "patch_targets": 2,
    "presets_total": 1,
    "presets_enabled": 1,
    "patch_conflicts": 0,
    "override_collisions": 0,
    "conflicts": 0,
    "warnings": 0,
    "errors": 0
  }
}
```

## `vise-console` VFS Commands

Press `~` in-game to run VFS diagnostics with context-aware **Tab** completion:

```text
vfs status                    # Live Layer 1/2 hooks, overrides, XML patches, and conflicts
vfs rescan                    # Hot-rescan mods/, mods/stream/, packages/, and .vpatch.json
vfs presets                   # List all discovered preset.json tuning presets & [ON]/[OFF] state
vfs preset <id> on|off        # Toggle a preset, enforce radio-group exclusion, persist, and rescan
help vfs                      # Command usage summary
```

Tab completion covers subcommands (`vfs <Tab>`), discovered preset IDs (`vfs preset <Tab>`), toggle values (`vfs preset hardcore-police <Tab>` -> `off` / `on`), and `emit vise.vfs.<Tab>`.

## Luau Helper (`scripts/lib/vfs_presets.luau`)

Mods shipping `.vpatch.json` / `preset.json` packs can query health, switch tuning presets, and bind custom menu pages in a few lines:

```lua
local VfsPresets = require("vfs_presets")
local MenuBridge = require("menu_bridge")

-- Watch live VFS health & preset state
VfsPresets.on_state(function(state)
    local h = VfsPresets.health(state)
    vise.log(h.summary)
    for _, c in ipairs(VfsPresets.conflicts_for(state, "hardcore-police")) do
        vise.log("Conflict on " .. c.target .. ": " .. c.mod_a .. " vs " .. c.mod_b)
    end
end)

-- Switch radio-group tuning preset (automatically disables siblings & rescans)
VfsPresets.select_in_group("hardcore-police", function(state)
    local active = VfsPresets.active_in_group(state, "wanted-witness")
    vise.log("Active wanted preset: " .. (if active then active.title else "none"))
end)

-- Auto-bind all presets in a radio group to a MenuBridge page
local bridge = MenuBridge.new()
local page = bridge:add_menu("police_tuning", "Police Overhaul Tuning", "Live XML tuning presets")
VfsPresets.bind_menu_page(page, {
    group = "wanted-witness",
    show_health = true,
    show_rescan = true,
})
```
