-- VISE Luau SDK Type Additions Fragment (merge into `sdk/luau/vise.d.luau`)
--
-- Coordinator merge instructions for `sdk/luau/vise.d.luau`:
--   1. Place `ViseGameUiSettingsRowKind`, `ViseGameUiSettingsRowSpec`, and
--      `ViseGameUiSettingsPageApi` immediately after `ViseGameUiSettingsApi`.
--   2. Add `settings_page: ViseGameUiSettingsPageApi,` inside `ViseGameUiApi`
--      next to `settings: ViseGameUiSettingsApi,`.
--   3. Append the 8 new methods below into `ViseWardrobeApi`.

-- ============================================================================
-- 1. Add after `ViseGameUiSettingsApi`
-- ============================================================================

type ViseGameUiSettingsRowKind = "bool" | "toggle" | "int" | "float" | "list" | "action" | number

type ViseGameUiSettingsRowSpec = {
    label: string,
    kind: ViseGameUiSettingsRowKind?,
    type: ViseGameUiSettingsRowKind?,
    help: string?,
    value: (boolean | number)?,
    default: (boolean | number)?,
    min: number?,
    max: number?,
    step: number?,
    -- Required when kind is "list" (1..128 non-empty strings). Index values are 0-based.
    options: { string }?,
    -- Invoked on the script tick thread whenever the player changes the row (or presses an action row).
    on_change: ((value: any) -> ())?,
    -- Alias for `on_change` on "action" rows.
    on_action: ((press_count: number) -> ())?,
}

-- Native full-screen Settings Pages API (`vise.gameui.settings_page`, backed by `vise_gameui_api_v1`).
-- All pages, tabs, sections, rows, and close hooks created by a script are automatically
-- unregistered and destroyed when the script reloads or unloads.
type ViseGameUiSettingsPageApi = {
    -- Creates a new native settings page. Returns `page_id` or `(false, reason)`.
    create: (title: string) -> (number | boolean, string?),
    -- Unregisters close hooks and destroys a native settings page and all its tabs/sections/rows.
    destroy: (page_id: number) -> (boolean, string?),
    -- Appends a tab to `page_id`. Returns `tab_id` or `(false, reason)`.
    tab_add: (page_id: number, label: string) -> (number | boolean, string?),
    -- Appends a section heading to `tab_id`. Returns `section_id` or `(false, reason)`.
    section_add: (tab_id: number, label: string) -> (number | boolean, string?),
    -- Appends a typed row (`bool`, `int`, `float`, `list`, or `action`) to `section_id`.
    -- Accepts either `(section_id, spec_table, on_change?)` or `(section_id, label, kind?, value_or_opts?, on_change?)`.
    row_add: ((section_id: number, spec: ViseGameUiSettingsRowSpec, on_change: ((value: any) -> ())?) -> (number | boolean, string?))
        & ((section_id: number, label: string, kind: ViseGameUiSettingsRowKind?, value_or_opts: any?, on_change: ((value: any) -> ())?) -> (number | boolean, string?)),
    -- Updates a bool, int, float, or list (0-based index) row value from code without firing `on_change`.
    row_set: (row_id: number, value: boolean | number) -> (boolean, string?),
    -- Updates the range `(min, max, step?)` of an `int` or `float` row.
    row_set_range: (row_id: number, min: number, max: number, step: number?) -> (boolean, string?),
    -- Updates the bottom-panel help text shown when `row_id` is focused.
    row_set_help: (row_id: number, help: string?) -> (boolean, string?),
    -- Shows `row_id` only while `controller_row_id` (bool, int, or 0-based list on the same page)
    -- is in `[min_value, max_value]`. Pass `nil` or `0` as `controller_row_id` to clear the rule.
    row_set_visible_when: (row_id: number, controller_row_id: number?, min_value: (number | boolean)?, max_value: (number | boolean)?) -> (boolean, string?),
    -- Polls a row's current value and changed flag directly: `(value, changed)` or `(false, reason)`.
    row_poll: (row_id: number) -> (boolean | number, boolean | string),
    -- Opens `page_id` in the game's native Settings screen.
    open: (page_id: number) -> (boolean, string?),
    -- Returns `true` while `page_id` is currently open, or `(false, reason)` on error.
    is_open: (page_id: number) -> (boolean, string?),
    -- Returns the focused `row_id` (0 when none/closed), or `(false, reason)` on error.
    get_focused_row: (page_id: number) -> (number | boolean, string?),
    -- Switches the active tab of `page_id` to `tab_id`.
    select_tab: (page_id: number, tab_id: number) -> (boolean, string?),
    -- Registers a callback invoked on the script tick thread when `page_id` closes (nil clears).
    on_close: (page_id: number, callback: ((page_id: number) -> ())?) -> (boolean, string?),
}

-- ============================================================================
-- 2. Add field inside `ViseGameUiApi` (next to `settings: ViseGameUiSettingsApi,`)
-- ============================================================================
--     settings_page: ViseGameUiSettingsPageApi,

-- ============================================================================
-- 3. Append methods inside `ViseWardrobeApi`
-- ============================================================================
--     -- Grants a clothing item through the game's item factory (`VISE::_WARDROBE_GRANT` / `_V`).
--     -- `item_hash`, `slot_hash`, and `variant` accept uint32, "0x..." hex, or JOAAT32 name strings.
--     -- Returns `(ok, status_or_reason, native_code)` (`0` = "added", `1` = "already_owned", `< 0` = refused),
--     -- or `(nil, err)` when outside tick / unavailable / bad args.
--     grant: (item_hash: number | string, slot_hash: (number | string)?, mode: number?, variant: (number | string)?) -> (boolean?, string?, number?),
--     -- Returns the uint32 wardrobe slot hash of an owned item (`0` when none), or `(nil, err)`.
--     slot_of: (item_hash: number | string) -> (number?, string?),
--     -- Enables or disables an outfit-layer content tag (`VISE::_SET_OUTFIT_CONTENT_TAG`).
--     -- Tags enabled by a script are automatically cleaned up on unload/shutdown.
--     set_content_tag: (tag_hash: string | number, enabled: boolean) -> (boolean?, string?),
--     -- Returns true if the outfit-layer content tag is currently active (`VISE::_IS_OUTFIT_CONTENT_TAG_ON`).
--     is_content_tag_on: (tag_hash: string | number) -> (boolean?, string?),
--     -- Returns the 64-bit outfit content tag ("0x%016llX") gating `item_hash` (or nil if untagged).
--     item_content_tag: (item_hash: number | string, variant: (number | string)?) -> (string?, string?),
--     -- Requests the game to load the appearance of a filled outfit collection (`VISE::_LOAD_OUTFIT_COLLECTION`).
--     load_collection: (collection_id: number) -> (boolean?, string?),
--     -- Reads item at 0-based `index` from a live outfit collection (`VISE::_GET_OUTFIT_COLLECTION_ITEM`).
--     -- Returns `(packed_u64_hex, item_hash_u32, variant_u32)`, or `nil` past the last item.
--     collection_item: (collection_id: number, index: number) -> (string?, (number | string)?, number?),
--     -- Requests a model's built-in outfit (`VISE::_REQUEST_MODEL_OUTFIT`) without spawning a ped.
--     -- `model` accepts "0x..." u64 hash, number, or model name (hashed via MM3-64).
--     -- Returns a 16-byte outfit request handle (release via `MISC::_RELEASE_OUTFIT_REQUEST`), or nil if refused.
--     request_model_outfit: (model: string | number, outfit_hash: number | string) -> (string?, string?),
