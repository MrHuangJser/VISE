-- Type definition fragment for `scripts/lib/vfs_presets.luau`.
-- Coordinator merge notes for `sdk/luau/vise_stdlib.d.luau`:
--   1. Append the type blocks below before `type ViseStdlibModules = { ... }`.
--   2. Add `vfs_presets: VfsPresetsModule,` inside `type ViseStdlibModules = { ... }`.

-- ============================================================================
-- scripts/lib/vfs_presets.luau
-- ============================================================================

type VfsPresetInfo = {
    id: string,
    title: string,
    description: string,
    group: string,
    enabled: boolean,
    default_enabled: boolean,
    mod_relative: string,
    patch_count: number,
    patches: { string },
}

type VfsConflictInfo = {
    target: string,
    mod_a: string,
    mod_b: string,
    field: string,
    path: string,
    detail: string,
}

type VfsLayer1State = {
    hook: string,
    enabled: boolean,
    files: number,
    mounts_count: number,
    mounts: { string },
    total_bytes: number,
    lookups: number,
    hits: number,
    rewrites: number,
    awc_banks: number,
    case_collisions: number,
    skipped_long_paths: number,
    skipped_symlinks: number,
}

type VfsLayer2State = {
    hook: string,
    enabled: boolean,
    files: number,
    bound: number,
    pending: number,
    failed: number,
    mount_intercepts: number,
    addons: number,
    late_replacements: number,
    skipped_loaded: number,
    stem_collisions: number,
    anim_clip_dicts: number,
    anim_network_defs: number,
    anim_frame_filters: number,
}

type VfsPatchesState = {
    enabled: boolean,
    generation: number,
    files_seen: number,
    files_ok: number,
    targets: number,
    warnings: number,
    errors: number,
    skipped: number,
    applied_targets: number,
    binary_skips: number,
    runtime_failures: number,
    conflict_count: number,
    conflicts: { VfsConflictInfo },
    messages: { string },
}

type VfsCounts = {
    overrides: number,
    stream_files: number,
    patches_ok: number,
    patch_targets: number,
    presets_total: number,
    presets_enabled: number,
    patch_conflicts: number,
    override_collisions: number,
    conflicts: number,
    warnings: number,
    errors: number,
}

type VfsState = {
    schema: string,
    ok: boolean,
    reason: string,
    request_id: string?,
    error: string,
    generation: number,
    rescan_pending: boolean,
    layer1: VfsLayer1State,
    layer2: VfsLayer2State,
    patches: VfsPatchesState,
    presets: { VfsPresetInfo },
    counts: VfsCounts,
}

type VfsHealthSummary = {
    ok: boolean,
    healthy: boolean,
    patches_enabled: boolean,
    presets_total: number,
    presets_enabled: number,
    patches_ok: number,
    patch_targets: number,
    overrides: number,
    stream_files: number,
    conflicts: number,
    patch_conflicts: number,
    override_collisions: number,
    warnings: number,
    errors: number,
    summary: string,
}

type VfsQueryOptions = {
    view: string?,
    request_id: string?,
}

type VfsPresetSetOptions = {
    rescan: boolean?,
    request_id: string?,
}

type VfsRescanOptions = {
    request_id: string?,
}

type VfsMenuBindOptions = {
    group: string?,
    show_rescan: boolean?,
    show_health: boolean?,
    on_change: ((state: VfsState) -> ())?,
}

type VfsPresetsModule = {
    SCHEMA: string,
    EVENTS: { QUERY: string, RESCAN: string, PRESET_SET: string, STATE: string },
    is_valid_id: (id: string) -> boolean,
    normalize_state: (raw: any) -> VfsState?,
    on_state: (callback: (state: VfsState) -> ()) -> number,
    off_state: (token: number) -> boolean,
    last_state: () -> VfsState?,
    query: (callback_or_opts: (((state: VfsState) -> ()) | VfsQueryOptions)?, opts: VfsQueryOptions?) -> (boolean, string?),
    set_preset: (preset_id: string, enabled: boolean, callback_or_opts: (((state: VfsState) -> ()) | VfsPresetSetOptions)?, opts: VfsPresetSetOptions?) -> (boolean, string?),
    enable: (preset_id: string, callback_or_opts: (((state: VfsState) -> ()) | VfsPresetSetOptions)?, opts: VfsPresetSetOptions?) -> (boolean, string?),
    disable: (preset_id: string, callback_or_opts: (((state: VfsState) -> ()) | VfsPresetSetOptions)?, opts: VfsPresetSetOptions?) -> (boolean, string?),
    toggle: (preset_id: string, callback_or_opts: (((state: VfsState) -> ()) | VfsPresetSetOptions)?, opts: VfsPresetSetOptions?) -> (boolean, string?),
    select_in_group: (preset_id: string, callback_or_opts: (((state: VfsState) -> ()) | VfsPresetSetOptions)?, opts: VfsPresetSetOptions?) -> (boolean, string?),
    rescan: (callback_or_opts: (((state: VfsState) -> ()) | VfsRescanOptions)?, opts: VfsRescanOptions?) -> (boolean, string?),
    find_preset: (state_or_id: VfsState | string, maybe_id: string?) -> VfsPresetInfo?,
    is_enabled: (state_or_id: VfsState | string, maybe_id: string?) -> boolean,
    presets_in_group: (state_or_group: VfsState | string, maybe_group: string?) -> { VfsPresetInfo },
    active_in_group: (state_or_group: VfsState | string, maybe_group: string?) -> VfsPresetInfo?,
    conflicts_for: (state_or_filter: VfsState | string, maybe_filter: string?) -> { VfsConflictInfo },
    health: (state: VfsState?) -> VfsHealthSummary,
    bind_menu_page: (page: any, opts: VfsMenuBindOptions?) -> any,
    reset: () -> (),
}
