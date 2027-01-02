--!strict
-- VISE HUD Widgets (`scripts/lib/hud_widgets.luau`)
-- Strictly double-buffered (tick -> render) HUD toolkit for GTA VI 1.0.2.1:
--   - 3D world-anchored labels, distance badges, and health/progress bars
--   - Off-screen directional screen-edge arrows (computed from gameplay camera
--     position & YXZ radian rotation so targets behind the camera still point accurately)
--   - 9-point screen-anchored HUD cards & meters
--   - Auto-pruning minimap blip groups (removes blips for destroyed entities &
--     auto-cleans on `vise.on_unload`)
--
-- THREADING GUARANTEE:
--   All native calls (`GRAPHICS::GET_SCREEN_COORD_FROM_WORLD_COORD`,
--   `CAMERA::GET_GAMEPLAY_CAM_*`, `ENTITY::*`, `MAP::*`) happen exclusively inside
--   `HudWidgets.tick(dt)` on `vise.on_tick`. `HudWidgets.render()` (wired to
--   `vise.ui.on_hud`) reads ONLY the atomically swapped immutable render snapshot
--   and calls ONLY `vise.ui.*` primitives — ZERO `vise.native` calls inside HUD!

local HudWidgets = {}

HudWidgets.hooks = {
    native = nil :: any, -- nil = live vise.native, false = offline, table = test stand-in
    ui = nil :: any,     -- nil = live vise.ui, table = test stand-in
}

export type Color = { number }

export type WorldAnchorSpec = {
    entity: string?,
    x: number?,
    y: number?,
    z: number?,
    offset_z: number?,
    label: string?,
    sublabel: string?,
    color: (Color | string)?,
    show_distance: boolean?,
    show_offscreen: boolean?,
    progress: number?,       -- optional 0..1 bar
    max_distance: number?,
    ttl: number?,            -- optional seconds before auto-prune
    auto_prune_dead: boolean?,
}

export type CardRow = {
    label: string,
    value: string?,
    color: (Color | string)?,
}

export type CardSpec = {
    anchor: string?, -- "top_left" | "top_center" | "top_right" | "center_left" | "center" | "center_right" | "bottom_left" | "bottom_center" | "bottom_right"
    offset_x: number?,
    offset_y: number?,
    margin: number?,
    width: number?,
    title: string?,
    subtitle: string?,
    rows: { CardRow }?,
    accent: (Color | string)?,
    bg: (Color | string)?,
    visible: boolean?,
}

export type MeterSpec = {
    anchor: string?,
    offset_x: number?,
    offset_y: number?,
    margin: number?,
    width: number?,
    height: number?,
    label: string?,
    value: number, -- 0..1 (or value/max if max given)
    max: number?,
    value_text: string?,
    color: (Color | string)?,
    bg: (Color | string)?,
    visible: boolean?,
}

export type BlipSpec = {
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

export type OffscreenResult = {
    sx: number,
    sy: number,
    angle: number,
    in_front: boolean,
}

type ProjectedAnchor = {
    id: string,
    label: string,
    sublabel: string?,
    sx: number,
    sy: number,
    on_screen: boolean,
    angle: number,
    dist: number?,
    progress: number?,
    color: Color,
}

type SnapshotCard = {
    id: string,
    anchor: string,
    offset_x: number,
    offset_y: number,
    margin: number,
    width: number,
    title: string?,
    subtitle: string?,
    rows: { { label: string, value: string?, color: Color } },
    accent: Color,
    bg: Color,
}

type SnapshotMeter = {
    id: string,
    anchor: string,
    offset_x: number,
    offset_y: number,
    margin: number,
    width: number,
    height: number,
    label: string?,
    ratio: number,
    value_text: string?,
    color: Color,
    bg: Color,
}

export type RenderSnapshot = {
    frame: number,
    anchors: { ProjectedAnchor },
    cards: { SnapshotCard },
    meters: { SnapshotMeter },
}

HudWidgets.COLORS = {
    white = { 1.0, 1.0, 1.0, 1.0 },
    black = { 0.0, 0.0, 0.0, 0.78 },
    panel = { 0.06, 0.07, 0.10, 0.80 },
    cyan = { 0.25, 0.90, 1.0, 1.0 },
    magenta = { 0.96, 0.32, 0.78, 1.0 },
    amber = { 1.0, 0.76, 0.22, 1.0 },
    green = { 0.28, 0.94, 0.50, 1.0 },
    red = { 1.0, 0.30, 0.32, 1.0 },
    blue = { 0.36, 0.62, 1.0, 1.0 },
    muted = { 0.72, 0.76, 0.84, 0.90 },
}

HudWidgets.ANCHORS = {
    TOP_LEFT = "top_left",
    TOP_CENTER = "top_center",
    TOP_RIGHT = "top_right",
    CENTER_LEFT = "center_left",
    CENTER = "center",
    CENTER_RIGHT = "center_right",
    BOTTOM_LEFT = "bottom_left",
    BOTTOM_CENTER = "bottom_center",
    BOTTOM_RIGHT = "bottom_right",
}

HudWidgets.BLIP_STYLE_WAYPOINT = 0xE29258C9

local EDGE_MARGIN_X = 0.055
local EDGE_MARGIN_Y = 0.075

-- Mutable tick-side state (never read directly from `render()`).
local enabled = true
local clock = 0.0
local frame_counter = 0
local world_anchors: { [string]: any } = {}
local world_anchor_order: { string } = {}
local cards_map: { [string]: any } = {}
local cards_order: { string } = {}
local meters_map: { [string]: any } = {}
local meters_order: { string } = {}
local blip_groups: { [string]: any } = {}
local blip_group_order: { string } = {}
local next_group_seq = 0
local unload_hooked = false

-- Reusable 8-byte projection buffers (tick thread only).
local proj_bx = buffer.create(8)
local proj_by = buffer.create(8)

-- Immutable render snapshot swapped atomically at the end of `HudWidgets.tick()`.
local render_snapshot: RenderSnapshot = {
    frame = 0,
    anchors = {},
    cards = {},
    meters = {},
}

-- ---------------------------------------------------------------------------
-- 1. Pure helpers (safe anywhere)
-- ---------------------------------------------------------------------------

local function is_finite(v: any): boolean
    return type(v) == "number" and v == v and v ~= math.huge and v ~= -math.huge
end

local function is_valid_handle(h: any): boolean
    if type(h) ~= "string" or #h ~= 16 then
        return false
    end
    for i = 1, 16 do
        if string.byte(h, i) ~= 0 then
            return true
        end
    end
    return false
end

local function resolve_color(c: any, fallback: Color): Color
    if type(c) == "string" then
        local named = (HudWidgets.COLORS :: { [string]: Color })[string.lower(c)]
        if named ~= nil then
            return named
        end
    elseif type(c) == "table" then
        local r, g, b = c[1], c[2], c[3]
        if is_finite(r) and is_finite(g) and is_finite(b) then
            local a = if is_finite(c[4]) then c[4] else 1.0
            return {
                math.clamp(r, 0.0, 1.0),
                math.clamp(g, 0.0, 1.0),
                math.clamp(b, 0.0, 1.0),
                math.clamp(a, 0.0, 1.0),
            }
        end
    end
    return fallback
end

local function remove_from_order(order: { string }, id: string)
    for i = #order, 1, -1 do
        if order[i] == id then
            table.remove(order, i)
            break
        end
    end
end

-- Computes normalized screen-edge position `(sx, sy)` and arrow rotation angle (radians)
-- from camera position + GTA VI YXZ radian rotation `(cam_rx, cam_rz)` to world point `(tx, ty, tz)`.
function HudWidgets.compute_offscreen_indicator(
    cam_x: number,
    cam_y: number,
    cam_z: number,
    cam_rx: number,
    cam_rz: number,
    tx: number,
    ty: number,
    tz: number,
    margin_x: number?,
    margin_y: number?
): OffscreenResult
    local mx = math.clamp(if is_finite(margin_x) then (margin_x :: number) else EDGE_MARGIN_X, 0.01, 0.45)
    local my = math.clamp(if is_finite(margin_y) then (margin_y :: number) else EDGE_MARGIN_Y, 0.01, 0.45)

    local dx = tx - cam_x
    local dy = ty - cam_y
    local dz = tz - cam_z

    local cos_rx = math.cos(cam_rx)
    local sin_rx = math.sin(cam_rx)
    local cos_rz = math.cos(cam_rz)
    local sin_rz = math.sin(cam_rz)

    -- Forward, right, and camera-local up unit vectors (RAGE heading: 0 = +Y, +pi/2 = -X).
    local fx = -sin_rz * cos_rx
    local fy = cos_rz * cos_rx
    local fz = sin_rx

    local rx_v = cos_rz
    local ry_v = sin_rz

    local ux = sin_rz * sin_rx
    local uy = -cos_rz * sin_rx
    local uz = cos_rx

    local dot_f = dx * fx + dy * fy + dz * fz
    local dot_r = dx * rx_v + dy * ry_v
    local dot_u = dx * ux + dy * uy + dz * uz

    -- Screen direction from center (0.5, 0.5): +X is right, +Y is down.
    local sx_dir = dot_r
    local sy_dir = -dot_u
    local mag = math.sqrt(sx_dir * sx_dir + sy_dir * sy_dir)
    if mag < 1e-5 then
        sx_dir = 0.0
        sy_dir = 1.0
    else
        sx_dir /= mag
        sy_dir /= mag
    end

    local half_w = 0.5 - mx
    local half_h = 0.5 - my
    local tx_edge = if math.abs(sx_dir) > 1e-5 then half_w / math.abs(sx_dir) else math.huge
    local ty_edge = if math.abs(sy_dir) > 1e-5 then half_h / math.abs(sy_dir) else math.huge
    local scale = math.min(tx_edge, ty_edge)

    local sx = math.clamp(0.5 + sx_dir * scale, mx, 1.0 - mx)
    local sy = math.clamp(0.5 + sy_dir * scale, my, 1.0 - my)
    local angle = math.atan2(sy_dir, sx_dir)

    return {
        sx = sx,
        sy = sy,
        angle = angle,
        in_front = dot_f > 0.0,
    }
end

-- Computes top-left pixel `(x, y)` for a widget of size `(w, h)` inside viewport `(vw, vh)`.
function HudWidgets.resolve_anchor_rect(
    anchor: string,
    vw: number,
    vh: number,
    w: number,
    h: number,
    offset_x: number?,
    offset_y: number?,
    margin: number?
): (number, number)
    local m = if is_finite(margin) then (margin :: number) else 24.0
    local ox = if is_finite(offset_x) then (offset_x :: number) else 0.0
    local oy = if is_finite(offset_y) then (offset_y :: number) else 0.0

    local x = m
    local y = m

    if anchor == "top_center" or anchor == "center" or anchor == "bottom_center" then
        x = (vw - w) * 0.5
    elseif anchor == "top_right" or anchor == "center_right" or anchor == "bottom_right" then
        x = vw - w - m
    end

    if anchor == "center_left" or anchor == "center" or anchor == "center_right" then
        y = (vh - h) * 0.5
    elseif anchor == "bottom_left" or anchor == "bottom_center" or anchor == "bottom_right" then
        y = vh - h - m
    end

    return x + ox, y + oy
end

-- ---------------------------------------------------------------------------
-- 2. Tick-thread native helpers (NEVER called from `render()`)
-- ---------------------------------------------------------------------------

local function get_native_api(): any
    if HudWidgets.hooks.native ~= nil then
        return if HudWidgets.hooks.native == false then nil else HudWidgets.hooks.native
    end
    local v: any = vise
    return if type(v) == "table" and type(v.native) == "table" then v.native else nil
end

local function native_ready(): boolean
    local api = get_native_api()
    if api == nil or type(api.call) ~= "function" then
        return false
    end
    if type(api.available) == "function" then
        local ok, avail = pcall(api.available)
        return ok and avail == true
    end
    return true
end

local function ncall(name: string, sig: string, ...: any): (boolean, ...any)
    if not native_ready() then
        return false
    end
    local api = get_native_api()
    return pcall(api.call, name, sig, ...)
end

local function project_world_to_screen(x: number, y: number, z: number): (boolean, number, number)
    local ok, on = ncall("GRAPHICS::GET_SCREEN_COORD_FROM_WORLD_COORD", "v3,buf,buf->b", x, y, z, proj_bx, proj_by)
    if not ok or on ~= true then
        return false, 0.0, 0.0
    end
    local sx = buffer.readf32(proj_bx, 0)
    local sy = buffer.readf32(proj_by, 0)
    if not (is_finite(sx) and is_finite(sy)) then
        return false, 0.0, 0.0
    end
    return true, sx, sy
end

local function remove_blip_native(blip_id: number): boolean
    if not native_ready() then
        return false
    end
    local b = buffer.create(4)
    buffer.writei32(b, 0, blip_id)
    local ok = ncall("MAP::REMOVE_BLIP", "buf->", b)
    if not ok then
        return false
    end
    return buffer.readi32(b, 0) == 0
end

local function apply_blip_visuals(blip_id: number, spec: BlipSpec)
    if spec.sprite ~= nil and is_finite(spec.sprite) then
        ncall("MAP::SET_BLIP_SPRITE", "i32,u32,b->", blip_id, math.floor(spec.sprite), true)
    end
    if spec.color ~= nil and is_finite(spec.color) then
        ncall("MAP::_BLIP_OVERRIDE_COLOUR", "i32,b,u32->b", blip_id, true, math.floor(spec.color))
    end
    if spec.scale ~= nil and is_finite(spec.scale) and (spec.scale :: number) > 0.0 then
        ncall("HUD::SET_BLIP_SCALE", "i32,f32->b", blip_id, spec.scale)
    end
end

-- ---------------------------------------------------------------------------
-- 3. Auto-pruning Blip Groups
-- ---------------------------------------------------------------------------

local BlipGroupMethods = {}
BlipGroupMethods.__index = BlipGroupMethods

function BlipGroupMethods:add_coord(key: string, x: number, y: number, z: number, spec: BlipSpec?): number?
    if not (is_finite(x) and is_finite(y) and is_finite(z)) then
        return nil
    end
    self:remove(key)
    local s: BlipSpec = spec or {}
    local style = if s.style ~= nil and is_finite(s.style) then math.floor(s.style) else HudWidgets.BLIP_STYLE_WAYPOINT
    local ok, id = ncall("MAP::BLIP_ADD_FOR_COORDS", "u32,v3->i32", style, x, y, z)
    if not ok or type(id) ~= "number" or id == 0 then
        return nil
    end
    apply_blip_visuals(id, s)
    local expires: number? = if s.ttl ~= nil and is_finite(s.ttl) and (s.ttl :: number) > 0
        then clock + (s.ttl :: number)
        else nil
    self._entries[key] = {
        id = id,
        entity = nil,
        expires = expires,
        auto_prune_dead = false,
    }
    return id
end

function BlipGroupMethods:add_entity(key: string, entity: string, spec: BlipSpec?): number?
    if not is_valid_handle(entity) then
        return nil
    end
    self:remove(key)
    local s: BlipSpec = spec or {}
    local style = if s.style ~= nil and is_finite(s.style) then math.floor(s.style) else HudWidgets.BLIP_STYLE_WAYPOINT
    local ok, id = ncall(
        "MAP::BLIP_ADD_FOR_ENTITY",
        "u32,h,u32,i32,v3,b->i32",
        style,
        entity,
        0,
        0,
        0.0,
        0.0,
        0.0,
        false
    )
    if not ok or type(id) ~= "number" or id == 0 then
        return nil
    end
    apply_blip_visuals(id, s)
    local expires: number? = if s.ttl ~= nil and is_finite(s.ttl) and (s.ttl :: number) > 0
        then clock + (s.ttl :: number)
        else nil
    self._entries[key] = {
        id = id,
        entity = entity,
        expires = expires,
        auto_prune_dead = s.auto_prune_dead ~= false,
    }
    return id
end

function BlipGroupMethods:remove(key: string): boolean
    local entry = self._entries[key]
    if entry == nil then
        return false
    end
    remove_blip_native(entry.id)
    self._entries[key] = nil
    return true
end

function BlipGroupMethods:count(): number
    local n = 0
    for _ in pairs(self._entries) do
        n += 1
    end
    return n
end

function BlipGroupMethods:prune(): number
    local pruned = 0
    local to_remove: { string } = {}
    for key, entry in pairs(self._entries) do
        local drop = false
        if entry.expires ~= nil and entry.expires <= clock then
            drop = true
        elseif entry.entity ~= nil then
            local ok_e, exists = ncall("ENTITY::DOES_ENTITY_EXIST", "h->b", entry.entity)
            if not ok_e or exists ~= true then
                drop = true
            elseif entry.auto_prune_dead then
                local ok_d, dead = ncall("ENTITY::IS_ENTITY_DEAD", "h,b->b", entry.entity, false)
                if ok_d and dead == true then
                    drop = true
                end
            end
        end
        if drop then
            table.insert(to_remove, key)
        end
    end
    for _, key in ipairs(to_remove) do
        if self:remove(key) then
            pruned += 1
        end
    end
    return pruned
end

function BlipGroupMethods:clear(): number
    local removed = 0
    local keys: { string } = {}
    for key in pairs(self._entries) do
        table.insert(keys, key)
    end
    for _, key in ipairs(keys) do
        if self:remove(key) then
            removed += 1
        end
    end
    return removed
end

local function ensure_unload_cleanup()
    if unload_hooked then
        return
    end
    local v: any = vise
    if type(v) == "table" and type(v.on_unload) == "function" then
        local ok = pcall(v.on_unload, function()
            HudWidgets.cleanup()
        end)
        if ok then
            unload_hooked = true
        end
    end
end

function HudWidgets.create_blip_group(group_id: string?): any
    local gid = group_id
    if type(gid) ~= "string" or #gid == 0 then
        next_group_seq += 1
        gid = "blips_" .. tostring(next_group_seq)
    end
    if blip_groups[gid :: string] ~= nil then
        blip_groups[gid :: string]:clear()
        remove_from_order(blip_group_order, gid :: string)
    end
    local group = setmetatable({
        id = gid,
        _entries = {} :: { [string]: any },
    }, BlipGroupMethods)
    blip_groups[gid :: string] = group
    table.insert(blip_group_order, gid :: string)
    ensure_unload_cleanup()
    return group
end

function HudWidgets.get_blip_group(group_id: string): any?
    return blip_groups[group_id]
end

function HudWidgets.remove_blip_group(group_id: string): boolean
    local g = blip_groups[group_id]
    if g == nil then
        return false
    end
    g:clear()
    blip_groups[group_id] = nil
    remove_from_order(blip_group_order, group_id)
    return true
end

-- ---------------------------------------------------------------------------
-- 4. Widget registration API (World Anchors, Cards, Meters)
-- ---------------------------------------------------------------------------

function HudWidgets.set_enabled(on: boolean)
    enabled = on == true
end

function HudWidgets.is_enabled(): boolean
    return enabled
end

function HudWidgets.set_world_anchor(id: string, spec: WorldAnchorSpec)
    if type(id) ~= "string" or #id == 0 or type(spec) ~= "table" then
        error("hud_widgets: set_world_anchor expects non-empty string id and spec table")
    end
    if world_anchors[id] == nil then
        table.insert(world_anchor_order, id)
    end
    local expires: number? = if spec.ttl ~= nil and is_finite(spec.ttl) and (spec.ttl :: number) > 0
        then clock + (spec.ttl :: number)
        else nil
    world_anchors[id] = {
        id = id,
        entity = spec.entity,
        x = spec.x,
        y = spec.y,
        z = spec.z,
        offset_z = if is_finite(spec.offset_z) then (spec.offset_z :: number) else 0.0,
        label = tostring(spec.label or ""),
        sublabel = if spec.sublabel ~= nil then tostring(spec.sublabel) else nil,
        color = resolve_color(spec.color, HudWidgets.COLORS.cyan),
        show_distance = spec.show_distance ~= false,
        show_offscreen = spec.show_offscreen == true,
        progress = if is_finite(spec.progress) then math.clamp(spec.progress :: number, 0.0, 1.0) else nil,
        max_distance = if is_finite(spec.max_distance) and (spec.max_distance :: number) > 0
            then spec.max_distance
            else nil,
        expires = expires,
        auto_prune_dead = spec.auto_prune_dead == true,
    }
end

function HudWidgets.remove_world_anchor(id: string): boolean
    if world_anchors[id] == nil then
        return false
    end
    world_anchors[id] = nil
    remove_from_order(world_anchor_order, id)
    return true
end

function HudWidgets.clear_world_anchors()
    table.clear(world_anchors)
    table.clear(world_anchor_order)
end

function HudWidgets.set_card(id: string, spec: CardSpec)
    if type(id) ~= "string" or #id == 0 or type(spec) ~= "table" then
        error("hud_widgets: set_card expects non-empty string id and spec table")
    end
    if cards_map[id] == nil then
        table.insert(cards_order, id)
    end
    local rows: { { label: string, value: string?, color: Color } } = {}
    if type(spec.rows) == "table" then
        for _, r in ipairs(spec.rows) do
            table.insert(rows, {
                label = tostring(r.label or ""),
                value = if r.value ~= nil then tostring(r.value) else nil,
                color = resolve_color(r.color, HudWidgets.COLORS.white),
            })
        end
    end
    cards_map[id] = {
        id = id,
        anchor = tostring(spec.anchor or HudWidgets.ANCHORS.TOP_RIGHT),
        offset_x = if is_finite(spec.offset_x) then (spec.offset_x :: number) else 0.0,
        offset_y = if is_finite(spec.offset_y) then (spec.offset_y :: number) else 0.0,
        margin = if is_finite(spec.margin) then (spec.margin :: number) else 24.0,
        width = if is_finite(spec.width) and (spec.width :: number) >= 80 then (spec.width :: number) else 240.0,
        title = if spec.title ~= nil then tostring(spec.title) else nil,
        subtitle = if spec.subtitle ~= nil then tostring(spec.subtitle) else nil,
        rows = rows,
        accent = resolve_color(spec.accent, HudWidgets.COLORS.cyan),
        bg = resolve_color(spec.bg, HudWidgets.COLORS.panel),
        visible = spec.visible ~= false,
    }
end

function HudWidgets.remove_card(id: string): boolean
    if cards_map[id] == nil then
        return false
    end
    cards_map[id] = nil
    remove_from_order(cards_order, id)
    return true
end

function HudWidgets.clear_cards()
    table.clear(cards_map)
    table.clear(cards_order)
end

function HudWidgets.set_meter(id: string, spec: MeterSpec)
    if type(id) ~= "string" or #id == 0 or type(spec) ~= "table" then
        error("hud_widgets: set_meter expects non-empty string id and spec table")
    end
    if meters_map[id] == nil then
        table.insert(meters_order, id)
    end
    local max_v = if is_finite(spec.max) and (spec.max :: number) > 0 then (spec.max :: number) else 1.0
    local raw_v = if is_finite(spec.value) then spec.value else 0.0
    local ratio = math.clamp(raw_v / max_v, 0.0, 1.0)
    meters_map[id] = {
        id = id,
        anchor = tostring(spec.anchor or HudWidgets.ANCHORS.BOTTOM_RIGHT),
        offset_x = if is_finite(spec.offset_x) then (spec.offset_x :: number) else 0.0,
        offset_y = if is_finite(spec.offset_y) then (spec.offset_y :: number) else 0.0,
        margin = if is_finite(spec.margin) then (spec.margin :: number) else 24.0,
        width = if is_finite(spec.width) and (spec.width :: number) >= 60 then (spec.width :: number) else 200.0,
        height = if is_finite(spec.height) and (spec.height :: number) >= 6 then (spec.height :: number) else 14.0,
        label = if spec.label ~= nil then tostring(spec.label) else nil,
        ratio = ratio,
        value_text = if spec.value_text ~= nil then tostring(spec.value_text) else nil,
        color = resolve_color(spec.color, HudWidgets.COLORS.green),
        bg = resolve_color(spec.bg, HudWidgets.COLORS.panel),
        visible = spec.visible ~= false,
    }
end

function HudWidgets.remove_meter(id: string): boolean
    if meters_map[id] == nil then
        return false
    end
    meters_map[id] = nil
    remove_from_order(meters_order, id)
    return true
end

function HudWidgets.clear_meters()
    table.clear(meters_map)
    table.clear(meters_order)
end

function HudWidgets.get_snapshot(): RenderSnapshot
    return render_snapshot
end

-- ---------------------------------------------------------------------------
-- 5. Tick pass (all native calls live here; swaps immutable snapshot)
-- ---------------------------------------------------------------------------

function HudWidgets.tick(dt: number?)
    local delta = if is_finite(dt) and (dt :: number) > 0 then (dt :: number) else 0.0
    clock += delta
    frame_counter += 1

    -- Auto-prune blip groups every tick.
    for _, gid in ipairs(blip_group_order) do
        local grp = blip_groups[gid]
        if grp ~= nil then
            grp:prune()
        end
    end

    if not enabled then
        render_snapshot = {
            frame = frame_counter,
            anchors = {},
            cards = {},
            meters = {},
        }
        return
    end

    -- Snapshot camera once per tick when world anchors exist.
    local have_cam = false
    local cam_x, cam_y, cam_z = 0.0, 0.0, 0.0
    local cam_rx, cam_rz = 0.0, 0.0
    if #world_anchor_order > 0 and native_ready() then
        local ok_cc, cx, cy, cz = ncall("CAMERA::GET_GAMEPLAY_CAM_COORD", "->v3")
        local ok_cr, rx, _ry, rz = ncall("CAMERA::GET_GAMEPLAY_CAM_ROT", "i32->v3", 2)
        if ok_cc and is_finite(cx) and is_finite(cy) and is_finite(cz) then
            cam_x, cam_y, cam_z = cx, cy, cz
            if ok_cr and is_finite(rx) and is_finite(rz) then
                cam_rx, cam_rz = rx, rz
            end
            have_cam = true
        end
    end

    -- Project world anchors & prune expired / destroyed entities.
    local next_anchors: { ProjectedAnchor } = {}
    local stale_ids: { string } = {}
    for _, id in ipairs(world_anchor_order) do
        local a = world_anchors[id]
        if a ~= nil then
            if a.expires ~= nil and a.expires <= clock then
                table.insert(stale_ids, id)
            else
                local wx: number? = a.x
                local wy: number? = a.y
                local wz: number? = a.z
                local alive = true
                if a.entity ~= nil then
                    if not is_valid_handle(a.entity) then
                        alive = false
                    else
                        local ok_e, exists = ncall("ENTITY::DOES_ENTITY_EXIST", "h->b", a.entity)
                        if not ok_e or exists ~= true then
                            alive = false
                        elseif a.auto_prune_dead then
                            local ok_d, dead = ncall("ENTITY::IS_ENTITY_DEAD", "h,b->b", a.entity, false)
                            if ok_d and dead == true then
                                alive = false
                            end
                        end
                        if alive then
                            local ok_c, ex, ey, ez = ncall("ENTITY::GET_ENTITY_COORDS", "h,b->v3", a.entity, true)
                            if ok_c and is_finite(ex) and is_finite(ey) and is_finite(ez) then
                                wx, wy, wz = ex, ey, ez
                            else
                                alive = false
                            end
                        end
                    end
                    if not alive then
                        table.insert(stale_ids, id)
                    end
                end

                if alive and is_finite(wx) and is_finite(wy) and is_finite(wz) then
                    local tx = wx :: number
                    local ty = wy :: number
                    local tz = (wz :: number) + a.offset_z

                    local dist: number? = nil
                    if have_cam then
                        local ddx = tx - cam_x
                        local ddy = ty - cam_y
                        local ddz = tz - cam_z
                        dist = math.sqrt(ddx * ddx + ddy * ddy + ddz * ddz)
                    end

                    if a.max_distance == nil or dist == nil or dist <= a.max_distance then
                        local on_screen, sx, sy = project_world_to_screen(tx, ty, tz)
                        if on_screen and sx >= 0.0 and sx <= 1.0 and sy >= 0.0 and sy <= 1.0 then
                            table.insert(next_anchors, {
                                id = a.id,
                                label = a.label,
                                sublabel = a.sublabel,
                                sx = sx,
                                sy = sy,
                                on_screen = true,
                                angle = 0.0,
                                dist = if a.show_distance then dist else nil,
                                progress = a.progress,
                                color = a.color,
                            })
                        elseif a.show_offscreen and have_cam then
                            local ind = HudWidgets.compute_offscreen_indicator(
                                cam_x, cam_y, cam_z, cam_rx, cam_rz, tx, ty, tz
                            )
                            table.insert(next_anchors, {
                                id = a.id,
                                label = a.label,
                                sublabel = a.sublabel,
                                sx = ind.sx,
                                sy = ind.sy,
                                on_screen = false,
                                angle = ind.angle,
                                dist = if a.show_distance then dist else nil,
                                progress = a.progress,
                                color = a.color,
                            })
                        end
                    end
                end
            end
        end
    end

    for _, id in ipairs(stale_ids) do
        world_anchors[id] = nil
        remove_from_order(world_anchor_order, id)
    end

    -- Snapshot visible HUD cards (immutable copies).
    local next_cards: { SnapshotCard } = {}
    for _, id in ipairs(cards_order) do
        local c = cards_map[id]
        if c ~= nil and c.visible then
            local rows_copy: { { label: string, value: string?, color: Color } } = {}
            for i, r in ipairs(c.rows) do
                rows_copy[i] = { label = r.label, value = r.value, color = r.color }
            end
            table.insert(next_cards, {
                id = c.id,
                anchor = c.anchor,
                offset_x = c.offset_x,
                offset_y = c.offset_y,
                margin = c.margin,
                width = c.width,
                title = c.title,
                subtitle = c.subtitle,
                rows = rows_copy,
                accent = c.accent,
                bg = c.bg,
            })
        end
    end

    -- Snapshot visible HUD meters.
    local next_meters: { SnapshotMeter } = {}
    for _, id in ipairs(meters_order) do
        local m = meters_map[id]
        if m ~= nil and m.visible then
            table.insert(next_meters, {
                id = m.id,
                anchor = m.anchor,
                offset_x = m.offset_x,
                offset_y = m.offset_y,
                margin = m.margin,
                width = m.width,
                height = m.height,
                label = m.label,
                ratio = m.ratio,
                value_text = m.value_text,
                color = m.color,
                bg = m.bg,
            })
        end
    end

    -- Atomic double-buffer swap consumed by `render()` on the UI thread.
    render_snapshot = {
        frame = frame_counter,
        anchors = next_anchors,
        cards = next_cards,
        meters = next_meters,
    }
end

-- ---------------------------------------------------------------------------
-- 6. Render pass (STRICTLY zero native calls; uses only `vise.ui.*`)
-- ---------------------------------------------------------------------------

local function get_ui_api(): any
    if HudWidgets.hooks.ui ~= nil then
        return if HudWidgets.hooks.ui == false then nil else HudWidgets.hooks.ui
    end
    local v: any = vise
    return if type(v) == "table" and type(v.ui) == "table" then v.ui else nil
end

local function measure_ui_text(ui: any, text: string): (number, number)
    if type(ui.measure_text) == "function" then
        local ok, tw, th = pcall(ui.measure_text, text)
        if ok and is_finite(tw) and tw > 0 and is_finite(th) and th > 0 then
            return tw, th
        end
    end
    return #text * 7.5, 15.0
end

local function format_distance(dist: number): string
    if dist >= 1000.0 then
        return string.format("%.1f km", dist / 1000.0)
    end
    return string.format("%.0f m", dist)
end

function HudWidgets.render()
    if not enabled then
        return
    end
    local ui = get_ui_api()
    if ui == nil or type(ui.viewport_size) ~= "function" then
        return
    end
    local vw, vh = ui.viewport_size()
    if not (is_finite(vw) and is_finite(vh) and vw > 0 and vh > 0) then
        return
    end

    local snap = render_snapshot

    -- 1. Render projected 3D world anchors & off-screen directional edge arrows.
    for _, a in ipairs(snap.anchors) do
        local px = a.sx * vw
        local py = a.sy * vh
        local c = a.color

        if a.on_screen then
            local caption = a.label
            if a.dist ~= nil then
                local dstr = format_distance(a.dist)
                caption = if caption ~= "" then (caption .. " (" .. dstr .. ")") else dstr
            end
            if caption ~= "" then
                local tw, th = measure_ui_text(ui, caption)
                local bar_h = if a.progress ~= nil then 8.0 else 0.0
                local sub_h = if a.sublabel ~= nil and a.sublabel ~= "" then 16.0 else 0.0
                local box_w = math.max(tw + 14.0, if a.progress ~= nil then 88.0 else 0.0)
                local box_h = th + 8.0 + sub_h + bar_h
                local bx = px - box_w * 0.5
                local by = py - box_h * 0.5

                ui.draw_rect(bx, by, box_w, box_h, 0.05, 0.06, 0.09, 0.74, 4.0)
                if type(ui.draw_rect_outline) == "function" then
                    ui.draw_rect_outline(bx, by, box_w, box_h, c[1], c[2], c[3], c[4] * 0.85, 4.0, 1.0)
                end
                ui.draw_text(bx + (box_w - tw) * 0.5, by + 4.0, caption, c[1], c[2], c[3], c[4])
                if a.sublabel ~= nil and a.sublabel ~= "" then
                    local sw = select(1, measure_ui_text(ui, a.sublabel))
                    ui.draw_text(bx + (box_w - sw) * 0.5, by + th + 5.0, a.sublabel, 0.80, 0.84, 0.90, 0.92)
                end
                if a.progress ~= nil then
                    local prog_y = by + box_h - 7.0
                    local prog_w = box_w - 12.0
                    ui.draw_rect(bx + 6.0, prog_y, prog_w, 4.0, 1.0, 1.0, 1.0, 0.16, 2.0)
                    ui.draw_rect(bx + 6.0, prog_y, prog_w * a.progress, 4.0, c[1], c[2], c[3], c[4], 2.0)
                end
            else
                -- Minimal diamond marker when no label text was set.
                local r = 5.0
                ui.draw_line(px, py - r, px + r, py, c[1], c[2], c[3], c[4], 2.0)
                ui.draw_line(px + r, py, px, py + r, c[1], c[2], c[3], c[4], 2.0)
                ui.draw_line(px, py + r, px - r, py, c[1], c[2], c[3], c[4], 2.0)
                ui.draw_line(px - r, py, px, py - r, c[1], c[2], c[3], c[4], 2.0)
            end
        else
            -- Off-screen directional chevron arrow pointing along `a.angle`.
            local ca = math.cos(a.angle)
            local sa = math.sin(a.angle)
            local tip_x = px + ca * 11.0
            local tip_y = py + sa * 11.0
            local back_x = px - ca * 7.0
            local back_y = py - sa * 7.0
            local wing_x = -sa * 7.0
            local wing_y = ca * 7.0

            ui.draw_line(back_x + wing_x, back_y + wing_y, tip_x, tip_y, c[1], c[2], c[3], c[4], 2.5)
            ui.draw_line(back_x - wing_x, back_y - wing_y, tip_x, tip_y, c[1], c[2], c[3], c[4], 2.5)
            ui.draw_line(back_x + wing_x, back_y + wing_y, back_x - wing_x, back_y - wing_y, c[1], c[2], c[3], c[4] * 0.65, 1.5)

            local badge = if a.dist ~= nil then format_distance(a.dist) else a.label
            if badge ~= "" then
                local tw, th = measure_ui_text(ui, badge)
                local lx = px - ca * 24.0 - tw * 0.5
                local ly = py - sa * 20.0 - th * 0.5
                ui.draw_rect(lx - 4.0, ly - 2.0, tw + 8.0, th + 4.0, 0.05, 0.06, 0.09, 0.72, 3.0)
                ui.draw_text(lx, ly, badge, c[1], c[2], c[3], c[4])
            end
        end
    end

    -- 2. Render screen-anchored HUD cards.
    for _, card in ipairs(snap.cards) do
        local pad = 10.0
        local line_h = 18.0
        local total_h = pad * 2.0
        if card.title ~= nil and card.title ~= "" then
            total_h += 22.0
        end
        if card.subtitle ~= nil and card.subtitle ~= "" then
            total_h += 16.0
        end
        total_h += #card.rows * line_h

        local x, y = HudWidgets.resolve_anchor_rect(
            card.anchor, vw, vh, card.width, total_h, card.offset_x, card.offset_y, card.margin
        )
        local bg = card.bg
        local acc = card.accent

        ui.draw_rect(x, y, card.width, total_h, bg[1], bg[2], bg[3], bg[4], 6.0)
        ui.draw_rect(x, y, 3.0, total_h, acc[1], acc[2], acc[3], acc[4], 2.0)
        if type(ui.draw_rect_outline) == "function" then
            ui.draw_rect_outline(x, y, card.width, total_h, acc[1], acc[2], acc[3], acc[4] * 0.35, 6.0, 1.0)
        end

        local cy = y + pad
        if card.title ~= nil and card.title ~= "" then
            ui.draw_text(x + pad + 2.0, cy, card.title, acc[1], acc[2], acc[3], acc[4])
            cy += 22.0
        end
        if card.subtitle ~= nil and card.subtitle ~= "" then
            ui.draw_text(x + pad + 2.0, cy, card.subtitle, 0.75, 0.80, 0.88, 0.90)
            cy += 16.0
        end
        for _, row in ipairs(card.rows) do
            ui.draw_text(x + pad + 2.0, cy, row.label, 0.82, 0.85, 0.90, 0.95)
            if row.value ~= nil then
                local rw = select(1, measure_ui_text(ui, row.value))
                local rc = row.color
                ui.draw_text(x + card.width - pad - rw, cy, row.value, rc[1], rc[2], rc[3], rc[4])
            end
            cy += line_h
        end
    end

    -- 3. Render screen-anchored HUD meters.
    for _, m in ipairs(snap.meters) do
        local has_header = (m.label ~= nil and m.label ~= "") or (m.value_text ~= nil and m.value_text ~= "")
        local pad = 8.0
        local header_h = if has_header then 18.0 else 0.0
        local total_h = pad * 2.0 + header_h + m.height
        local x, y = HudWidgets.resolve_anchor_rect(
            m.anchor, vw, vh, m.width, total_h, m.offset_x, m.offset_y, m.margin
        )
        local bg = m.bg
        local col = m.color

        ui.draw_rect(x, y, m.width, total_h, bg[1], bg[2], bg[3], bg[4], 5.0)
        if has_header then
            if m.label ~= nil and m.label ~= "" then
                ui.draw_text(x + pad, y + pad - 1.0, m.label, 0.92, 0.94, 0.98, 0.96)
            end
            if m.value_text ~= nil and m.value_text ~= "" then
                local vw_txt = select(1, measure_ui_text(ui, m.value_text))
                ui.draw_text(x + m.width - pad - vw_txt, y + pad - 1.0, m.value_text, col[1], col[2], col[3], col[4])
            end
        end
        local bar_x = x + pad
        local bar_y = y + pad + header_h
        local bar_w = m.width - pad * 2.0
        ui.draw_rect(bar_x, bar_y, bar_w, m.height, 1.0, 1.0, 1.0, 0.14, 3.0)
        if m.ratio > 0.0 then
            ui.draw_rect(bar_x, bar_y, bar_w * m.ratio, m.height, col[1], col[2], col[3], col[4], 3.0)
        end
    end
end

function HudWidgets.clear_all()
    HudWidgets.clear_world_anchors()
    HudWidgets.clear_cards()
    HudWidgets.clear_meters()
    render_snapshot = {
        frame = frame_counter,
        anchors = {},
        cards = {},
        meters = {},
    }
end

function HudWidgets.cleanup(): number
    local removed_blips = 0
    local gids: { string } = {}
    for _, gid in ipairs(blip_group_order) do
        table.insert(gids, gid)
    end
    for _, gid in ipairs(gids) do
        local g = blip_groups[gid]
        if g ~= nil then
            removed_blips += g:clear()
        end
        blip_groups[gid] = nil
    end
    table.clear(blip_group_order)
    HudWidgets.clear_all()
    return removed_blips
end

-- Auto-wire tick and HUD callbacks when required during normal script init
-- (safe no-op if required offline or outside script init).
do
    local v: any = vise
    if type(v) == "table" then
        if type(v.on_tick) == "function" then
            pcall(v.on_tick, function(dt: number)
                HudWidgets.tick(dt)
            end)
        end
        if type(v.ui) == "table" and type(v.ui.on_hud) == "function" then
            pcall(v.ui.on_hud, function()
                HudWidgets.render()
            end)
        end
    end
end

return HudWidgets
