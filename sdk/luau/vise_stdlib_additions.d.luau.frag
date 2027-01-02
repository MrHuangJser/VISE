-- VISE Luau Standard Library Additions Fragment (merge into `sdk/luau/vise_stdlib.d.luau`)
--
-- Coordinator merge instructions for `sdk/luau/vise_stdlib.d.luau`:
--   1. Paste sections 33, 34, and 35 right before `type ViseStdlibModules = {`.
--   2. Add the 3 entries at the bottom into `ViseStdlibModules`.

-- ============================================================================
-- 33. scripts/lib/mod_settings.luau
-- ============================================================================

type ModSettingsVisibilityRule = {
    key: string,
    equals: any?,
    min: number?,
    max: number?,
}

type ModSettingsListOption = string | {
    value: any,
    label: string,
}

type ModSettingsFieldSpec = {
    key: string?,
    id: string?,
    kind: string?,
    type: string?,
    label: string,
    help: string?,
    description: string?,
    tab: string?,
    section: string?,
    default: any?,
    min: number?,
    max: number?,
    step: number?,
    options: { ModSettingsListOption }?,
    text: string?,
    on_action: (() -> ())?,
    visible_when: ModSettingsVisibilityRule?,
    validate: ((value: any) -> (boolean, any?))?,
}

type ModSettingsTabSpec = {
    label: string,
    sections: { { label: string, fields: { ModSettingsFieldSpec } } }?,
    fields: { ModSettingsFieldSpec }?,
}

type ModSettingsSpec = {
    title: string?,
    description: string?,
    persistence: ("storage" | "save_blob" | "memory")?,
    storage_key: string?,
    save_name: string?,
    menu_id: string?,
    sync_menu: boolean?,
    sync_native_page: boolean?,
    default_tab: string?,
    default_section: string?,
    fields: { ModSettingsFieldSpec }?,
    tabs: { ModSettingsTabSpec }?,
}

type ModSettingsMenuCommand = {
    session: string?,
    seq: number,
    menu_id: string,
    item_id: string,
    type: string,
    value: any,
}

type ModSettingsStore = {
    mod_id: string,
    title: string,
    description: string,
    get: (self: ModSettingsStore, key: string) -> any,
    get_index: (self: ModSettingsStore, key: string) -> number?,
    set: (self: ModSettingsStore, key: string, value: any, source: string?) -> (boolean, string?),
    set_info: (self: ModSettingsStore, key: string, text: string) -> boolean,
    is_visible: (self: ModSettingsStore, key: string) -> boolean,
    values: (self: ModSettingsStore) -> { [string]: any },
    defaults: (self: ModSettingsStore) -> { [string]: any },
    on_change: ((self: ModSettingsStore, fn: (key: string, value: any, old_value: any, source: string) -> ()) -> () -> ())
        & ((self: ModSettingsStore, key: string, fn: (value: any, old_value: any, source: string) -> ()) -> () -> ()),
    reset_defaults: (self: ModSettingsStore, source: string?) -> (),
    open_native_page: (self: ModSettingsStore) -> (boolean, string?),
    is_native_page_open: (self: ModSettingsStore) -> boolean,
    on_native_close: (self: ModSettingsStore, fn: (page_id: number) -> ()) -> () -> (),
    to_menu_json: (self: ModSettingsStore) -> string,
    sync_menu: (self: ModSettingsStore, force: boolean?) -> boolean,
    dispatch_menu_command: (self: ModSettingsStore, raw_json: string) -> ModSettingsMenuCommand?,
    poll_menu: (self: ModSettingsStore) -> ModSettingsMenuCommand?,
    tick: (self: ModSettingsStore, dt: number?) -> (),
    destroy: (self: ModSettingsStore) -> (),
}

type ModSettingsModule = {
    hooks: { [string]: any },
    define: (mod_id: string, spec: ModSettingsSpec) -> ModSettingsStore,
    get_store: (mod_id: string) -> ModSettingsStore?,
    list_stores: () -> { string },
    sanitize_id: (raw: string) -> string,
    sanitize_text: (raw: string, max_len: number?) -> string,
    encode_json: (value: any) -> string,
    decode_flat_json: (raw_json: string) -> { [string]: any }?,
    parse_menu_command: (raw_json: string) -> ModSettingsMenuCommand?,
    sync_all_menus: (force: boolean?) -> boolean,
    tick_all: (dt: number?) -> (),
}

-- ============================================================================
-- 34. scripts/lib/ped_helpers.luau
-- ============================================================================

type PedTacticalProfile = {
    ability: number?,
    movement: number?,
    range: number?,
    attributes: { [number | string]: boolean }?,
    floats: { [number | string]: number }?,
    config_flags: { [number | string]: boolean }?,
    ragdoll_blocking: number?,
    can_ragdoll: boolean?,
    armour: number?,
    armour_per_zone: boolean?,
}

type PedNearbyCop = {
    ped: string,
    x: number,
    y: number,
    z: number,
    dist: number,
}

type PedHelpersModule = {
    hooks: { native: any },
    ConfigFlag: { [string]: number },
    CombatAttr: { [string]: number },
    CombatAbility: { Poor: number, Average: number, Professional: number },
    CombatMovement: { Stationary: number, Defensive: number, Offensive: number, SuicidalOffensive: number },
    CombatRange: { Near: number, Medium: number, Far: number, VeryFar: number },
    CombatFloat: { [string]: number },
    RagdollBlocking: { [string]: number },
    DrivingFlag: { [string]: number },
    ArmourZone: { ZONE_0: number, ZONE_1: number, ZONE_2: number, ZONE_3: number, ZONE_4: number, ZONE_5: number, COUNT: number },
    COP_RELATIONSHIP_GROUPS: { [number]: boolean },
    TacticalPresets: { [string]: PedTacticalProfile },
    set_config_flag: (ped: string, flag: number | string, enabled: boolean) -> boolean,
    get_config_flag: (ped: string, flag: number | string) -> boolean,
    set_combat_attr: (ped: string, attr: number | string, enabled: boolean) -> boolean,
    get_combat_attr: (ped: string, attr: number | string) -> boolean,
    set_combat_float: (ped: string, param: number | string, value: number) -> boolean,
    get_combat_float: (ped: string, param: number | string) -> (boolean, number),
    set_combat_ability: (ped: string, ability: number | string) -> boolean,
    set_combat_movement: (ped: string, movement: number | string) -> boolean,
    set_combat_range: (ped: string, range: number | string) -> boolean,
    set_ragdoll_blocking: (ped: string, mask: number) -> boolean,
    clear_ragdoll_blocking: (ped: string, mask: number) -> boolean,
    set_can_ragdoll: (ped: string, enabled: boolean) -> boolean,
    is_ragdoll: (ped: string) -> boolean,
    set_armour_zone: (ped: string, zone: number, value: number, apply_as_damage: boolean?) -> boolean,
    reset_armour: (ped: string) -> boolean,
    set_armour: (ped: string, amount: number, opts: { per_zone: boolean?, zones: { [number]: number }? }?) -> boolean,
    get_armour: (ped: string) -> (boolean, number),
    get_armour_zone: (ped: string, zone: number) -> (boolean, number),
    apply_tactical_profile: (ped: string, profile: string | PedTacticalProfile) -> (boolean, string?),
    is_cop: (ped: string) -> boolean,
    find_nearby_cops: (origin_or_ped: any, radius: number, opts: { include_dead: boolean?, max_results: number?, pool_limit: number?, exclude_ped: string?, peds: { string }? }?) -> { PedNearbyCop },
    is_bloody: (ped: string) -> boolean,
    fade_blood: (ped: string, amount: number?, zone: number?) -> boolean,
    clear_blood: (ped: string, zone: number?) -> boolean,
}

-- ============================================================================
-- 35. scripts/lib/hud_widgets.luau
-- ============================================================================

type HudWorldAnchorSpec = {
    entity: string?,
    x: number?,
    y: number?,
    z: number?,
    offset_z: number?,
    label: string?,
    sublabel: string?,
    color: ({ number } | string)?,
    show_distance: boolean?,
    show_offscreen: boolean?,
    progress: number?,
    max_distance: number?,
    ttl: number?,
    auto_prune_dead: boolean?,
}

type HudCardRow = {
    label: string,
    value: string?,
    color: ({ number } | string)?,
}

type HudCardSpec = {
    anchor: string?,
    offset_x: number?,
    offset_y: number?,
    margin: number?,
    width: number?,
    title: string?,
    subtitle: string?,
    rows: { HudCardRow }?,
    accent: ({ number } | string)?,
    bg: ({ number } | string)?,
    visible: boolean?,
}

type HudMeterSpec = {
    anchor: string?,
    offset_x: number?,
    offset_y: number?,
    margin: number?,
    width: number?,
    height: number?,
    label: string?,
    value: number,
    max: number?,
    value_text: string?,
    color: ({ number } | string)?,
    bg: ({ number } | string)?,
    visible: boolean?,
}

type HudBlipSpec = {
    entity: string?,
    x: number?,
    y: number?,
    z: number?,
    style: number?,
    sprite: number?,
    color: number?,
    scale: number?,
    ttl: number?,
    auto_prune_dead: boolean?,
}

type HudBlipGroup = {
    id: string,
    add_coord: (self: HudBlipGroup, key: string, x: number, y: number, z: number, spec: HudBlipSpec?) -> number?,
    add_entity: (self: HudBlipGroup, key: string, entity: string, spec: HudBlipSpec?) -> number?,
    remove: (self: HudBlipGroup, key: string) -> boolean,
    count: (self: HudBlipGroup) -> number,
    prune: (self: HudBlipGroup) -> number,
    clear: (self: HudBlipGroup) -> number,
}

type HudOffscreenResult = {
    sx: number,
    sy: number,
    angle: number,
    in_front: boolean,
}

type HudRenderSnapshot = {
    frame: number,
    anchors: { any },
    cards: { any },
    meters: { any },
}

type HudWidgetsModule = {
    hooks: { native: any, ui: any },
    COLORS: { [string]: { number } },
    ANCHORS: { [string]: string },
    BLIP_STYLE_WAYPOINT: number,
    compute_offscreen_indicator: (cam_x: number, cam_y: number, cam_z: number, cam_rx: number, cam_rz: number, tx: number, ty: number, tz: number, margin_x: number?, margin_y: number?) -> HudOffscreenResult,
    resolve_anchor_rect: (anchor: string, vw: number, vh: number, w: number, h: number, offset_x: number?, offset_y: number?, margin: number?) -> (number, number),
    create_blip_group: (group_id: string?) -> HudBlipGroup,
    get_blip_group: (group_id: string) -> HudBlipGroup?,
    remove_blip_group: (group_id: string) -> boolean,
    set_enabled: (on: boolean) -> (),
    is_enabled: () -> boolean,
    set_world_anchor: (id: string, spec: HudWorldAnchorSpec) -> (),
    remove_world_anchor: (id: string) -> boolean,
    clear_world_anchors: () -> (),
    set_card: (id: string, spec: HudCardSpec) -> (),
    remove_card: (id: string) -> boolean,
    clear_cards: () -> (),
    set_meter: (id: string, spec: HudMeterSpec) -> (),
    remove_meter: (id: string) -> boolean,
    clear_meters: () -> (),
    get_snapshot: () -> HudRenderSnapshot,
    tick: (dt: number?) -> (),
    render: () -> (),
    clear_all: () -> (),
    cleanup: () -> number,
}

-- ============================================================================
-- Append to `ViseStdlibModules`:
-- ============================================================================
--     mod_settings: ModSettingsModule,
--     ped_helpers: PedHelpersModule,
--     hud_widgets: HudWidgetsModule,
