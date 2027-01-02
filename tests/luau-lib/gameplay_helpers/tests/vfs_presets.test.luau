--!strict
local T = require("vise_test")
local VfsPresets = require("vfs_presets")
local MenuBridge = require("menu_bridge")

local function make_state_payload(opts: {
	ok: boolean?,
	reason: string?,
	request_id: string?,
	hardcore_on: boolean?,
	conflicts: { any }?,
	error_msg: string?,
}?): { [string]: any }
	local cfg = opts or {}
	local hardcore_on = cfg.hardcore_on == true
	local stealth_on = not hardcore_on
	local conflict_list = cfg.conflicts or {}
	return {
		schema = "vise.vfs.state.v1",
		ok = if cfg.ok == nil then true else cfg.ok,
		reason = cfg.reason or "query",
		request_id = cfg.request_id,
		error = cfg.error_msg or "",
		generation = 3,
		rescan_pending = false,
		layer1 = {
			hook = "active",
			enabled = true,
			files = 4,
			mounts_count = 2,
			mounts = { "common", "platform" },
			total_bytes = 2048,
			lookups = 40,
			hits = 5,
			rewrites = 5,
			awc_banks = 0,
			case_collisions = 0,
			skipped_long_paths = 0,
			skipped_symlinks = 0,
		},
		layer2 = {
			hook = "deferred",
			enabled = true,
			files = 2,
			bound = 1,
			pending = 1,
			failed = 0,
			mount_intercepts = 0,
			addons = 1,
			late_replacements = 0,
			skipped_loaded = 0,
			stem_collisions = 0,
			anim_clip_dicts = 0,
			anim_network_defs = 0,
			anim_frame_filters = 0,
		},
		patches = {
			enabled = true,
			generation = 2,
			files_seen = 3,
			files_ok = 2,
			targets = 1,
			warnings = 0,
			errors = 0,
			skipped = 1,
			applied_targets = 1,
			binary_skips = 0,
			runtime_failures = 0,
			conflict_count = #conflict_list,
			conflicts = conflict_list,
			messages = {},
		},
		presets = {
			{
				id = "stealth-witness",
				title = "Stealth Witness",
				description = "Quiet ambient witnesses.",
				group = "wanted-witness",
				enabled = stealth_on,
				default_enabled = true,
				mod_relative = "patches/stealth-witness",
				patch_count = 1,
				patches = { "witness.vpatch.json" },
			},
			{
				id = "hardcore-police",
				title = "Hardcore Police",
				description = "Max heat response.",
				group = "wanted-witness",
				enabled = hardcore_on,
				default_enabled = false,
				mod_relative = "patches/hardcore-police",
				patch_count = 1,
				patches = { "police.vpatch.json" },
			},
			{
				id = "arcade-drift",
				title = "Arcade Drift",
				description = "Loose rear traction.",
				group = "",
				enabled = false,
				default_enabled = false,
				mod_relative = "patches/arcade-drift",
				patch_count = 1,
				patches = { "handling.vpatch.json" },
			},
		},
		counts = {
			overrides = 4,
			stream_files = 2,
			patches_ok = 2,
			patch_targets = 1,
			presets_total = 3,
			presets_enabled = 1,
			patch_conflicts = #conflict_list,
			override_collisions = 0,
			conflicts = #conflict_list,
			warnings = 0,
			errors = 0,
		},
	}
end

T.test("vfs_presets validates slugs, normalizes state, and inspects groups/conflicts", function()
	VfsPresets.reset()
	T.equal(VfsPresets.is_valid_id("hardcore-police"), true)
	T.equal(VfsPresets.is_valid_id("0_pack"), true)
	T.equal(VfsPresets.is_valid_id(""), false)
	T.equal(VfsPresets.is_valid_id("-bad"), false)
	T.equal(VfsPresets.is_valid_id("Upper"), false)
	T.equal(VfsPresets.is_valid_id("../escape"), false)

	T.equal(VfsPresets.normalize_state("not-a-table"), nil)
	T.equal(VfsPresets.normalize_state({ schema = "wrong" }), nil)

	local raw = make_state_payload({
		hardcore_on = true,
		conflicts = {
			{
				target = "common:/data/tune/wanted.meta",
				mod_a = "hardcore-police",
				mod_b = "other-law",
				field = "#text",
				path = "WitnessInformation/NumWitnesses",
				detail = "set_text",
			},
		},
	})
	local state = VfsPresets.normalize_state(raw)
	T.expect(state):to_be_truthy()
	assert(state ~= nil)

	T.equal(state.counts.overrides, 4)
	T.equal(state.counts.presets_total, 3)
	T.equal(VfsPresets.is_enabled(state, "hardcore-police"), true)
	T.equal(VfsPresets.is_enabled(state, "stealth-witness"), false)

	local group_items = VfsPresets.presets_in_group(state, "wanted-witness")
	T.equal(#group_items, 2)
	T.equal(group_items[1].id, "hardcore-police")
	T.equal(group_items[2].id, "stealth-witness")

	local active = VfsPresets.active_in_group(state, "wanted-witness")
	T.expect(active):to_be_truthy()
	assert(active ~= nil)
	T.equal(active.id, "hardcore-police")

	local by_mod = VfsPresets.conflicts_for(state, "hardcore-police")
	T.equal(#by_mod, 1)
	local by_target = VfsPresets.conflicts_for(state, "COMMON:/DATA/TUNE/WANTED.META")
	T.equal(#by_target, 1)
	T.equal(#VfsPresets.conflicts_for(state, "arcade-drift"), 0)

	local h = VfsPresets.health(state)
	T.equal(h.ok, true)
	T.equal(h.healthy, false)
	T.equal(h.conflicts, 1)
	T.expect(h.summary):to_contain("VFS WARN"):to_contain("1 conflict(s)")
end)

T.test("vfs_presets queries, toggles presets, triggers rescan, and binds menu_bridge", function()
	VfsPresets.reset()

	local seen_queries = 0
	local seen_rescans = 0
	local last_set: any = nil

	-- Simulate vise-vfs responding on the event bus.
	local q_tok = vise.events.on(VfsPresets.EVENTS.QUERY, function(req: any)
		seen_queries += 1
		vise.events.emit(
			VfsPresets.EVENTS.STATE,
			make_state_payload({ reason = "query", request_id = req and req.request_id, hardcore_on = false })
		)
	end)
	local p_tok = vise.events.on(VfsPresets.EVENTS.PRESET_SET, function(req: any)
		last_set = req
		vise.events.emit(
			VfsPresets.EVENTS.STATE,
			make_state_payload({
				reason = "preset_set",
				request_id = req and req.request_id,
				hardcore_on = req and req.id == "hardcore-police" and req.enabled == true,
			})
		)
	end)
	local r_tok = vise.events.on(VfsPresets.EVENTS.RESCAN, function(req: any)
		seen_rescans += 1
		vise.events.emit(
			VfsPresets.EVENTS.STATE,
			make_state_payload({ reason = "rescan", request_id = req and req.request_id, hardcore_on = true })
		)
	end)

	local broadcasts = 0
	local sub = VfsPresets.on_state(function(_st)
		broadcasts += 1
	end)
	T.expect(sub > 0):to_be_truthy()

	local query_reply: any = nil
	local q_ok, q_id = VfsPresets.query(function(st)
		query_reply = st
	end)
	T.equal(q_ok, true)
	T.expect(q_id):to_be_truthy()
	T.equal(seen_queries, 1)
	T.expect(query_reply):to_be_truthy()
	T.equal(VfsPresets.is_enabled("stealth-witness"), true)

	local bad_ok, bad_err = VfsPresets.set_preset("../bad", true)
	T.equal(bad_ok, false)
	T.expect(bad_err):to_contain("invalid preset id")

	local set_reply: any = nil
	local s_ok = VfsPresets.select_in_group("hardcore-police", function(st)
		set_reply = st
	end)
	T.equal(s_ok, true)
	T.expect(last_set):to_be_truthy()
	T.equal(last_set.id, "hardcore-police")
	T.equal(last_set.enabled, true)
	T.equal(last_set.rescan, true)
	T.expect(set_reply):to_be_truthy()
	T.equal(VfsPresets.is_enabled("hardcore-police"), true)
	T.equal(VfsPresets.is_enabled("stealth-witness"), false)

	local rescan_reply: any = nil
	local r_ok = VfsPresets.rescan(function(st)
		rescan_reply = st
	end)
	T.equal(r_ok, true)
	T.equal(seen_rescans, 1)
	T.expect(rescan_reply):to_be_truthy()
	T.equal(rescan_reply.reason, "rescan")

	-- MenuBridge binding auto-populates preset toggles and syncs state changes.
	local bridge = MenuBridge.new()
	local page = bridge:add_menu("police_overhaul_vfs", "Police Presets", "Live tuning presets")
	local binding = VfsPresets.bind_menu_page(page, {
		group = "wanted-witness",
		show_health = true,
		show_rescan = true,
	})
	T.equal(page:get_toggle("vfs_preset_hardcore-police"), true)
	T.equal(page:get_toggle("vfs_preset_stealth-witness"), false)
	binding.unbind()

	T.equal(VfsPresets.off_state(sub), true)
	T.expect(broadcasts >= 3):to_be_truthy()

	vise.events.off(q_tok)
	vise.events.off(p_tok)
	vise.events.off(r_tok)
	VfsPresets.reset()
end)
