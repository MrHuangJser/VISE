--!strict
-- VISE Ped Helpers (`scripts/lib/ped_helpers.luau`)
-- Verified GTA VI Xbox Series 1.0.2.1 ped config flags, combat attributes,
-- combat floats, ragdoll blocking masks, driving flags, safe 6-zone armour
-- helpers, tactical profiles, cop scanning, and blood/damage zone helpers.
--
-- IMPORTANT (GTA VI 1.0.2.1):
--   - `PED::SET_PED_ARMOUR` is broken/no-op on 1.0.2.1; this module exclusively
--     uses the verified 6-zone armour natives (`PED::_FORCE_SET_PED_ARMOUR_ON_BODY_PART`,
--     `PED::_GET_PED_TOTAL_ARMOUR`, `PED::_GET_PED_ARMOUR_ON_BODY_PART`,
--     `PED::_RESET_BODY_PART_ARMOUR_FOR_PED`).
--   - `PED::SET_PED_RESET_FLAG` / `GET_PED_RESET_FLAG` / `SET_PED_SUFFERS_CRITICAL_HITS`
--     are removed in 1.0.2.1; use `ConfigFlag` (`PED::SET_PED_CONFIG_FLAG`, e.g.
--     `ConfigFlag.NoCriticalHits = 209`).
--
-- Safe to require at script load time (zero native calls at require time).

local PedHelpers = {}

PedHelpers.hooks = {
    native = nil :: any, -- nil = live vise.native, false = offline, table = test stand-in
}

-- ---------------------------------------------------------------------------
-- 1. Verified GTA VI 1.0.2.1 Enum Tables (`docs/re-deep/ped-flags-anims-tasks-1.0.2.1.md`)
-- ---------------------------------------------------------------------------

-- `ePedScriptConfigFlags` (indexed by `PED::SET_PED_CONFIG_FLAG` / `GET_PED_CONFIG_FLAG`).
PedHelpers.ConfigFlag = {
    DisableExitThroughWindscreen = 6,
    DontInfluenceWantedLevel = 7,
    OpenDoorArmIK = 13,
    DontReactFromExplosions = 16,
    DontReactFromFire = 17,
    FallsOutOfVehicleWhenKilled = 21,
    DisableMelee = 25,
    CanActivateRagdollWhenVehicleUpsideDown = 37,
    AllowPlayerToInterruptVehicleEntryExit = 44,
    IsInCustody = 48,
    PreventAutoShuffleToDriversSeat = 51,
    DisableExplosionReactions = 59,
    OnlyRequireOnePressToExitVehicle = 64,
    ForceExitToSkyDive = 65,
    DisableGrappleByPlayer = 131,
    KeepTasksAfterCleanUp = 180,
    ForceDieInCar = 182,
    DisablePlayerImpactRagdoll = 194,
    BlockWeaponSwitching = 197,
    NoCriticalHits = 209,
    DrownsInWater = 211,
    DiesInstantlyWhenSwimming = 212,
    DrownsInSinkingVehicle = 213,
    StayInCarOnJack = 215,
    CanBeShotInVehicle = 216,
    NeverLeavesGroup = 222,
    CanLosePropsOnDamage = 310,
    DisableCrouching = 519,
    DisableJumping = 527,
    DisableClimbing = 528,
    InfiniteStamina = 540,
    DontCloseVehicleDoor = 546,
    DisableTalk = 634,
    DisablePlayerLockon = 724,
    DisableTakeOffArmour = 790,
    DisableSurrender = 801,
}

-- `eCombatAttributes` (0..162; `PED::SET_PED_COMBAT_ATTRIBUTES` / `PED::_GET_PED_COMBAT_ATTRIBUTE`).
PedHelpers.CombatAttr = {
    AlwaysEquipBestWeapon = 6,
    AlwaysFight = 7,
    AlwaysFlee = 8,
    BlindFireInCover = 10,
    CanArrest = 13,
    CanCharge = 16,
    CanChaseTargetOnFoot = 17,
    CanCommandeerVehicles = 19,
    CanExecuteTarget = 22,
    CanFightArmedPedsWhenNotArmed = 23,
    CanInvestigate = 25,
    CanSeeUnderwaterPeds = 27,
    CanShootWithoutLos = 28,
    DisableBulletReactions = 38,
    DisableFleeFromCombat = 43,
    DoDrivebys = 61,
    FleeWhilstInVehicle = 65,
    ForceStrafe = 68,
    LeaveVehicles = 75,
    MaintainMinDistanceToTarget = 76,
    PerfectAccuracy = 79,
    PreferMelee = 85,
    SwitchToAdvanceIfCantFindCover = 96,
    SwitchToDefensiveIfInCover = 97,
    UseCover = 102,
    UseEnemyAccuracyScaling = 106,
    UseInfiniteClips = 107,
    UseVehicle = 115,
    UseVehicleAttack = 116,
    WillDragInjuredPedsToSafety = 118,
    DisableVehiclePursuit = 135,
    DisableRamDuringVehicleChase = 146,
    BlockBlindFireInCover = 151,
}

-- `PED::SET_PED_COMBAT_ABILITY` (0..2).
PedHelpers.CombatAbility = {
    Poor = 0,
    Average = 1,
    Professional = 2,
}

-- `PED::SET_PED_COMBAT_MOVEMENT` (0..3).
PedHelpers.CombatMovement = {
    Stationary = 0,
    Defensive = 1,
    Offensive = 2,
    SuicidalOffensive = 3,
}

-- `PED::SET_PED_COMBAT_RANGE` (0..3).
PedHelpers.CombatRange = {
    Near = 0,
    Medium = 1,
    Far = 2,
    VeryFar = 3,
}

-- `eCombatFloats` (0..84; `PED::SET_COMBAT_FLOAT` / `PED::GET_COMBAT_FLOAT`).
PedHelpers.CombatFloat = {
    AttackWindowDistanceForCover = 2,
    AutomobileSpeedModifier = 3,
    BulletImpactDetectionRange = 4,
    FightProficiency = 20,
    HeliSpeedModifier = 21,
    MaxShootingDistance = 30,
    MinimumDistanceToTarget = 44,
    TimeBetweenAggressiveMovesDuringVehicleChase = 56,
    TimeBetweenPeeks = 57,
    TimeToInvalidateInjuredTarget = 58,
    WeaponAccuracy = 66,
    BlindFireChance = 81,
}

-- `eRagdollBlockingFlags` (21-bit mask `0x001FFFFF`; `PED::SET_RAGDOLL_BLOCKING_FLAGS` / `CLEAR_RAGDOLL_BLOCKING_FLAGS`).
PedHelpers.RagdollBlocking = {
    BULLET_IMPACT = 0x000001,
    VEHICLE_IMPACT = 0x000002,
    FIRE = 0x000004,
    ELECTROCUTION = 0x000008,
    PLAYER_IMPACT = 0x000010,
    EXPLOSION = 0x000020,
    IMPACT_OBJECT = 0x000040,
    MELEE = 0x000080,
    RUBBER_BULLET = 0x000100,
    FALLING = 0x000200,
    WATER_JET = 0x000400,
    DROWNING = 0x000800,
    ALLOW_BLOCK_DEAD_PED = 0x001000,
    PLAYER_BUMP = 0x002000,
    PLAYER_RAGDOLL_BUMP = 0x004000,
    PED_RAGDOLL_BUMP = 0x008000,
    VEHICLE_GRAB = 0x010000,
    SMOKE_GRENADE = 0x020000,
    ALL = 0x1FFFFF,
}

-- `eDrivingFlags` (31-bit bitmask).
PedHelpers.DrivingFlag = {
    StopForCars = 0x00000001,
    StopForPeds = 0x00000002,
    SwerveAroundAllCars = 0x00000004,
    SteerAroundStationaryCars = 0x00000008,
    SteerAroundPeds = 0x00000010,
    SteerAroundObjects = 0x00000020,
    StopAtLights = 0x00000080,
    GoOffRoadWhenAvoiding = 0x00000100,
    DriveIntoOncomingTraffic = 0x00000200,
    DriveInReverse = 0x00000400,
    UseShortCutLinks = 0x00080000,
    ChangeLanes = 0x00100000,
    PlaneTaxiMode = 0x01000000,
    ForceJoinInRoadDirection = 0x40000000,
    DefaultWander = 0x00104083,
    Rushed = 0x400C0025,
    IgnoreTraffic = 0x40000004,
}

-- Verified 6-zone body armour indices (0..5).
PedHelpers.ArmourZone = {
    ZONE_0 = 0,
    ZONE_1 = 1,
    ZONE_2 = 2,
    ZONE_3 = 3,
    ZONE_4 = 4,
    ZONE_5 = 5,
    COUNT = 6,
}

-- Known cop / law relationship group hashes (`vise.joaat` of stock names).
PedHelpers.COP_RELATIONSHIP_GROUPS = {
    [0xA49E591C] = true, -- COP
    [0xA26F6399] = true, -- LAW
    [0x60A7EA10] = true, -- ARMY / MILITARY
    [0xE0C6A604] = true, -- SECURITY_GUARD
}

export type TacticalProfile = {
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

export type NearbyCop = {
    ped: string,
    x: number,
    y: number,
    z: number,
    dist: number,
}

PedHelpers.TacticalPresets = {
    police = {
        ability = 1,
        movement = 1,
        range = 1,
        attributes = {
            AlwaysEquipBestWeapon = true,
            CanArrest = true,
            CanChaseTargetOnFoot = true,
            CanInvestigate = true,
            UseCover = true,
            DisableFleeFromCombat = true,
            DoDrivebys = true,
        },
        floats = {
            WeaponAccuracy = 0.65,
            TimeBetweenPeeks = 2.5,
        },
        armour = 60,
    },
    swat = {
        ability = 2,
        movement = 2,
        range = 2,
        attributes = {
            AlwaysEquipBestWeapon = true,
            AlwaysFight = true,
            CanCharge = true,
            CanChaseTargetOnFoot = true,
            UseCover = true,
            DisableBulletReactions = true,
            DisableFleeFromCombat = true,
            SwitchToAdvanceIfCantFindCover = true,
            ForceStrafe = true,
        },
        floats = {
            WeaponAccuracy = 0.85,
            FightProficiency = 0.9,
            TimeBetweenPeeks = 1.5,
        },
        config_flags = {
            NoCriticalHits = true,
            DisableSurrender = true,
            DisableTakeOffArmour = true,
        },
        ragdoll_blocking = 0x000001 + 0x000010, -- BULLET_IMPACT | PLAYER_IMPACT
        armour = 150,
    },
    gang = {
        ability = 1,
        movement = 2,
        range = 1,
        attributes = {
            AlwaysEquipBestWeapon = true,
            AlwaysFight = true,
            CanCharge = true,
            DoDrivebys = true,
            BlindFireInCover = true,
        },
        floats = {
            WeaponAccuracy = 0.55,
            BlindFireChance = 0.35,
        },
    },
    bodyguard = {
        ability = 2,
        movement = 1,
        range = 2,
        attributes = {
            AlwaysEquipBestWeapon = true,
            AlwaysFight = true,
            DisableFleeFromCombat = true,
            UseCover = true,
            WillDragInjuredPedsToSafety = true,
        },
        floats = {
            WeaponAccuracy = 0.8,
            FightProficiency = 0.85,
        },
        config_flags = {
            NeverLeavesGroup = true,
            NoCriticalHits = true,
            DontInfluenceWantedLevel = true,
        },
        armour = 120,
    },
    juggernaut = {
        ability = 2,
        movement = 3,
        range = 2,
        attributes = {
            AlwaysEquipBestWeapon = true,
            AlwaysFight = true,
            CanCharge = true,
            DisableBulletReactions = true,
            DisableFleeFromCombat = true,
            UseInfiniteClips = true,
            ForceStrafe = true,
        },
        floats = {
            WeaponAccuracy = 0.78,
            FightProficiency = 1.0,
        },
        config_flags = {
            NoCriticalHits = true,
            DisableSurrender = true,
            DisableTakeOffArmour = true,
            DontReactFromExplosions = true,
        },
        ragdoll_blocking = 0x1FFFFF,
        can_ragdoll = false,
        armour = 300,
    },
    passive = {
        ability = 0,
        movement = 0,
        range = 0,
        attributes = {
            AlwaysFight = false,
            AlwaysFlee = true,
            CanArrest = false,
            CanCharge = false,
        },
        config_flags = {
            DisableMelee = true,
        },
    },
}

-- ---------------------------------------------------------------------------
-- 2. Internal native helpers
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

local function get_native_api(): any
    if PedHelpers.hooks.native ~= nil then
        return if PedHelpers.hooks.native == false then nil else PedHelpers.hooks.native
    end
    local v: any = vise
    if type(v) ~= "table" or type(v.native) ~= "table" then
        return nil
    end
    return v.native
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

local function resolve_enum(key: number | string, tbl: { [string]: number }): number?
    if type(key) == "number" then
        if is_finite(key) and math.floor(key) == key then
            return key
        end
        return nil
    end
    if type(key) == "string" then
        return tbl[key]
    end
    return nil
end

-- ---------------------------------------------------------------------------
-- 3. Config flags, combat attributes, floats, ragdoll
-- ---------------------------------------------------------------------------

function PedHelpers.set_config_flag(ped: string, flag: number | string, enabled: boolean): boolean
    if not is_valid_handle(ped) then
        return false
    end
    local id = resolve_enum(flag, PedHelpers.ConfigFlag)
    if id == nil or id < 0 or id > 1115 then
        return false
    end
    local ok = ncall("PED::SET_PED_CONFIG_FLAG", "h,i32,b->", ped, id, enabled == true)
    return ok
end

function PedHelpers.get_config_flag(ped: string, flag: number | string): boolean
    if not is_valid_handle(ped) then
        return false
    end
    local id = resolve_enum(flag, PedHelpers.ConfigFlag)
    if id == nil or id < 0 or id > 1115 then
        return false
    end
    local ok, val = ncall("PED::GET_PED_CONFIG_FLAG", "h,i32->b", ped, id)
    return ok and val == true
end

function PedHelpers.set_combat_attr(ped: string, attr: number | string, enabled: boolean): boolean
    if not is_valid_handle(ped) then
        return false
    end
    local id = resolve_enum(attr, PedHelpers.CombatAttr)
    if id == nil or id < 0 or id > 162 then
        return false
    end
    local ok = ncall("PED::SET_PED_COMBAT_ATTRIBUTES", "h,i32,b->", ped, id, enabled == true)
    return ok
end

function PedHelpers.get_combat_attr(ped: string, attr: number | string): boolean
    if not is_valid_handle(ped) then
        return false
    end
    local id = resolve_enum(attr, PedHelpers.CombatAttr)
    if id == nil or id < 0 or id > 162 then
        return false
    end
    local ok, val = ncall("PED::_GET_PED_COMBAT_ATTRIBUTE", "h,i32->b", ped, id)
    return ok and val == true
end

function PedHelpers.set_combat_float(ped: string, param: number | string, value: number): boolean
    if not is_valid_handle(ped) or not is_finite(value) then
        return false
    end
    local id = resolve_enum(param, PedHelpers.CombatFloat)
    if id == nil or id < 0 or id > 84 then
        return false
    end
    local ok = ncall("PED::SET_COMBAT_FLOAT", "h,i32,f32->", ped, id, value)
    return ok
end

function PedHelpers.get_combat_float(ped: string, param: number | string): (boolean, number)
    if not is_valid_handle(ped) then
        return false, 0.0
    end
    local id = resolve_enum(param, PedHelpers.CombatFloat)
    if id == nil or id < 0 or id > 84 then
        return false, 0.0
    end
    local ok, val = ncall("PED::GET_COMBAT_FLOAT", "h,i32->f32", ped, id)
    if ok and is_finite(val) then
        return true, val
    end
    return false, 0.0
end

function PedHelpers.set_combat_ability(ped: string, ability: number | string): boolean
    if not is_valid_handle(ped) then
        return false
    end
    local id = resolve_enum(ability, PedHelpers.CombatAbility)
    if id == nil or id < 0 or id > 3 then
        return false
    end
    local ok = ncall("PED::SET_PED_COMBAT_ABILITY", "h,i32->", ped, id)
    return ok
end

function PedHelpers.set_combat_movement(ped: string, movement: number | string): boolean
    if not is_valid_handle(ped) then
        return false
    end
    local id = resolve_enum(movement, PedHelpers.CombatMovement)
    if id == nil or id < 0 or id > 3 then
        return false
    end
    local ok = ncall("PED::SET_PED_COMBAT_MOVEMENT", "h,i32->", ped, id)
    return ok
end

function PedHelpers.set_combat_range(ped: string, range: number | string): boolean
    if not is_valid_handle(ped) then
        return false
    end
    local id = resolve_enum(range, PedHelpers.CombatRange)
    if id == nil or id < 0 or id > 3 then
        return false
    end
    local ok = ncall("PED::SET_PED_COMBAT_RANGE", "h,i32->", ped, id)
    return ok
end

function PedHelpers.set_ragdoll_blocking(ped: string, mask: number): boolean
    if not is_valid_handle(ped) or not is_finite(mask) then
        return false
    end
    local clamped = bit32.band(math.floor(mask), PedHelpers.RagdollBlocking.ALL)
    local ok = ncall("PED::SET_RAGDOLL_BLOCKING_FLAGS", "h,u32->", ped, clamped)
    return ok
end

function PedHelpers.clear_ragdoll_blocking(ped: string, mask: number): boolean
    if not is_valid_handle(ped) or not is_finite(mask) then
        return false
    end
    local clamped = bit32.band(math.floor(mask), PedHelpers.RagdollBlocking.ALL)
    local ok = ncall("PED::CLEAR_RAGDOLL_BLOCKING_FLAGS", "h,u32->", ped, clamped)
    return ok
end

function PedHelpers.set_can_ragdoll(ped: string, enabled: boolean): boolean
    if not is_valid_handle(ped) then
        return false
    end
    local ok = ncall("PED::SET_PED_CAN_RAGDOLL", "h,b->", ped, enabled == true)
    return ok
end

function PedHelpers.is_ragdoll(ped: string): boolean
    if not is_valid_handle(ped) then
        return false
    end
    local ok, val = ncall("PED::IS_PED_RAGDOLL", "h->b", ped)
    return ok and val == true
end

-- ---------------------------------------------------------------------------
-- 4. Safe 6-zone armour helpers (never calls broken `PED::SET_PED_ARMOUR`)
-- ---------------------------------------------------------------------------

function PedHelpers.set_armour_zone(
    ped: string,
    zone: number,
    value: number,
    apply_as_damage: boolean?
): boolean
    if not is_valid_handle(ped) or not is_finite(zone) or not is_finite(value) then
        return false
    end
    local z = math.floor(zone)
    if z < 0 or z >= PedHelpers.ArmourZone.COUNT then
        return false
    end
    local amount = math.max(0.0, value)
    local ok = ncall(
        "PED::_FORCE_SET_PED_ARMOUR_ON_BODY_PART",
        "h,f32,i32,b->",
        ped,
        amount,
        z,
        apply_as_damage == true
    )
    return ok
end

function PedHelpers.reset_armour(ped: string): boolean
    if not is_valid_handle(ped) then
        return false
    end
    local ok = ncall("PED::_RESET_BODY_PART_ARMOUR_FOR_PED", "h->", ped)
    return ok
end

-- Sets armour safely across GTA VI 1.0.2.1's 6 body armour zones (0..5).
-- By default `amount` is total armour distributed evenly across all 6 zones.
-- Pass `{ per_zone = true }` to write `amount` directly to every zone, or
-- `{ zones = { [0] = 25, [1] = 50, ... } }` to target specific zones.
function PedHelpers.set_armour(
    ped: string,
    amount: number,
    opts: { per_zone: boolean?, zones: { [number]: number }? }?
): boolean
    if not is_valid_handle(ped) or not is_finite(amount) then
        return false
    end
    if opts ~= nil and type(opts.zones) == "table" then
        local all_ok = true
        for z, val in pairs(opts.zones) do
            if not PedHelpers.set_armour_zone(ped, z, val, false) then
                all_ok = false
            end
        end
        return all_ok
    end
    if amount <= 0.0 then
        return PedHelpers.reset_armour(ped)
    end
    local per_zone_val = if opts ~= nil and opts.per_zone == true
        then amount
        else (amount / PedHelpers.ArmourZone.COUNT)
    local all_ok = true
    for z = 0, PedHelpers.ArmourZone.COUNT - 1 do
        if not PedHelpers.set_armour_zone(ped, z, per_zone_val, false) then
            all_ok = false
        end
    end
    return all_ok
end

function PedHelpers.get_armour(ped: string): (boolean, number)
    if not is_valid_handle(ped) then
        return false, 0.0
    end
    local ok, total = ncall("PED::_GET_PED_TOTAL_ARMOUR", "h->f32", ped)
    if ok and is_finite(total) then
        return true, total
    end
    return false, 0.0
end

function PedHelpers.get_armour_zone(ped: string, zone: number): (boolean, number)
    if not is_valid_handle(ped) or not is_finite(zone) then
        return false, 0.0
    end
    local z = math.floor(zone)
    if z < 0 or z >= PedHelpers.ArmourZone.COUNT then
        return false, 0.0
    end
    local ok, val = ncall("PED::_GET_PED_ARMOUR_ON_BODY_PART", "h,i32->f32", ped, z)
    if ok and is_finite(val) then
        return true, val
    end
    return false, 0.0
end

-- ---------------------------------------------------------------------------
-- 5. Tactical profiles
-- ---------------------------------------------------------------------------

function PedHelpers.apply_tactical_profile(
    ped: string,
    profile: string | TacticalProfile
): (boolean, string?)
    if not is_valid_handle(ped) then
        return false, "invalid ped handle"
    end
    local spec: TacticalProfile?
    if type(profile) == "string" then
        spec = (PedHelpers.TacticalPresets :: { [string]: TacticalProfile })[string.lower(profile)]
        if spec == nil then
            return false, "unknown tactical profile `" .. profile .. "`"
        end
    elseif type(profile) == "table" then
        spec = profile
    else
        return false, "profile must be a preset name or table"
    end

    local p = spec :: TacticalProfile
    local any_applied = false

    if p.ability ~= nil then
        any_applied = PedHelpers.set_combat_ability(ped, p.ability) or any_applied
    end
    if p.movement ~= nil then
        any_applied = PedHelpers.set_combat_movement(ped, p.movement) or any_applied
    end
    if p.range ~= nil then
        any_applied = PedHelpers.set_combat_range(ped, p.range) or any_applied
    end
    if type(p.attributes) == "table" then
        for attr, enabled in pairs(p.attributes) do
            any_applied = PedHelpers.set_combat_attr(ped, attr, enabled == true) or any_applied
        end
    end
    if type(p.floats) == "table" then
        for param, val in pairs(p.floats) do
            any_applied = PedHelpers.set_combat_float(ped, param, val) or any_applied
        end
    end
    if type(p.config_flags) == "table" then
        for flag, enabled in pairs(p.config_flags) do
            any_applied = PedHelpers.set_config_flag(ped, flag, enabled == true) or any_applied
        end
    end
    if p.ragdoll_blocking ~= nil then
        any_applied = PedHelpers.set_ragdoll_blocking(ped, p.ragdoll_blocking) or any_applied
    end
    if p.can_ragdoll ~= nil then
        any_applied = PedHelpers.set_can_ragdoll(ped, p.can_ragdoll) or any_applied
    end
    if p.armour ~= nil then
        any_applied = PedHelpers.set_armour(ped, p.armour, { per_zone = p.armour_per_zone }) or any_applied
    end

    return any_applied, if any_applied then nil else "no tactical settings applied (natives unavailable)"
end

-- ---------------------------------------------------------------------------
-- 6. Cop detection & pool scanning
-- ---------------------------------------------------------------------------

function PedHelpers.is_cop(ped: string): boolean
    if not is_valid_handle(ped) then
        return false
    end
    local ok, cop = ncall("PED::_IS_PED_A_COP", "h->b", ped)
    if ok then
        return cop == true
    end
    local ok_rel, rel = ncall("PED::GET_PED_RELATIONSHIP_GROUP_HASH", "h->u32", ped)
    if ok_rel and type(rel) == "number" then
        return PedHelpers.COP_RELATIONSHIP_GROUPS[rel] == true
    end
    return false
end

local function resolve_origin(origin_or_ped: any): (boolean, number, number, number)
    if origin_or_ped == nil then
        local ok_p, player = ncall("PLAYER::PLAYER_PED_ID", "->h")
        if not ok_p or not is_valid_handle(player) then
            return false, 0, 0, 0
        end
        origin_or_ped = player
    end
    if type(origin_or_ped) == "string" then
        if not is_valid_handle(origin_or_ped) then
            return false, 0, 0, 0
        end
        local ok_c, x, y, z = ncall("ENTITY::GET_ENTITY_COORDS", "h,b->v3", origin_or_ped, true)
        if ok_c and is_finite(x) and is_finite(y) and is_finite(z) then
            return true, x, y, z
        end
        return false, 0, 0, 0
    end
    if type(origin_or_ped) == "table" then
        local x = origin_or_ped.x or origin_or_ped[1]
        local y = origin_or_ped.y or origin_or_ped[2]
        local z = origin_or_ped.z or origin_or_ped[3]
        if is_finite(x) and is_finite(y) and is_finite(z) then
            return true, x, y, z
        end
    end
    return false, 0, 0, 0
end

local function collect_ped_pool(max_count: number): { string }
    local out: { string } = {}
    local ok_n, count = ncall("VISE::_POOL_SNAPSHOT", "i32,i32->i32", 0, max_count)
    if not ok_n or type(count) ~= "number" or count <= 0 then
        return out
    end
    local cap = math.min(math.floor(count), max_count)
    for i = 0, cap - 1 do
        local ok_h, h = ncall("VISE::_POOL_SNAPSHOT_AT", "i32,i32->h", 0, i)
        if ok_h and is_valid_handle(h) then
            table.insert(out, h)
        end
    end
    return out
end

-- Finds law-enforcement peds within `radius` meters of `origin_or_ped` (entity
-- handle, `{ x, y, z }` table, or nil for player ped), sorted nearest-first.
function PedHelpers.find_nearby_cops(
    origin_or_ped: any,
    radius: number,
    opts: {
        include_dead: boolean?,
        max_results: number?,
        pool_limit: number?,
        exclude_ped: string?,
        peds: { string }?,
    }?
): { NearbyCop }
    local results: { NearbyCop } = {}
    if not is_finite(radius) or radius < 0.0 then
        return results
    end
    local ok_o, ox, oy, oz = resolve_origin(origin_or_ped)
    if not ok_o then
        return results
    end

    local o: any = opts or {}
    local include_dead = o.include_dead == true
    local max_results = if is_finite(o.max_results) and o.max_results > 0 then math.floor(o.max_results) else 64
    local pool_limit = if is_finite(o.pool_limit) and o.pool_limit > 0 then math.floor(o.pool_limit) else 256
    local exclude = o.exclude_ped
    if exclude == nil and type(origin_or_ped) == "string" then
        exclude = origin_or_ped
    end

    local candidates: { string } = if type(o.peds) == "table" then o.peds else collect_ped_pool(pool_limit)
    local r2 = radius * radius

    for _, ped in ipairs(candidates) do
        if is_valid_handle(ped) and ped ~= exclude then
            local ok_e, exists = ncall("ENTITY::DOES_ENTITY_EXIST", "h->b", ped)
            if ok_e and exists == true then
                local dead = false
                if not include_dead then
                    local ok_d, is_dead = ncall("ENTITY::IS_ENTITY_DEAD", "h,b->b", ped, false)
                    dead = ok_d and is_dead == true
                end
                if not dead and PedHelpers.is_cop(ped) then
                    local ok_c, px, py, pz = ncall("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
                    if ok_c and is_finite(px) and is_finite(py) and is_finite(pz) then
                        local dx = px - ox
                        local dy = py - oy
                        local dz = pz - oz
                        local d2 = dx * dx + dy * dy + dz * dz
                        if d2 <= r2 then
                            table.insert(results, {
                                ped = ped,
                                x = px,
                                y = py,
                                z = pz,
                                dist = math.sqrt(d2),
                            })
                        end
                    end
                end
            end
        end
    end

    table.sort(results, function(a: NearbyCop, b: NearbyCop): boolean
        return a.dist < b.dist
    end)

    if #results > max_results then
        while #results > max_results do
            table.remove(results)
        end
    end
    return results
end

-- ---------------------------------------------------------------------------
-- 7. Blood & damage zone helpers
-- ---------------------------------------------------------------------------

function PedHelpers.is_bloody(ped: string): boolean
    if not is_valid_handle(ped) then
        return false
    end
    local ok, bloody = ncall("PED::_IS_BLOODY", "h->b", ped)
    return ok and bloody == true
end

-- Fades ped blood/damage on a single zone (0..5) or across all 6 zones when `zone` is nil.
function PedHelpers.fade_blood(ped: string, amount: number?, zone: number?): boolean
    if not is_valid_handle(ped) then
        return false
    end
    local fade = if amount ~= nil then amount else 1.0
    if not is_finite(fade) then
        return false
    end
    fade = math.clamp(fade, 0.0, 1.0)
    if zone ~= nil then
        if not is_finite(zone) then
            return false
        end
        local z = math.floor(zone)
        if z < 0 or z >= PedHelpers.ArmourZone.COUNT then
            return false
        end
        local ok = ncall("PED::_FADE_PED_DAMAGE_BY_ZONE", "h,i32,f32->", ped, z, fade)
        return ok
    end
    local all_ok = true
    for z = 0, PedHelpers.ArmourZone.COUNT - 1 do
        local ok = ncall("PED::_FADE_PED_DAMAGE_BY_ZONE", "h,i32,f32->", ped, z, fade)
        if not ok then
            all_ok = false
        end
    end
    return all_ok
end

function PedHelpers.clear_blood(ped: string, zone: number?): boolean
    if not is_valid_handle(ped) then
        return false
    end
    if zone ~= nil then
        if not is_finite(zone) then
            return false
        end
        local z = math.floor(zone)
        if z < 0 or z >= PedHelpers.ArmourZone.COUNT then
            return false
        end
        local ok = ncall("PED::CLEAR_PED_BLOOD_DAMAGE_BY_ZONE", "h,i32->", ped, z)
        return ok
    end
    local ok = ncall("PED::CLEAR_PED_BLOOD_DAMAGE", "h->", ped)
    return ok
end

return PedHelpers
