--!strict
-- VISE Declarative Mod Settings (`scripts/lib/mod_settings.luau`)
-- Schema-validated mod settings deeply integrated with VISE's platform subsystems:
--   - Atomic `vise.storage` OR playthrough-scoped `vise.gameui.save_get`/`save_set`
--     (`save_blob`, auto-rehydrated on `"vise.save.loaded"` & `"vise.save.new_game"`)
--   - Live hot-reload survival via `vise.state`
--   - Dual UI sync: Native Settings Pages (`vise.gameui.settings_page`) AND
--     `vise-menu` rich-row JSON bridge (`toggle`, `int`, `float`, `list`, `action`,
--     `header`, `info`)
--   - Reactive `on_change` callbacks + cross-mod `"vise.settings.changed"` event bus
--
-- Safe to require and call `ModSettings.define(...)` at script load time (zero
-- native calls at load time; deferred save_blob writes flush on first tick).

local ModSettings = {}

ModSettings.hooks = {
    storage = nil :: any,
    state = nil :: any,
    events = nil :: any,
    menu = nil :: any,
    gameui = nil :: any,
}

export type VisibilityRule = {
    key: string,
    equals: any?,
    min: number?,
    max: number?,
}

export type ListOptionEntry = string | {
    value: any,
    label: string,
}

export type FieldSpec = {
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
    options: { ListOptionEntry }?,
    text: string?,
    on_action: (() -> ())?,
    visible_when: VisibilityRule?,
    validate: ((value: any) -> (boolean, any?))?,
}

export type TabSpec = {
    label: string,
    sections: {
        {
            label: string,
            fields: { FieldSpec },
        }
    }?,
    fields: { FieldSpec }?,
}

export type ModSettingsSpec = {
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
    fields: { FieldSpec }?,
    tabs: { TabSpec }?,
}

export type MenuCommand = {
    session: string?,
    seq: number,
    menu_id: string,
    item_id: string,
    type: string,
    value: any,
}

type NormalizedOption = {
    value: any,
    label: string,
}

type NormalizedField = {
    key: string,
    kind: string, -- "bool" | "int" | "float" | "list" | "action" | "header" | "info"
    label: string,
    help: string,
    tab: string,
    section: string,
    default: any,
    min: number,
    max: number,
    step: number,
    options: { NormalizedOption },
    text: string,
    on_action: (() -> ())?,
    visible_when: VisibilityRule?,
    validate: ((value: any) -> (boolean, any?))?,
}

local MAX_JSON_DEPTH = 12
local MAX_LIST_OPTIONS = 64
local DEFAULT_TAB = "Settings"
local DEFAULT_SECTION = "General"
local SETTINGS_CHANGED_EVENT = "vise.settings.changed"

local stores_by_id: { [string]: any } = {}
local stores_order: { any } = {}

-- ---------------------------------------------------------------------------
-- 1. Host accessors (supports live `vise.*` and offline test hooks)
-- ---------------------------------------------------------------------------

local function get_storage(): any
    if ModSettings.hooks.storage ~= nil then
        return if ModSettings.hooks.storage == false then nil else ModSettings.hooks.storage
    end
    local v: any = vise
    return if type(v) == "table" and type(v.storage) == "table" then v.storage else nil
end

local function get_state_table(): { [string]: any }?
    if ModSettings.hooks.state ~= nil then
        return if ModSettings.hooks.state == false then nil else ModSettings.hooks.state
    end
    local v: any = vise
    return if type(v) == "table" and type(v.state) == "table" then v.state else nil
end

local function get_events(): any
    if ModSettings.hooks.events ~= nil then
        return if ModSettings.hooks.events == false then nil else ModSettings.hooks.events
    end
    local v: any = vise
    return if type(v) == "table" and type(v.events) == "table" then v.events else nil
end

local function get_menu(): any
    if ModSettings.hooks.menu ~= nil then
        return if ModSettings.hooks.menu == false then nil else ModSettings.hooks.menu
    end
    local v: any = vise
    return if type(v) == "table" and type(v.menu) == "table" then v.menu else nil
end

local function get_gameui(): any
    if ModSettings.hooks.gameui ~= nil then
        return if ModSettings.hooks.gameui == false then nil else ModSettings.hooks.gameui
    end
    local v: any = vise
    return if type(v) == "table" and type(v.gameui) == "table" then v.gameui else nil
end

local function get_settings_page_api(): any
    local gui = get_gameui()
    if type(gui) == "table" and type(gui.settings_page) == "table" then
        return gui.settings_page
    end
    return nil
end

local function is_finite(n: any): boolean
    return type(n) == "number" and n == n and n ~= math.huge and n ~= -math.huge
end

-- ---------------------------------------------------------------------------
-- 2. Sanitization & JSON utilities
-- ---------------------------------------------------------------------------

function ModSettings.sanitize_id(raw: string): string
    local out: { string } = {}
    local count = 0
    for i = 1, #raw do
        local b = string.byte(raw, i)
        local is_alnum = (b >= 48 and b <= 57) or (b >= 65 and b <= 90) or (b >= 97 and b <= 122)
        if is_alnum or b == 95 or b == 45 or b == 46 then
            count += 1
            out[count] = string.char(b)
            if count >= 64 then
                break
            end
        end
    end
    return table.concat(out)
end

function ModSettings.sanitize_text(raw: string, max_len: number?): string
    local cap = max_len or 240
    local out: { string } = {}
    local count = 0
    for i = 1, #raw do
        local b = string.byte(raw, i)
        if b >= 0x20 and b ~= 0x7F then
            local width = if b >= 240 then 4 elseif b >= 224 then 3 elseif b >= 192 then 2 else 1
            if count + width > cap then
                break
            end
            count += 1
            out[count] = string.char(b)
            if count >= cap then
                break
            end
        end
    end
    local joined = table.concat(out)
    local trimmed = string.match(joined, "^%s*(.-)%s*$")
    return trimmed or ""
end

local function escape_json(text: string): string
    return (string.gsub(text, '[%z\1-\31\\"]', function(ch: string): string
        if ch == "\\" then
            return "\\\\"
        elseif ch == '"' then
            return '\\"'
        elseif ch == "\b" then
            return "\\b"
        elseif ch == "\f" then
            return "\\f"
        elseif ch == "\n" then
            return "\\n"
        elseif ch == "\r" then
            return "\\r"
        elseif ch == "\t" then
            return "\\t"
        end
        return string.format("\\u%04x", string.byte(ch))
    end))
end

local function unescape_json(raw: string): string
    local out: { string } = {}
    local i = 1
    local len = #raw
    while i <= len do
        local ch = string.sub(raw, i, i)
        if ch == "\\" and i < len then
            local nxt = string.sub(raw, i + 1, i + 1)
            if nxt == '"' or nxt == "\\" or nxt == "/" then
                table.insert(out, nxt)
                i += 2
            elseif nxt == "n" then
                table.insert(out, "\n")
                i += 2
            elseif nxt == "r" then
                table.insert(out, "\r")
                i += 2
            elseif nxt == "t" then
                table.insert(out, "\t")
                i += 2
            elseif nxt == "b" then
                table.insert(out, "\b")
                i += 2
            elseif nxt == "f" then
                table.insert(out, "\f")
                i += 2
            else
                table.insert(out, nxt)
                i += 2
            end
        else
            table.insert(out, ch)
            i += 1
        end
    end
    return table.concat(out)
end

local function is_contiguous_array(tbl: { [any]: any }): (boolean, number)
    local count = 0
    local max_idx = 0
    for k, _ in pairs(tbl) do
        if type(k) ~= "number" or k < 1 or math.floor(k) ~= k then
            return false, 0
        end
        count += 1
        if k > max_idx then
            max_idx = k
        end
    end
    if count == 0 then
        return false, 0
    end
    return max_idx == count, count
end

local function encode_json_value(value: any, depth: number): string
    if depth > MAX_JSON_DEPTH then
        error("mod_settings: JSON nesting depth limit exceeded")
    end
    local t = type(value)
    if value == nil then
        return "null"
    elseif t == "boolean" then
        return if value then "true" else "false"
    elseif t == "number" then
        if not is_finite(value) then
            return "0"
        end
        if value == 0 then
            return "0"
        end
        if math.floor(value) == value and value >= -9007199254740992 and value <= 9007199254740992 then
            return string.format("%.0f", value)
        end
        return string.format("%.7g", value)
    elseif t == "string" then
        return '"' .. escape_json(value) .. '"'
    elseif t == "table" then
        local is_arr, arr_len = is_contiguous_array(value)
        if is_arr then
            local parts: { string } = {}
            for i = 1, arr_len do
                parts[i] = encode_json_value(value[i], depth + 1)
            end
            return "[" .. table.concat(parts, ",") .. "]"
        end
        local keys: { string } = {}
        for k, _ in pairs(value) do
            if type(k) == "string" then
                table.insert(keys, k)
            end
        end
        table.sort(keys)
        local parts: { string } = {}
        for i, k in ipairs(keys) do
            parts[i] = '"' .. escape_json(k) .. '":' .. encode_json_value(value[k], depth + 1)
        end
        return "{" .. table.concat(parts, ",") .. "}"
    end
    return "null"
end

function ModSettings.encode_json(value: any): string
    return encode_json_value(value, 0)
end

-- Decodes a flat JSON object `{ "k": bool | number | string | null, ... }`
-- used for compact `save_blob` persistence payloads.
function ModSettings.decode_flat_json(raw_json: string): { [string]: any }?
    if type(raw_json) ~= "string" then
        return nil
    end
    local len = #raw_json
    local pos = 1
    local function skip_ws()
        while pos <= len do
            local b = string.byte(raw_json, pos)
            if b == 32 or b == 9 or b == 10 or b == 13 then
                pos += 1
            else
                break
            end
        end
    end

    local function read_string(): string?
        if pos > len or string.sub(raw_json, pos, pos) ~= '"' then
            return nil
        end
        local start_i = pos + 1
        pos = start_i
        while pos <= len do
            local c = string.sub(raw_json, pos, pos)
            if c == "\\" then
                pos += 2
            elseif c == '"' then
                local body = string.sub(raw_json, start_i, pos - 1)
                pos += 1
                return unescape_json(body)
            else
                pos += 1
            end
        end
        return nil
    end

    skip_ws()
    if pos > len or string.sub(raw_json, pos, pos) ~= "{" then
        return nil
    end
    pos += 1
    local out: { [string]: any } = {}
    skip_ws()
    if pos <= len and string.sub(raw_json, pos, pos) == "}" then
        return out
    end

    while pos <= len do
        skip_ws()
        local key = read_string()
        if key == nil then
            return nil
        end
        skip_ws()
        if pos > len or string.sub(raw_json, pos, pos) ~= ":" then
            return nil
        end
        pos += 1
        skip_ws()
        if pos > len then
            return nil
        end

        local ch = string.sub(raw_json, pos, pos)
        if ch == '"' then
            local sval = read_string()
            if sval == nil then
                return nil
            end
            out[key] = sval
        elseif string.sub(raw_json, pos, pos + 3) == "true" then
            out[key] = true
            pos += 4
        elseif string.sub(raw_json, pos, pos + 4) == "false" then
            out[key] = false
            pos += 5
        elseif string.sub(raw_json, pos, pos + 3) == "null" then
            out[key] = nil
            pos += 4
        else
            local num_str = string.match(raw_json, "^(-?%d+%.?%d*[eE]?[+-]?%d*)", pos)
            if not num_str or #num_str == 0 then
                return nil
            end
            local nval = tonumber(num_str)
            if not is_finite(nval) then
                return nil
            end
            out[key] = nval
            pos += #num_str
        end

        skip_ws()
        if pos > len then
            return nil
        end
        local sep = string.sub(raw_json, pos, pos)
        if sep == "," then
            pos += 1
        elseif sep == "}" then
            return out
        else
            return nil
        end
    end
    return nil
end

-- Parses a `custom_menu_cmd.json` payload for all 5 interactive Luau row types
-- (`toggle`, `action`, `int`, `float`, `list`).
function ModSettings.parse_menu_command(raw_json: string): MenuCommand?
    if type(raw_json) ~= "string" or #raw_json == 0 then
        return nil
    end
    local obj = ModSettings.decode_flat_json(raw_json)
    if obj == nil then
        return nil
    end
    local seq = obj.seq
    local menu_id = obj.menu_id
    local item_id = obj.item_id
    local cmd_type = obj.type
    if type(seq) ~= "number" or seq <= 0 or seq > 9007199254740991 or math.floor(seq) ~= seq then
        return nil
    end
    if type(menu_id) ~= "string" or type(item_id) ~= "string" or type(cmd_type) ~= "string" then
        return nil
    end

    if cmd_type == "toggle" then
        if type(obj.value) ~= "boolean" then
            return nil
        end
    elseif cmd_type == "action" then
        -- value is bool (false)
    elseif cmd_type == "int" or cmd_type == "list" then
        if not is_finite(obj.value) or math.floor(obj.value) ~= obj.value then
            return nil
        end
    elseif cmd_type == "float" then
        if not is_finite(obj.value) then
            return nil
        end
    else
        return nil
    end

    return {
        session = if type(obj.session) == "string" then obj.session else nil,
        seq = seq,
        menu_id = menu_id,
        item_id = item_id,
        type = cmd_type,
        value = obj.value,
    }
end

-- ---------------------------------------------------------------------------
-- 3. Schema normalization & validation
-- ---------------------------------------------------------------------------

local function normalize_kind(raw: string?): string
    if raw == nil or raw == "bool" or raw == "toggle" then
        return "bool"
    elseif raw == "int" or raw == "float" or raw == "list" or raw == "action" or raw == "header" or raw == "info" then
        return raw
    end
    error("mod_settings: unsupported field kind `" .. tostring(raw) .. "`")
end

local function is_value_kind(kind: string): boolean
    return kind == "bool" or kind == "int" or kind == "float" or kind == "list"
end

local function find_list_index0(field: NormalizedField, candidate: any): number?
    if #field.options == 0 then
        return nil
    end
    -- Exact match against option value first, then label.
    for i, opt in ipairs(field.options) do
        if opt.value == candidate then
            return i - 1
        end
    end
    for i, opt in ipairs(field.options) do
        if opt.label == candidate then
            return i - 1
        end
    end
    -- 1-based Luau index fallback when options are strings/non-numeric values.
    if type(candidate) == "number" and is_finite(candidate) and math.floor(candidate) == candidate then
        if candidate >= 1 and candidate <= #field.options then
            return candidate - 1
        end
    end
    return nil
end

local function coerce_field_value(field: NormalizedField, raw: any): (boolean, any, string?)
    local value: any = raw
    if field.kind == "bool" then
        if type(raw) == "boolean" then
            value = raw
        elseif raw == 0 then
            value = false
        elseif raw == 1 then
            value = true
        else
            return false, nil, "expected boolean for `" .. field.key .. "`"
        end
    elseif field.kind == "int" then
        if not is_finite(raw) then
            return false, nil, "expected finite number for `" .. field.key .. "`"
        end
        local rounded = math.floor((raw :: number) + 0.5)
        value = math.clamp(rounded, field.min, field.max)
    elseif field.kind == "float" then
        if not is_finite(raw) then
            return false, nil, "expected finite number for `" .. field.key .. "`"
        end
        value = math.clamp(raw :: number, field.min, field.max)
        if value == 0 then
            value = 0
        end
    elseif field.kind == "list" then
        local idx0 = find_list_index0(field, raw)
        if idx0 == nil then
            return false, nil, "invalid option for `" .. field.key .. "`"
        end
        value = field.options[idx0 + 1].value
    else
        return false, nil, "field `" .. field.key .. "` does not hold a value"
    end

    if field.validate ~= nil then
        local ok, valid, replaced = pcall(field.validate, value)
        if not ok then
            return false, nil, "validator error: " .. tostring(valid)
        end
        if valid == false then
            return false, nil, if type(replaced) == "string" then replaced else "validation failed"
        end
        if replaced ~= nil then
            value = replaced
        end
    end
    return true, value, nil
end

local function field_to_native_int(field: NormalizedField, value: any): number?
    if field.kind == "bool" then
        return if value == true then 1 else 0
    elseif field.kind == "int" then
        return if is_finite(value) then math.floor(value) else nil
    elseif field.kind == "list" then
        return find_list_index0(field, value)
    end
    return nil
end

local function normalize_field(
    raw: FieldSpec,
    index: number,
    default_tab: string,
    default_section: string
): NormalizedField
    local kind = normalize_kind(raw.kind or raw.type)
    local label = ModSettings.sanitize_text(tostring(raw.label or ""), 80)
    if label == "" then
        error("mod_settings: field #" .. tostring(index) .. " requires a non-empty label")
    end
    local raw_key = raw.key or raw.id or label
    local key = ModSettings.sanitize_id(tostring(raw_key))
    if key == "" then
        key = "field_" .. tostring(index)
    end
    local help = ModSettings.sanitize_text(tostring(raw.help or raw.description or ""), 240)
    local tab = ModSettings.sanitize_text(tostring(raw.tab or default_tab), 80)
    if tab == "" then
        tab = default_tab
    end
    local section = ModSettings.sanitize_text(tostring(raw.section or default_section), 80)
    if section == "" then
        section = default_section
    end

    local f: NormalizedField = {
        key = key,
        kind = kind,
        label = label,
        help = help,
        tab = tab,
        section = section,
        default = nil,
        min = 0,
        max = 100,
        step = 1,
        options = {},
        text = ModSettings.sanitize_text(tostring(raw.text or ""), 120),
        on_action = raw.on_action,
        visible_when = raw.visible_when,
        validate = raw.validate,
    }

    if kind == "bool" then
        f.default = raw.default == true
    elseif kind == "int" then
        local lo = if raw.min ~= nil then raw.min else 0
        local hi = if raw.max ~= nil then raw.max else 100
        local st = if raw.step ~= nil then raw.step else 1
        if not (is_finite(lo) and is_finite(hi) and is_finite(st)) then
            error("mod_settings: int field `" .. key .. "` bounds/step must be finite")
        end
        lo = math.floor(lo)
        hi = math.floor(hi)
        st = math.floor(st)
        if lo > hi or st <= 0 then
            error("mod_settings: int field `" .. key .. "` requires min <= max and step > 0")
        end
        f.min = lo
        f.max = hi
        f.step = st
        local def = if raw.default ~= nil then raw.default else lo
        local ok, coerced, err = coerce_field_value(f, def)
        if not ok then
            error("mod_settings: invalid default for `" .. key .. "`: " .. tostring(err))
        end
        f.default = coerced
    elseif kind == "float" then
        local lo = if raw.min ~= nil then raw.min else 0.0
        local hi = if raw.max ~= nil then raw.max else 1.0
        local st = if raw.step ~= nil then raw.step else 0.1
        if not (is_finite(lo) and is_finite(hi) and is_finite(st)) then
            error("mod_settings: float field `" .. key .. "` bounds/step must be finite")
        end
        if lo > hi or st <= 0 then
            error("mod_settings: float field `" .. key .. "` requires min <= max and step > 0")
        end
        f.min = lo
        f.max = hi
        f.step = st
        local def = if raw.default ~= nil then raw.default else lo
        local ok, coerced, err = coerce_field_value(f, def)
        if not ok then
            error("mod_settings: invalid default for `" .. key .. "`: " .. tostring(err))
        end
        f.default = coerced
    elseif kind == "list" then
        local raw_opts = raw.options
        if type(raw_opts) ~= "table" or #raw_opts < 1 or #raw_opts > MAX_LIST_OPTIONS then
            error("mod_settings: list field `" .. key .. "` requires 1..64 options")
        end
        for oi, entry in ipairs(raw_opts) do
            if type(entry) == "string" then
                local clean = ModSettings.sanitize_text(entry, 80)
                if clean == "" then
                    error("mod_settings: empty list option #" .. tostring(oi) .. " in `" .. key .. "`")
                end
                table.insert(f.options, { value = clean, label = clean })
            elseif type(entry) == "table" then
                local clean = ModSettings.sanitize_text(tostring(entry.label or entry.value or ""), 80)
                if clean == "" then
                    error("mod_settings: empty list option #" .. tostring(oi) .. " in `" .. key .. "`")
                end
                local val = if entry.value ~= nil then entry.value else clean
                table.insert(f.options, { value = val, label = clean })
            else
                error("mod_settings: list option #" .. tostring(oi) .. " in `" .. key .. "` must be string or table")
            end
        end
        f.min = 0
        f.max = #f.options - 1
        f.step = 1
        local def = if raw.default ~= nil then raw.default else f.options[1].value
        local ok, coerced, err = coerce_field_value(f, def)
        if not ok then
            error("mod_settings: invalid default for `" .. key .. "`: " .. tostring(err))
        end
        f.default = coerced
    end

    return f
end

-- ---------------------------------------------------------------------------
-- 4. Store methods
-- ---------------------------------------------------------------------------

local StoreMethods = {}
StoreMethods.__index = StoreMethods

function StoreMethods:_eval_visible(field: NormalizedField): boolean
    local rule = field.visible_when
    if rule == nil then
        return true
    end
    local ctrl = self._fields_by_key[rule.key]
    if ctrl == nil then
        return true
    end
    local current = self._values[ctrl.key]
    if rule.equals ~= nil then
        return current == rule.equals
    end
    local num = field_to_native_int(ctrl, current)
    if num == nil then
        if is_finite(current) then
            num = current
        else
            return true
        end
    end
    local lo = if rule.min ~= nil then rule.min else 1
    local hi = if rule.max ~= nil then rule.max else lo
    return (num :: number) >= lo and (num :: number) <= hi
end

function StoreMethods:is_visible(key: string): boolean
    local field = self._fields_by_key[key]
    if not field then
        return false
    end
    return self:_eval_visible(field)
end

function StoreMethods:get(key: string): any
    return self._values[key]
end

function StoreMethods:get_index(key: string): number?
    local field = self._fields_by_key[key]
    if not field or field.kind ~= "list" then
        return nil
    end
    return find_list_index0(field, self._values[key])
end

function StoreMethods:values(): { [string]: any }
    local copy: { [string]: any } = {}
    for _, field in ipairs(self._fields) do
        if is_value_kind(field.kind) then
            copy[field.key] = self._values[field.key]
        end
    end
    return copy
end

function StoreMethods:defaults(): { [string]: any }
    local copy: { [string]: any } = {}
    for _, field in ipairs(self._fields) do
        if is_value_kind(field.kind) then
            copy[field.key] = field.default
        end
    end
    return copy
end

function StoreMethods:_sync_hot_state()
    local st = get_state_table()
    if st == nil then
        return
    end
    st[self._hot_state_key] = {
        values = self:values(),
        save_gen = self._save_gen,
    }
end

function StoreMethods:_persist_now(): boolean
    self:_sync_hot_state()
    if self._persistence == "memory" then
        return true
    elseif self._persistence == "storage" then
        local storage = get_storage()
        if storage == nil or type(storage.set) ~= "function" then
            return false
        end
        local ok = pcall(storage.set, self._storage_key, self:values())
        return ok
    elseif self._persistence == "save_blob" then
        local gui = get_gameui()
        if gui == nil or type(gui.save_get) ~= "function" or type(gui.save_set) ~= "function" then
            self._save_dirty = true
            return false
        end
        if self._save_gen == nil then
            local ok_g, gen = pcall(gui.save_get, self._save_name)
            if ok_g and type(gen) == "number" then
                self._save_gen = gen
            else
                self._save_dirty = true
                return false
            end
        end
        local payload = ModSettings.encode_json(self:values())
        if #payload > 4096 then
            return false
        end
        local ok_s, res = pcall(gui.save_set, self._save_name, self._save_gen, payload)
        if ok_s and res == true then
            self._save_dirty = false
            return true
        end
        -- Defer until next tick (e.g. if called during script load or generation bumped).
        self._save_dirty = true
        return false
    end
    return false
end

function StoreMethods:_push_native_row(field: NormalizedField)
    local sp = get_settings_page_api()
    local row_id = self._native_rows[field.key]
    if sp == nil or row_id == nil or type(sp.row_set) ~= "function" then
        return
    end
    local val = self._values[field.key]
    if field.kind == "bool" then
        pcall(sp.row_set, row_id, val == true)
    elseif field.kind == "int" or field.kind == "float" then
        pcall(sp.row_set, row_id, val)
    elseif field.kind == "list" then
        local idx0 = find_list_index0(field, val)
        if idx0 ~= nil then
            pcall(sp.row_set, row_id, idx0)
        end
    end
end

function StoreMethods:_emit_changed(key: string, value: any, old_value: any, source: string)
    -- Per-key listeners
    local key_list = self._key_listeners[key]
    if key_list ~= nil then
        for i = 1, #key_list do
            local fn = key_list[i]
            if fn ~= nil then
                pcall(fn, value, old_value, source)
            end
        end
    end
    -- Wildcard listeners
    for i = 1, #self._any_listeners do
        local fn = self._any_listeners[i]
        if fn ~= nil then
            pcall(fn, key, value, old_value, source)
        end
    end
    -- Cross-mod event bus
    local ev = get_events()
    if ev ~= nil and type(ev.emit) == "function" then
        pcall(ev.emit, SETTINGS_CHANGED_EVENT, {
            mod_id = self.mod_id,
            key = key,
            value = value,
            old_value = old_value,
            source = source,
        })
    end
end

function StoreMethods:set(key: string, raw_value: any, source: string?): (boolean, string?)
    local field = self._fields_by_key[key]
    if not field then
        return false, "unknown setting key `" .. tostring(key) .. "`"
    end
    local ok, value, err = coerce_field_value(field, raw_value)
    if not ok then
        return false, err
    end
    local src = source or "script"
    local old_value = self._values[key]
    if old_value == value then
        return true, nil
    end

    self._values[key] = value
    self:_persist_now()

    if src ~= "native_page" then
        self:_push_native_row(field)
    end
    if self._sync_menu then
        self._menu_dirty = true
        if src ~= "menu" then
            self._menu_force_values = true
        end
    end

    self:_emit_changed(key, value, old_value, src)
    return true, nil
end

function StoreMethods:set_info(key: string, text: string): boolean
    local field = self._fields_by_key[key]
    if not field or field.kind ~= "info" then
        return false
    end
    local clean = ModSettings.sanitize_text(text, 120)
    if field.text ~= clean then
        field.text = clean
        self._menu_dirty = true
    end
    return true
end

function StoreMethods:on_change(key_or_fn: string | ((string, any, any, string) -> ()), fn: ((any, any, string) -> ())?): () -> ()
    if type(key_or_fn) == "function" then
        local list = self._any_listeners
        table.insert(list, key_or_fn)
        local active = true
        return function()
            if not active then
                return
            end
            active = false
            for i = #list, 1, -1 do
                if list[i] == key_or_fn then
                    table.remove(list, i)
                    break
                end
            end
        end
    end
    if type(key_or_fn) ~= "string" or type(fn) ~= "function" then
        error("mod_settings: on_change expects (fn) or (key, fn)")
    end
    local list = self._key_listeners[key_or_fn]
    if list == nil then
        list = {}
        self._key_listeners[key_or_fn] = list
    end
    table.insert(list, fn)
    local active = true
    return function()
        if not active then
            return
        end
        active = false
        for i = #list, 1, -1 do
            if list[i] == fn then
                table.remove(list, i)
                break
            end
        end
    end
end

function StoreMethods:_apply_snapshot(snapshot: { [string]: any }, source: string, reset_missing: boolean)
    local changed_keys: { { key: string, old: any, val: any } } = {}
    for _, field in ipairs(self._fields) do
        if is_value_kind(field.kind) then
            local candidate = snapshot[field.key]
            local next_val = self._values[field.key]
            if candidate ~= nil then
                local ok, coerced = coerce_field_value(field, candidate)
                if ok then
                    next_val = coerced
                end
            elseif reset_missing then
                next_val = field.default
            end
            if next_val ~= self._values[field.key] then
                local old = self._values[field.key]
                self._values[field.key] = next_val
                table.insert(changed_keys, { key = field.key, old = old, val = next_val })
                self:_push_native_row(field)
            end
        end
    end

    self:_sync_hot_state()
    if self._sync_menu and #changed_keys > 0 then
        self._menu_dirty = true
        self._menu_force_values = true
    end
    for _, entry in ipairs(changed_keys) do
        self:_emit_changed(entry.key, entry.val, entry.old, source)
    end
end

function StoreMethods:reset_defaults(source: string?)
    local src = source or "reset"
    local changed: { { key: string, old: any, val: any } } = {}
    for _, field in ipairs(self._fields) do
        if is_value_kind(field.kind) then
            local old = self._values[field.key]
            if old ~= field.default then
                self._values[field.key] = field.default
                table.insert(changed, { key = field.key, old = old, val = field.default })
                self:_push_native_row(field)
            end
        end
    end
    self:_persist_now()
    if self._sync_menu then
        self._menu_dirty = true
        self._menu_force_values = true
    end
    for _, entry in ipairs(changed) do
        self:_emit_changed(entry.key, entry.val, entry.old, src)
    end
end

function StoreMethods:_load_from_save_blob(emit_changes: boolean)
    local gui = get_gameui()
    if gui == nil or type(gui.save_get) ~= "function" then
        return
    end
    local ok, gen, payload, status = pcall(gui.save_get, self._save_name)
    if not ok or type(gen) ~= "number" then
        return
    end
    self._save_gen = gen
    if status == "not_read" then
        return
    end
    local parsed: { [string]: any } = {}
    if type(payload) == "string" and #payload > 0 then
        local decoded = ModSettings.decode_flat_json(payload)
        if decoded ~= nil then
            parsed = decoded
        end
    end
    if emit_changes then
        self:_apply_snapshot(parsed, "save_load", true)
    else
        for _, field in ipairs(self._fields) do
            if is_value_kind(field.kind) and parsed[field.key] ~= nil then
                local ok_c, coerced = coerce_field_value(field, parsed[field.key])
                if ok_c then
                    self._values[field.key] = coerced
                end
            end
        end
    end
    self._save_dirty = false
end

function StoreMethods:_build_native_page(): (boolean, string?)
    if self._native_page_id ~= nil then
        return true, nil
    end
    local sp = get_settings_page_api()
    if sp == nil or type(sp.create) ~= "function" then
        return false, "native settings_page API unavailable"
    end

    local page_id, err = sp.create(self.title)
    if type(page_id) ~= "number" or page_id == 0 then
        return false, tostring(err or "settings_page.create failed")
    end

    local tab_ids: { [string]: number } = {}
    local section_ids: { [string]: number } = {}
    local row_ids: { [string]: number } = {}

    for _, field in ipairs(self._fields) do
        if field.kind ~= "header" and field.kind ~= "info" then
            local tid = tab_ids[field.tab]
            if tid == nil then
                local created_tab, tab_err = sp.tab_add(page_id, field.tab)
                if type(created_tab) ~= "number" then
                    pcall(sp.destroy, page_id)
                    return false, tostring(tab_err or "tab_add failed")
                end
                tid = created_tab
                tab_ids[field.tab] = tid
            end

            local sec_key = field.tab .. "\0" .. field.section
            local sid = section_ids[sec_key]
            if sid == nil then
                local created_sec, sec_err = sp.section_add(tid, field.section)
                if type(created_sec) ~= "number" then
                    pcall(sp.destroy, page_id)
                    return false, tostring(sec_err or "section_add failed")
                end
                sid = created_sec
                section_ids[sec_key] = sid
            end

            local row_spec: { [string]: any } = {
                kind = field.kind,
                label = field.label,
                help = if field.help ~= "" then field.help else nil,
            }
            if field.kind == "bool" then
                row_spec.value = self._values[field.key] == true
                row_spec.default = field.default == true
                row_spec.on_change = function(v: boolean)
                    self:set(field.key, v, "native_page")
                end
            elseif field.kind == "int" then
                row_spec.min = field.min
                row_spec.max = field.max
                row_spec.step = field.step
                row_spec.value = self._values[field.key]
                row_spec.default = field.default
                row_spec.on_change = function(v: number)
                    self:set(field.key, v, "native_page")
                end
            elseif field.kind == "float" then
                row_spec.min = field.min
                row_spec.max = field.max
                row_spec.step = field.step
                row_spec.value = self._values[field.key]
                row_spec.default = field.default
                row_spec.on_change = function(v: number)
                    self:set(field.key, v, "native_page")
                end
            elseif field.kind == "list" then
                local labels: { string } = {}
                for oi, opt in ipairs(field.options) do
                    labels[oi] = opt.label
                end
                row_spec.options = labels
                row_spec.value = find_list_index0(field, self._values[field.key]) or 0
                row_spec.default = find_list_index0(field, field.default) or 0
                row_spec.on_change = function(idx0: number)
                    local opt = field.options[idx0 + 1]
                    if opt ~= nil then
                        self:set(field.key, opt.value, "native_page")
                    end
                end
            elseif field.kind == "action" then
                row_spec.on_change = function(_count: number)
                    if field.on_action ~= nil then
                        pcall(field.on_action)
                    end
                end
            end

            local rid, row_err = sp.row_add(sid, row_spec)
            if type(rid) ~= "number" then
                pcall(sp.destroy, page_id)
                return false, tostring(row_err or "row_add failed")
            end
            row_ids[field.key] = rid
        end
    end

    -- Wire native `row_set_visible_when` rules for bool/int/list controllers.
    if type(sp.row_set_visible_when) == "function" then
        for _, field in ipairs(self._fields) do
            local rule = field.visible_when
            local rid = row_ids[field.key]
            if rule ~= nil and rid ~= nil then
                local ctrl_field = self._fields_by_key[rule.key]
                local ctrl_rid = row_ids[rule.key]
                if ctrl_field ~= nil and ctrl_rid ~= nil and ctrl_field.kind ~= "float" then
                    local lo: number? = nil
                    local hi: number? = nil
                    if rule.equals ~= nil then
                        lo = field_to_native_int(ctrl_field, rule.equals)
                        hi = lo
                    elseif rule.min ~= nil then
                        lo = math.floor(rule.min)
                        hi = if rule.max ~= nil then math.floor(rule.max) else lo
                    end
                    if lo ~= nil and hi ~= nil then
                        pcall(sp.row_set_visible_when, rid, ctrl_rid, lo, hi)
                    end
                end
            end
        end
    end

    if type(sp.on_close) == "function" then
        pcall(sp.on_close, page_id, function(closed_id: number)
            for i = 1, #self._close_listeners do
                local fn = self._close_listeners[i]
                if fn ~= nil then
                    pcall(fn, closed_id)
                end
            end
        end)
    end

    self._native_page_id = page_id
    self._native_rows = row_ids
    return true, nil
end

function StoreMethods:open_native_page(): (boolean, string?)
    local ok, err = self:_build_native_page()
    if not ok then
        return false, err
    end
    local sp = get_settings_page_api()
    if sp == nil or type(sp.open) ~= "function" then
        return false, "native settings_page API unavailable"
    end
    local opened, open_err = sp.open(self._native_page_id)
    if opened ~= true then
        return false, tostring(open_err or "settings_page.open failed")
    end
    return true, nil
end

function StoreMethods:is_native_page_open(): boolean
    if self._native_page_id == nil then
        return false
    end
    local sp = get_settings_page_api()
    if sp == nil or type(sp.is_open) ~= "function" then
        return false
    end
    local ok, open = pcall(sp.is_open, self._native_page_id)
    return ok and open == true
end

function StoreMethods:on_native_close(fn: (page_id: number) -> ()): () -> ()
    table.insert(self._close_listeners, fn)
    local active = true
    return function()
        if not active then
            return
        end
        active = false
        for i = #self._close_listeners, 1, -1 do
            if self._close_listeners[i] == fn then
                table.remove(self._close_listeners, i)
                break
            end
        end
    end
end

function StoreMethods:_to_menu_table(): { [string]: any }
    local items: { any } = {}
    local force_val = self._menu_force_values == true
    for _, field in ipairs(self._fields) do
        local visible = self:_eval_visible(field)
        if field.kind == "header" then
            table.insert(items, {
                id = field.key,
                label = field.label,
                type = "header",
                visible = visible,
            })
        elseif field.kind == "info" then
            table.insert(items, {
                id = field.key,
                label = field.label,
                description = field.help,
                type = "info",
                text = field.text,
                visible = visible,
            })
        elseif field.kind == "bool" then
            table.insert(items, {
                id = field.key,
                label = field.label,
                description = field.help,
                type = "toggle",
                value = self._values[field.key] == true,
                visible = visible,
                force_value = force_val,
            })
        elseif field.kind == "int" then
            table.insert(items, {
                id = field.key,
                label = field.label,
                description = field.help,
                type = "int",
                min = field.min,
                max = field.max,
                step = field.step,
                value = self._values[field.key],
                visible = visible,
                force_value = force_val,
            })
        elseif field.kind == "float" then
            table.insert(items, {
                id = field.key,
                label = field.label,
                description = field.help,
                type = "float",
                min = field.min,
                max = field.max,
                step = field.step,
                value = self._values[field.key],
                visible = visible,
                force_value = force_val,
            })
        elseif field.kind == "list" then
            local labels: { string } = {}
            for oi, opt in ipairs(field.options) do
                labels[oi] = opt.label
            end
            table.insert(items, {
                id = field.key,
                label = field.label,
                description = field.help,
                type = "list",
                options = labels,
                value = find_list_index0(field, self._values[field.key]) or 0,
                visible = visible,
                force_value = force_val,
            })
        elseif field.kind == "action" then
            table.insert(items, {
                id = field.key,
                label = field.label,
                description = field.help,
                type = "action",
                visible = visible,
            })
        end
    end
    return {
        id = self._menu_id,
        title = self.title,
        description = self.description,
        items = items,
    }
end

function StoreMethods:to_menu_json(): string
    return ModSettings.encode_json({ menus = { self:_to_menu_table() } })
end

function StoreMethods:sync_menu(force: boolean?): boolean
    if not self._sync_menu then
        return true
    end
    if not force and not self._menu_dirty then
        return true
    end
    return ModSettings.sync_all_menus(true)
end

function StoreMethods:dispatch_menu_command(raw_json: string): MenuCommand?
    local cmd = ModSettings.parse_menu_command(raw_json)
    if cmd == nil then
        return nil
    end
    if cmd.session == self._menu_session and cmd.seq <= self._menu_last_seq then
        return nil
    end
    self._menu_session = cmd.session
    self._menu_last_seq = cmd.seq

    if cmd.menu_id ~= self._menu_id then
        return cmd
    end
    local field = self._fields_by_key[cmd.item_id]
    if field == nil then
        return cmd
    end

    if cmd.type == "toggle" and field.kind == "bool" then
        self:set(field.key, cmd.value == true, "menu")
    elseif cmd.type == "int" and field.kind == "int" then
        self:set(field.key, cmd.value, "menu")
    elseif cmd.type == "float" and field.kind == "float" then
        self:set(field.key, cmd.value, "menu")
    elseif cmd.type == "list" and field.kind == "list" then
        local opt = field.options[(cmd.value :: number) + 1]
        if opt ~= nil then
            self:set(field.key, opt.value, "menu")
        end
    elseif cmd.type == "action" and field.kind == "action" then
        if field.on_action ~= nil then
            pcall(field.on_action)
        end
    end
    return cmd
end

function StoreMethods:poll_menu(): MenuCommand?
    if not self._sync_menu then
        return nil
    end
    local menu = get_menu()
    if menu == nil or type(menu.poll_cmd) ~= "function" then
        return nil
    end
    local ok, raw = pcall(menu.poll_cmd)
    if not ok or type(raw) ~= "string" or #raw == 0 or raw == self._menu_last_raw then
        return nil
    end
    self._menu_last_raw = raw
    return self:dispatch_menu_command(raw)
end

function StoreMethods:tick(_dt: number?)
    if self._destroyed then
        return
    end
    if self._persistence == "save_blob" and self._save_dirty then
        self:_persist_now()
    end
    if self._sync_menu then
        self:poll_menu()
        if self._menu_dirty then
            ModSettings.sync_all_menus(true)
        end
    end
end

function StoreMethods:destroy()
    if self._destroyed then
        return
    end
    self._destroyed = true
    local ev = get_events()
    if ev ~= nil and type(ev.off) == "function" then
        for _, tok in ipairs(self._event_tokens) do
            pcall(ev.off, tok)
        end
    end
    table.clear(self._event_tokens)

    if self._native_page_id ~= nil then
        local sp = get_settings_page_api()
        if sp ~= nil and type(sp.destroy) == "function" then
            pcall(sp.destroy, self._native_page_id)
        end
        self._native_page_id = nil
        table.clear(self._native_rows)
    end

    stores_by_id[self.mod_id] = nil
    for i = #stores_order, 1, -1 do
        if stores_order[i] == self then
            table.remove(stores_order, i)
            break
        end
    end
    if self._sync_menu then
        ModSettings.sync_all_menus(true)
    end
end

-- ---------------------------------------------------------------------------
-- 5. Module entrypoints
-- ---------------------------------------------------------------------------

function ModSettings.define(mod_id: string, spec: ModSettingsSpec): any
    local clean_id = ModSettings.sanitize_id(mod_id)
    if clean_id == "" then
        error("mod_settings: mod_id must contain at least one valid identifier character")
    end
    if type(spec) ~= "table" then
        error("mod_settings: spec must be a table")
    end

    -- Replace any existing store with the same id in this VM.
    if stores_by_id[clean_id] ~= nil then
        stores_by_id[clean_id]:destroy()
    end

    local default_tab = ModSettings.sanitize_text(tostring(spec.default_tab or DEFAULT_TAB), 80)
    if default_tab == "" then
        default_tab = DEFAULT_TAB
    end
    local default_section = ModSettings.sanitize_text(tostring(spec.default_section or DEFAULT_SECTION), 80)
    if default_section == "" then
        default_section = DEFAULT_SECTION
    end

    local normalized_fields: { NormalizedField } = {}
    local fields_by_key: { [string]: NormalizedField } = {}

    local function register_field(raw_f: FieldSpec, tab_override: string?, sec_override: string?)
        local f = normalize_field(
            raw_f,
            #normalized_fields + 1,
            tab_override or default_tab,
            sec_override or default_section
        )
        if fields_by_key[f.key] ~= nil then
            error("mod_settings: duplicate field key `" .. f.key .. "` in `" .. clean_id .. "`")
        end
        table.insert(normalized_fields, f)
        fields_by_key[f.key] = f
    end

    if type(spec.tabs) == "table" then
        for _, tab in ipairs(spec.tabs) do
            local tlabel = ModSettings.sanitize_text(tostring(tab.label or default_tab), 80)
            if type(tab.sections) == "table" then
                for _, sec in ipairs(tab.sections) do
                    local slabel = ModSettings.sanitize_text(tostring(sec.label or default_section), 80)
                    if type(sec.fields) == "table" then
                        for _, rf in ipairs(sec.fields) do
                            register_field(rf, tlabel, slabel)
                        end
                    end
                end
            end
            if type(tab.fields) == "table" then
                for _, rf in ipairs(tab.fields) do
                    register_field(rf, tlabel, default_section)
                end
            end
        end
    end
    if type(spec.fields) == "table" then
        for _, rf in ipairs(spec.fields) do
            register_field(rf, nil, nil)
        end
    end

    local persistence = spec.persistence or "storage"
    if persistence ~= "storage" and persistence ~= "save_blob" and persistence ~= "memory" then
        error("mod_settings: persistence must be \"storage\", \"save_blob\", or \"memory\"")
    end

    local title = ModSettings.sanitize_text(tostring(spec.title or clean_id), 80)
    if title == "" then
        title = clean_id
    end
    local description = ModSettings.sanitize_text(tostring(spec.description or ""), 240)
    local menu_id = ModSettings.sanitize_id(tostring(spec.menu_id or clean_id))
    if menu_id == "" then
        menu_id = clean_id
    end
    local save_name = ModSettings.sanitize_id(tostring(spec.save_name or ("ms_" .. clean_id)))
    if #save_name > 48 then
        save_name = string.sub(save_name, 1, 48)
    end

    local initial_values: { [string]: any } = {}
    for _, field in ipairs(normalized_fields) do
        if is_value_kind(field.kind) then
            initial_values[field.key] = field.default
        end
    end

    local menu = get_menu()
    local prev_cmd: string? = nil
    if menu ~= nil and type(menu.poll_cmd) == "function" then
        local ok_prev, raw_prev = pcall(menu.poll_cmd)
        if ok_prev and type(raw_prev) == "string" then
            prev_cmd = raw_prev
        end
    end

    local self: any = setmetatable({
        mod_id = clean_id,
        title = title,
        description = description,
        _persistence = persistence,
        _storage_key = spec.storage_key or ("mod_settings:" .. clean_id),
        _save_name = save_name,
        _save_gen = nil :: number?,
        _save_dirty = false,
        _hot_state_key = "__vise_mod_settings:" .. clean_id,
        _sync_menu = spec.sync_menu ~= false,
        _sync_native_page = spec.sync_native_page ~= false,
        _menu_id = menu_id,
        _menu_dirty = true,
        _menu_force_values = false,
        _menu_last_raw = prev_cmd,
        _menu_session = nil :: string?,
        _menu_last_seq = 0,
        _fields = normalized_fields,
        _fields_by_key = fields_by_key,
        _values = initial_values,
        _key_listeners = {} :: { [string]: { (any, any, string) -> () } },
        _any_listeners = {} :: { (string, any, any, string) -> () },
        _close_listeners = {} :: { (number) -> () },
        _event_tokens = {} :: { any },
        _native_page_id = nil :: number?,
        _native_rows = {} :: { [string]: number },
        _destroyed = false,
    }, StoreMethods)

    -- 1. Load persisted values (storage or save_blob).
    if persistence == "storage" then
        local storage = get_storage()
        if storage ~= nil and type(storage.get) == "function" then
            local ok_s, saved = pcall(storage.get, self._storage_key)
            if ok_s and type(saved) == "table" then
                for _, field in ipairs(normalized_fields) do
                    if is_value_kind(field.kind) and saved[field.key] ~= nil then
                        local ok_c, coerced = coerce_field_value(field, saved[field.key])
                        if ok_c then
                            self._values[field.key] = coerced
                        end
                    end
                end
            end
        end
    elseif persistence == "save_blob" then
        self:_load_from_save_blob(false)
    end

    -- 2. Overlay live hot-reload state from `vise.state` if present.
    local st = get_state_table()
    if st ~= nil and type(st[self._hot_state_key]) == "table" then
        local saved_hot = st[self._hot_state_key]
        if type(saved_hot.values) == "table" then
            for _, field in ipairs(normalized_fields) do
                if is_value_kind(field.kind) and saved_hot.values[field.key] ~= nil then
                    local ok_c, coerced = coerce_field_value(field, saved_hot.values[field.key])
                    if ok_c then
                        self._values[field.key] = coerced
                    end
                end
            end
        end
        if type(saved_hot.save_gen) == "number" then
            self._save_gen = saved_hot.save_gen
        end
    end
    self:_sync_hot_state()

    -- 3. Subscribe to save lifecycle events for `save_blob` mode.
    if persistence == "save_blob" then
        local ev = get_events()
        if ev ~= nil and type(ev.on) == "function" then
            local ok1, tok1 = pcall(ev.on, "vise.save.loaded", function(_payload: any)
                if not self._destroyed then
                    self:_load_from_save_blob(true)
                end
            end)
            if ok1 and tok1 ~= nil then
                table.insert(self._event_tokens, tok1)
            end
            local ok2, tok2 = pcall(ev.on, "vise.save.new_game", function(payload: any)
                if not self._destroyed then
                    if type(payload) == "table" and type(payload.generation) == "number" then
                        self._save_gen = payload.generation
                    else
                        self._save_gen = nil
                    end
                    self:_apply_snapshot({}, "new_game", true)
                    self._save_dirty = false
                end
            end)
            if ok2 and tok2 ~= nil then
                table.insert(self._event_tokens, tok2)
            end
        end
    end

    stores_by_id[clean_id] = self
    table.insert(stores_order, self)

    -- Build native settings page immediately when the bridge is available.
    if self._sync_native_page and get_settings_page_api() ~= nil then
        self:_build_native_page()
    end

    return self
end

function ModSettings.get_store(mod_id: string): any?
    return stores_by_id[ModSettings.sanitize_id(mod_id)]
end

function ModSettings.list_stores(): { string }
    local ids: { string } = {}
    for _, store in ipairs(stores_order) do
        table.insert(ids, store.mod_id)
    end
    return ids
end

function ModSettings.sync_all_menus(force: boolean?): boolean
    local menu = get_menu()
    if menu == nil or type(menu.sync) ~= "function" then
        return false
    end
    local any_dirty = force == true
    local menu_tables: { any } = {}
    for _, store in ipairs(stores_order) do
        if store._sync_menu then
            if store._menu_dirty then
                any_dirty = true
            end
            table.insert(menu_tables, store:_to_menu_table())
        end
    end
    if not any_dirty then
        return true
    end
    local json = ModSettings.encode_json({ menus = menu_tables })
    local ok, res = pcall(menu.sync, json)
    if ok and res == true then
        for _, store in ipairs(stores_order) do
            if store._sync_menu then
                store._menu_dirty = false
                store._menu_force_values = false
            end
        end
        return true
    end
    return false
end

function ModSettings.tick_all(dt: number?)
    for _, store in ipairs(stores_order) do
        store:tick(dt)
    end
end

return ModSettings
