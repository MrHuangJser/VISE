--!strict
-- VISE Runtime VFS & Tuning Preset Bridge (`scripts/lib/vfs_presets.luau`)
--
-- Ergonomic Luau helper for mods that ship `.vpatch.json` / `preset.json` packs
-- (e.g. Police Overhaul or Handling tuning presets) to query live `vise-vfs`
-- patch/conflict/override health, toggle presets with radio-group enforcement,
-- and trigger hot-rescan over the VISE ABI 1.3 host event bus (`vise.vfs.*`).
--
-- Usage:
--   local VfsPresets = require("vfs_presets")
--   VfsPresets.on_state(function(state)
--       local h = VfsPresets.health(state)
--       vise.log(h.summary)
--   end)
--   VfsPresets.query()
--   VfsPresets.select_in_group("hardcore-police", function(state)
--       vise.log("Active wanted preset: " .. tostring(VfsPresets.active_in_group(state, "wanted-witness")))
--   end)

local vfs_presets = {}

vfs_presets.SCHEMA = "vise.vfs.state.v1"
vfs_presets.EVENTS = {
	QUERY = "vise.vfs.query",
	RESCAN = "vise.vfs.rescan",
	PRESET_SET = "vise.vfs.preset.set",
	STATE = "vise.vfs.state",
}

export type VfsPresetInfo = {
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

export type VfsConflictInfo = {
	target: string,
	mod_a: string,
	mod_b: string,
	field: string,
	path: string,
	detail: string,
}

export type VfsLayer1State = {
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

export type VfsLayer2State = {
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

export type VfsPatchesState = {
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

export type VfsCounts = {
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

export type VfsState = {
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

export type VfsHealthSummary = {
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

export type QueryOptions = {
	view: string?,
	request_id: string?,
}

export type PresetSetOptions = {
	rescan: boolean?,
	request_id: string?,
}

export type RescanOptions = {
	request_id: string?,
}

export type MenuBindOptions = {
	group: string?,
	show_rescan: boolean?,
	show_health: boolean?,
	on_change: ((state: VfsState) -> ())?,
}

type StateCallback = (state: VfsState) -> ()

type PendingRequest = {
	request_id: string,
	callback: StateCallback,
}

local cached_state: VfsState? = nil
local internal_token: number? = nil
local user_listeners: { [number]: StateCallback } = {}
local next_listener_id = 0
local next_request_seq = 0
local pending_requests: { [string]: PendingRequest } = {}

local function events_available(): boolean
	return vise ~= nil and vise.events ~= nil and type(vise.events.on) == "function" and type(vise.events.emit) == "function"
end

local function as_string(val: any, fallback: string): string
	if type(val) == "string" then
		return val
	end
	return fallback
end

local function as_bool(val: any, fallback: boolean): boolean
	if type(val) == "boolean" then
		return val
	end
	return fallback
end

local function as_number(val: any, fallback: number): number
	if type(val) == "number" and val == val and val ~= math.huge and val ~= -math.huge then
		return val
	end
	return fallback
end

local function as_string_array(val: any): { string }
	local out: { string } = {}
	if type(val) ~= "table" then
		return out
	end
	for _, item in ipairs(val :: { any }) do
		if type(item) == "string" then
			table.insert(out, item)
		end
	end
	return out
end

local function make_request_id(prefix: string): string
	next_request_seq += 1
	return string.format("vfs_%s_%d", prefix, next_request_seq)
end

-- Mirrors `vise_vfs::xml_presets::detail::is_slug`: 1..64 bytes, starts with [a-z0-9],
-- body restricted to [a-z0-9_-].
function vfs_presets.is_valid_id(id: string): boolean
	if type(id) ~= "string" or #id == 0 or #id > 64 then
		return false
	end
	local first = string.byte(id, 1)
	local first_ok = (first >= 97 and first <= 122) or (first >= 48 and first <= 57)
	if not first_ok then
		return false
	end
	return string.match(id, "^[a-z0-9][a-z0-9_%-]*$") ~= nil
end

-- Validates and normalizes an incoming `vise.vfs.state` payload table into a
-- strongly typed `VfsState` snapshot with safe defaults for optional fields.
function vfs_presets.normalize_state(raw: any): VfsState?
	if type(raw) ~= "table" then
		return nil
	end
	local tbl = raw :: { [string]: any }
	local schema = as_string(tbl.schema, "")
	if schema ~= vfs_presets.SCHEMA then
		return nil
	end

	local l1_raw: { [string]: any } = if type(tbl.layer1) == "table" then tbl.layer1 :: any else {}
	local l1_mounts = as_string_array(l1_raw.mounts)
	local layer1: VfsLayer1State = {
		hook = as_string(l1_raw.hook, "deferred"),
		enabled = as_bool(l1_raw.enabled, false),
		files = as_number(l1_raw.files, 0),
		mounts_count = as_number(l1_raw.mounts_count, #l1_mounts),
		mounts = l1_mounts,
		total_bytes = as_number(l1_raw.total_bytes, 0),
		lookups = as_number(l1_raw.lookups, 0),
		hits = as_number(l1_raw.hits, 0),
		rewrites = as_number(l1_raw.rewrites, 0),
		awc_banks = as_number(l1_raw.awc_banks, 0),
		case_collisions = as_number(l1_raw.case_collisions, 0),
		skipped_long_paths = as_number(l1_raw.skipped_long_paths, 0),
		skipped_symlinks = as_number(l1_raw.skipped_symlinks, 0),
	}

	local l2_raw: { [string]: any } = if type(tbl.layer2) == "table" then tbl.layer2 :: any else {}
	local layer2: VfsLayer2State = {
		hook = as_string(l2_raw.hook, "deferred"),
		enabled = as_bool(l2_raw.enabled, false),
		files = as_number(l2_raw.files, 0),
		bound = as_number(l2_raw.bound, 0),
		pending = as_number(l2_raw.pending, 0),
		failed = as_number(l2_raw.failed, 0),
		mount_intercepts = as_number(l2_raw.mount_intercepts, 0),
		addons = as_number(l2_raw.addons, 0),
		late_replacements = as_number(l2_raw.late_replacements, 0),
		skipped_loaded = as_number(l2_raw.skipped_loaded, 0),
		stem_collisions = as_number(l2_raw.stem_collisions, 0),
		anim_clip_dicts = as_number(l2_raw.anim_clip_dicts, 0),
		anim_network_defs = as_number(l2_raw.anim_network_defs, 0),
		anim_frame_filters = as_number(l2_raw.anim_frame_filters, 0),
	}

	local p_raw: { [string]: any } = if type(tbl.patches) == "table" then tbl.patches :: any else {}
	local conflicts: { VfsConflictInfo } = {}
	if type(p_raw.conflicts) == "table" then
		for _, item in ipairs(p_raw.conflicts :: { any }) do
			if type(item) == "table" then
				local c = item :: { [string]: any }
				table.insert(conflicts, {
					target = as_string(c.target, ""),
					mod_a = as_string(c.mod_a, ""),
					mod_b = as_string(c.mod_b, ""),
					field = as_string(c.field, ""),
					path = as_string(c.path, ""),
					detail = as_string(c.detail, ""),
				})
			end
		end
	end

	local patches: VfsPatchesState = {
		enabled = as_bool(p_raw.enabled, false),
		generation = as_number(p_raw.generation, 0),
		files_seen = as_number(p_raw.files_seen, 0),
		files_ok = as_number(p_raw.files_ok, 0),
		targets = as_number(p_raw.targets, 0),
		warnings = as_number(p_raw.warnings, 0),
		errors = as_number(p_raw.errors, 0),
		skipped = as_number(p_raw.skipped, 0),
		applied_targets = as_number(p_raw.applied_targets, 0),
		binary_skips = as_number(p_raw.binary_skips, 0),
		runtime_failures = as_number(p_raw.runtime_failures, 0),
		conflict_count = as_number(p_raw.conflict_count, #conflicts),
		conflicts = conflicts,
		messages = as_string_array(p_raw.messages),
	}

	local presets: { VfsPresetInfo } = {}
	local enabled_count = 0
	if type(tbl.presets) == "table" then
		for _, item in ipairs(tbl.presets :: { any }) do
			if type(item) == "table" then
				local row = item :: { [string]: any }
				local pid = as_string(row.id, "")
				if pid ~= "" then
					local pfiles = as_string_array(row.patches)
					local is_on = as_bool(row.enabled, false)
					if is_on then
						enabled_count += 1
					end
					table.insert(presets, {
						id = pid,
						title = as_string(row.title, pid),
						description = as_string(row.description, ""),
						group = as_string(row.group, ""),
						enabled = is_on,
						default_enabled = as_bool(row.default_enabled, true),
						mod_relative = as_string(row.mod_relative, ""),
						patch_count = as_number(row.patch_count, #pfiles),
						patches = pfiles,
					})
				end
			end
		end
	end

	local c_raw: { [string]: any } = if type(tbl.counts) == "table" then tbl.counts :: any else {}
	local override_collisions = layer1.case_collisions + layer2.stem_collisions
	local counts: VfsCounts = {
		overrides = as_number(c_raw.overrides, layer1.files),
		stream_files = as_number(c_raw.stream_files, layer2.files),
		patches_ok = as_number(c_raw.patches_ok, patches.files_ok),
		patch_targets = as_number(c_raw.patch_targets, patches.targets),
		presets_total = as_number(c_raw.presets_total, #presets),
		presets_enabled = as_number(c_raw.presets_enabled, enabled_count),
		patch_conflicts = as_number(c_raw.patch_conflicts, patches.conflict_count),
		override_collisions = as_number(c_raw.override_collisions, override_collisions),
		conflicts = as_number(c_raw.conflicts, patches.conflict_count + override_collisions),
		warnings = as_number(c_raw.warnings, patches.warnings),
		errors = as_number(c_raw.errors, patches.errors),
	}

	local req_id: string? = nil
	if type(tbl.request_id) == "string" and #(tbl.request_id :: string) > 0 then
		req_id = tbl.request_id :: string
	elseif type(tbl.request_id) == "number" then
		req_id = tostring(tbl.request_id)
	end

	return {
		schema = schema,
		ok = as_bool(tbl.ok, false),
		reason = as_string(tbl.reason, "query"),
		request_id = req_id,
		error = as_string(tbl.error, ""),
		generation = as_number(tbl.generation, 0),
		rescan_pending = as_bool(tbl.rescan_pending, false),
		layer1 = layer1,
		layer2 = layer2,
		patches = patches,
		presets = presets,
		counts = counts,
	}
end

local function handle_incoming_state(raw: any)
	local state = vfs_presets.normalize_state(raw)
	if state == nil then
		return
	end
	cached_state = state

	if state.request_id ~= nil then
		local req = pending_requests[state.request_id]
		if req ~= nil then
			pending_requests[state.request_id] = nil
			pcall(req.callback, state)
		end
	end

	local snapshot_listeners: { StateCallback } = {}
	for _, fn in pairs(user_listeners) do
		table.insert(snapshot_listeners, fn)
	end
	for _, fn in ipairs(snapshot_listeners) do
		pcall(fn, state)
	end
end

local function ensure_bus_subscribed(): boolean
	if internal_token ~= nil then
		return true
	end
	if not events_available() then
		return false
	end
	internal_token = vise.events.on(vfs_presets.EVENTS.STATE, handle_incoming_state)
	return internal_token ~= nil
end

-- Subscribes to live `vise.vfs.state` broadcasts from `vise-vfs.asi`.
-- Returns a numeric token to pass to `off_state()`, or 0 if `vise.events` is unavailable.
function vfs_presets.on_state(callback: StateCallback): number
	if type(callback) ~= "function" then
		error("vfs_presets.on_state: callback must be a function", 2)
	end
	if not ensure_bus_subscribed() then
		return 0
	end
	next_listener_id += 1
	user_listeners[next_listener_id] = callback
	return next_listener_id
end

-- Cancels a listener registered via `on_state()`.
function vfs_presets.off_state(token: number): boolean
	if type(token) ~= "number" or user_listeners[token] == nil then
		return false
	end
	user_listeners[token] = nil
	return true
end

-- Returns the latest cached `VfsState` snapshot received from `vise-vfs`, or nil.
function vfs_presets.last_state(): VfsState?
	return cached_state
end

-- Queries live VFS state (`vise.vfs.query`). Optional callback runs once when the
-- matching `vise.vfs.state` reply arrives. Returns `(ok, request_id_or_error)`.
function vfs_presets.query(callback_or_opts: (StateCallback | QueryOptions)?, opts: QueryOptions?): (boolean, string?)
	if not ensure_bus_subscribed() then
		return false, "vise.events unavailable"
	end
	local cb: StateCallback? = nil
	local cfg: QueryOptions = {}
	if type(callback_or_opts) == "function" then
		cb = callback_or_opts :: StateCallback
		if type(opts) == "table" then
			cfg = opts :: QueryOptions
		end
	elseif type(callback_or_opts) == "table" then
		cfg = callback_or_opts :: QueryOptions
	end

	local req_id = if type(cfg.request_id) == "string" and #(cfg.request_id :: string) > 0
		then cfg.request_id :: string
		else make_request_id("query")
	if cb ~= nil then
		pending_requests[req_id] = { request_id = req_id, callback = cb }
	end

	local payload: { [string]: any } = {
		source = "luau",
		view = if type(cfg.view) == "string" and #(cfg.view :: string) > 0 then cfg.view else "status",
		request_id = req_id,
	}
	local emitted, err = pcall(vise.events.emit, vfs_presets.EVENTS.QUERY, payload)
	if not emitted then
		pending_requests[req_id] = nil
		return false, tostring(err)
	end
	return true, req_id
end

-- Enables or disables a tuning preset by slug id (`vise.vfs.preset.set`).
-- Radio-group exclusion is enforced automatically by `vise-vfs` and persisted
-- to `mods/.vise_presets.json`. Triggers hot-rescan unless `opts.rescan == false`.
function vfs_presets.set_preset(
	preset_id: string,
	enabled: boolean,
	callback_or_opts: (StateCallback | PresetSetOptions)?,
	opts: PresetSetOptions?
): (boolean, string?)
	if not vfs_presets.is_valid_id(preset_id) then
		return false, "invalid preset id"
	end
	if type(enabled) ~= "boolean" then
		return false, "enabled must be a boolean"
	end
	if not ensure_bus_subscribed() then
		return false, "vise.events unavailable"
	end

	local cb: StateCallback? = nil
	local cfg: PresetSetOptions = {}
	if type(callback_or_opts) == "function" then
		cb = callback_or_opts :: StateCallback
		if type(opts) == "table" then
			cfg = opts :: PresetSetOptions
		end
	elseif type(callback_or_opts) == "table" then
		cfg = callback_or_opts :: PresetSetOptions
	end

	local req_id = if type(cfg.request_id) == "string" and #(cfg.request_id :: string) > 0
		then cfg.request_id :: string
		else make_request_id("preset")
	if cb ~= nil then
		pending_requests[req_id] = { request_id = req_id, callback = cb }
	end

	local payload: { [string]: any } = {
		id = preset_id,
		enabled = enabled,
		rescan = cfg.rescan ~= false,
		source = "luau",
		request_id = req_id,
	}
	local emitted, err = pcall(vise.events.emit, vfs_presets.EVENTS.PRESET_SET, payload)
	if not emitted then
		pending_requests[req_id] = nil
		return false, tostring(err)
	end
	return true, req_id
end

-- Enables a tuning preset by id.
function vfs_presets.enable(
	preset_id: string,
	callback_or_opts: (StateCallback | PresetSetOptions)?,
	opts: PresetSetOptions?
): (boolean, string?)
	return vfs_presets.set_preset(preset_id, true, callback_or_opts, opts)
end

-- Disables a tuning preset by id.
function vfs_presets.disable(
	preset_id: string,
	callback_or_opts: (StateCallback | PresetSetOptions)?,
	opts: PresetSetOptions?
): (boolean, string?)
	return vfs_presets.set_preset(preset_id, false, callback_or_opts, opts)
end

-- Flips a preset's enabled state using the latest cached `VfsState`.
function vfs_presets.toggle(
	preset_id: string,
	callback_or_opts: (StateCallback | PresetSetOptions)?,
	opts: PresetSetOptions?
): (boolean, string?)
	local found = vfs_presets.find_preset(preset_id)
	if found == nil then
		return false, "preset state unknown; call query() first"
	end
	return vfs_presets.set_preset(preset_id, not found.enabled, callback_or_opts, opts)
end

-- Semantic helper for selecting one preset inside a mutually exclusive radio group
-- (e.g. "hardcore-police" vs "stealth-witness" in group "wanted-witness").
function vfs_presets.select_in_group(
	preset_id: string,
	callback_or_opts: (StateCallback | PresetSetOptions)?,
	opts: PresetSetOptions?
): (boolean, string?)
	return vfs_presets.set_preset(preset_id, true, callback_or_opts, opts)
end

-- Triggers a full live VFS hot-rescan (`vise.vfs.rescan`).
function vfs_presets.rescan(callback_or_opts: (StateCallback | RescanOptions)?, opts: RescanOptions?): (boolean, string?)
	if not ensure_bus_subscribed() then
		return false, "vise.events unavailable"
	end
	local cb: StateCallback? = nil
	local cfg: RescanOptions = {}
	if type(callback_or_opts) == "function" then
		cb = callback_or_opts :: StateCallback
		if type(opts) == "table" then
			cfg = opts :: RescanOptions
		end
	elseif type(callback_or_opts) == "table" then
		cfg = callback_or_opts :: RescanOptions
	end

	local req_id = if type(cfg.request_id) == "string" and #(cfg.request_id :: string) > 0
		then cfg.request_id :: string
		else make_request_id("rescan")
	if cb ~= nil then
		pending_requests[req_id] = { request_id = req_id, callback = cb }
	end

	local emitted, err = pcall(vise.events.emit, vfs_presets.EVENTS.RESCAN, {
		source = "luau",
		request_id = req_id,
	})
	if not emitted then
		pending_requests[req_id] = nil
		return false, tostring(err)
	end
	return true, req_id
end

local function resolve_state_and_key(state_or_key: VfsState | string, maybe_key: string?): (VfsState?, string?)
	if type(state_or_key) == "string" then
		return cached_state, state_or_key
	end
	if type(state_or_key) == "table" then
		return state_or_key :: VfsState, maybe_key
	end
	return cached_state, maybe_key
end

-- Looks up a preset record by slug id (accepts `(state, id)` or `(id)` using `last_state()`).
function vfs_presets.find_preset(state_or_id: VfsState | string, maybe_id: string?): VfsPresetInfo?
	local state, id = resolve_state_and_key(state_or_id, maybe_id)
	if state == nil or type(id) ~= "string" or id == "" then
		return nil
	end
	for _, preset in ipairs(state.presets) do
		if preset.id == id then
			return preset
		end
	end
	return nil
end

-- Returns true if the given preset id is currently enabled.
function vfs_presets.is_enabled(state_or_id: VfsState | string, maybe_id: string?): boolean
	local preset = vfs_presets.find_preset(state_or_id, maybe_id)
	return preset ~= nil and preset.enabled == true
end

-- Lists every preset belonging to `group` (sorted by id).
function vfs_presets.presets_in_group(state_or_group: VfsState | string, maybe_group: string?): { VfsPresetInfo }
	local state, group = resolve_state_and_key(state_or_group, maybe_group)
	local out: { VfsPresetInfo } = {}
	if state == nil or type(group) ~= "string" or group == "" then
		return out
	end
	for _, preset in ipairs(state.presets) do
		if preset.group == group then
			table.insert(out, preset)
		end
	end
	table.sort(out, function(a: VfsPresetInfo, b: VfsPresetInfo): boolean
		return a.id < b.id
	end)
	return out
end

-- Returns the currently active preset in a radio group, or nil if none is enabled.
function vfs_presets.active_in_group(state_or_group: VfsState | string, maybe_group: string?): VfsPresetInfo?
	local members = vfs_presets.presets_in_group(state_or_group, maybe_group)
	for _, preset in ipairs(members) do
		if preset.enabled then
			return preset
		end
	end
	return nil
end

-- Filters live XML patch conflicts affecting a mod id (`mod_a`/`mod_b`) or a target virtual path.
function vfs_presets.conflicts_for(state_or_filter: VfsState | string, maybe_filter: string?): { VfsConflictInfo }
	local state, filter = resolve_state_and_key(state_or_filter, maybe_filter)
	local out: { VfsConflictInfo } = {}
	if state == nil or type(filter) ~= "string" or filter == "" then
		return out
	end
	local by_target = string.find(filter, ":/", 1, true) ~= nil
	local needle = string.lower(filter)
	for _, c in ipairs(state.patches.conflicts) do
		if by_target then
			if string.lower(c.target) == needle then
				table.insert(out, c)
			end
		else
			if c.mod_a == filter or c.mod_b == filter then
				table.insert(out, c)
			end
		end
	end
	return out
end

-- Computes a concise health summary for HUD badges, menus, or mod diagnostics.
function vfs_presets.health(state: VfsState?): VfsHealthSummary
	local s = state or cached_state
	if s == nil then
		return {
			ok = false,
			healthy = false,
			patches_enabled = false,
			presets_total = 0,
			presets_enabled = 0,
			patches_ok = 0,
			patch_targets = 0,
			overrides = 0,
			stream_files = 0,
			conflicts = 0,
			patch_conflicts = 0,
			override_collisions = 0,
			warnings = 0,
			errors = 0,
			summary = "VFS state unavailable (call vfs_presets.query())",
		}
	end
	local healthy = s.ok
		and s.counts.conflicts == 0
		and s.counts.errors == 0
		and s.patches.runtime_failures == 0
	local status_tag = if not s.ok
		then "ERROR"
		elseif healthy then "OK"
		else "WARN"
	local summary = string.format(
		"VFS %s: %d overrides, %d stream, %d patch(es)/%d target(s), %d/%d presets, %d conflict(s)",
		status_tag,
		s.counts.overrides,
		s.counts.stream_files,
		s.counts.patches_ok,
		s.counts.patch_targets,
		s.counts.presets_enabled,
		s.counts.presets_total,
		s.counts.conflicts
	)
	return {
		ok = s.ok,
		healthy = healthy,
		patches_enabled = s.patches.enabled,
		presets_total = s.counts.presets_total,
		presets_enabled = s.counts.presets_enabled,
		patches_ok = s.counts.patches_ok,
		patch_targets = s.counts.patch_targets,
		overrides = s.counts.overrides,
		stream_files = s.counts.stream_files,
		conflicts = s.counts.conflicts,
		patch_conflicts = s.counts.patch_conflicts,
		override_collisions = s.counts.override_collisions,
		warnings = s.counts.warnings,
		errors = s.counts.errors,
		summary = summary,
	}
end

-- Wires a `menu_bridge` page directly to live `vise-vfs` tuning presets so mods
-- (e.g. Police Overhaul) get automatic toggle sync, radio-group updates, health
-- readout, and one-click hot-rescan without hand-writing event plumbing.
function vfs_presets.bind_menu_page(page: any, opts: MenuBindOptions?): any
	local cfg: MenuBindOptions = if type(opts) == "table" then opts :: MenuBindOptions else {}
	local added_ids: { [string]: boolean } = {}
	local added_rescan = false
	local added_health = false
	local group_filter = cfg.group

	local function sync_page(state: VfsState)
		if cfg.show_health == true then
			local h = vfs_presets.health(state)
			if not added_health and type(page.add_action) == "function" then
				added_health = true
				page:add_action("vfs_health", h.summary, "Query live VFS health & conflict state.", function()
					vfs_presets.query()
				end)
			elseif added_health and type(page.set_label) == "function" then
				page:set_label("vfs_health", h.summary)
			end
		end

		for _, preset in ipairs(state.presets) do
			if group_filter ~= nil and group_filter ~= "" and preset.group ~= group_filter then
				continue
			end
			local item_id = "vfs_preset_" .. preset.id
			if not added_ids[item_id] then
				if type(page.add_toggle) == "function" then
					added_ids[item_id] = true
					local desc = if preset.description ~= "" then preset.description else "XML tuning preset."
					page:add_toggle(item_id, preset.title, desc, preset.enabled, function(next_on: boolean)
						vfs_presets.set_preset(preset.id, next_on)
					end)
				end
			elseif type(page.set_toggle) == "function" then
				page:set_toggle(item_id, preset.enabled)
			end
		end

		if cfg.show_rescan ~= false and not added_rescan and type(page.add_action) == "function" then
			added_rescan = true
			page:add_action("vfs_rescan", "Rescan VFS Overrides & Patches", "Hot-reload mods/, mods/stream/, and .vpatch.json presets.", function()
				vfs_presets.rescan()
			end)
		end

		if type(cfg.on_change) == "function" then
			pcall(cfg.on_change :: (VfsState) -> (), state)
		end
	end

	local token = vfs_presets.on_state(sync_page)
	if cached_state ~= nil then
		sync_page(cached_state)
	else
		vfs_presets.query()
	end

	return {
		token = token,
		refresh = function()
			return vfs_presets.query()
		end,
		unbind = function()
			if token ~= 0 then
				vfs_presets.off_state(token)
				token = 0
			end
		end,
	}
end

-- Resets module-local subscriptions and cached state (for tests and manual cleanup).
function vfs_presets.reset()
	if internal_token ~= nil and vise ~= nil and vise.events ~= nil and type(vise.events.off) == "function" then
		pcall(vise.events.off, internal_token)
	end
	internal_token = nil
	cached_state = nil
	user_listeners = {}
	pending_requests = {}
	next_listener_id = 0
	next_request_seq = 0
end

return vfs_presets
