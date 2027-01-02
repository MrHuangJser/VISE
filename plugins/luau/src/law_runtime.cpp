#include "law_runtime.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <utility>

namespace vise::luau::law {
namespace {

constexpr uint32_t kInvalidOutfitCollectionSlot = 0xFFFFu;
constexpr int32_t kPoolKindPed = 0;

[[nodiscard]] constexpr uint64_t splitmix64(uint64_t x) noexcept
{
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30u)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27u)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31u);
}

} // namespace

bool pack_recognition_call(vise::NativeCall& call,
                           vise::NativeHandle ped,
                           uint32_t jurisdiction,
                           bool flag_a,
                           bool flag_b,
                           bool flag_c) noexcept
{
    if (!ped.valid())
        return false;
    call = {};
    // Binary-verified 7-cell ABI (0x03E871C0 / 0x03E87270 / 0x03E87320):
    //   +0x00 Ped(16B), +0x10 u32 juris, +0x18 BOOL flag_a, +0x20 UNUSED (0),
    //   +0x28 BOOL flag_b, +0x30 BOOL flag_c.
    return call.push_handle(ped) &&
           call.push_u32(jurisdiction) &&
           call.push_bool(flag_a) &&
           call.push_u64(0u) &&
           call.push_bool(flag_b) &&
           call.push_bool(flag_c);
}

bool pack_absolve_call(vise::NativeCall& call,
                       vise::NativeHandle ped,
                       uint32_t faction,
                       vise::NativeHandle other) noexcept
{
    if (!ped.valid())
        return false;
    call = {};
    // Binary-verified 5-cell ABI (0x03C040E0 / 0x03C041B0):
    //   +0x00 Ped(16B), +0x10 u32 faction, +0x18 Entity(16B) other.
    return call.push_handle(ped) &&
           call.push_u32(faction) &&
           call.push_handle(other);
}

bool pack_los_entity_call(vise::NativeCall& call,
                          vise::NativeHandle ent_a,
                          vise::NativeHandle ent_b,
                          bool flag_a,
                          bool flag_b) noexcept
{
    if (!ent_a.valid() || !ent_b.valid())
        return false;
    call = {};
    // Binary-verified 6-cell ABI (0x03C0D2C0 -> 0x03C2D500):
    //   +0x00 EntA(16B), +0x10 EntB(16B), +0x20 BOOL flag_a, +0x28 BOOL flag_b.
    return call.push_handle(ent_a) &&
           call.push_handle(ent_b) &&
           call.push_bool(flag_a) &&
           call.push_bool(flag_b);
}

bool pack_los_coord_call(vise::NativeCall& call,
                         vise::NativeHandle ent,
                         vise::Vec3 coord,
                         bool flag_a,
                         bool flag_b) noexcept
{
    if (!ent.valid() || !vise::game::is_finite(coord))
        return false;
    call = {};
    // Binary-verified 6-cell ABI (0x03C0D220 -> 0x03C2D580):
    //   +0x00 Ent(16B), +0x10 Vec3(16B), +0x20 BOOL flag_a, +0x28 BOOL flag_b.
    return call.push_handle(ent) &&
           call.push_vec3(coord) &&
           call.push_bool(flag_a) &&
           call.push_bool(flag_b);
}

bool pack_ground_z_call(vise::NativeCall& call,
                        vise::Vec3 probe,
                        float* out_z,
                        vise::game::AlignedVec3* out_normal) noexcept
{
    if (!vise::game::is_finite(probe) || out_z == nullptr)
        return false;
    if (out_normal != nullptr && !is_aligned_16(out_normal))
        return false;
    call = {};
    return call.push_vec3(probe) &&
           call.push_u64(static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(out_z))) &&
           call.push_u64(static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(out_normal)));
}

bool pack_insert_incident_location_call(vise::NativeCall& call,
                                        int32_t incident_id,
                                        const IncidentLocationDesc* desc) noexcept
{
    if (incident_id < 0 || desc == nullptr || !is_aligned_16(desc) ||
        !vise::game::is_finite(desc->to_vec3())) {
        return false;
    }
    call = {};
    // Binary-verified 2-cell ABI (0x03E827B0 -> 0x02F42760):
    //   +0x00 i32 incidentId, +0x08 const IncidentLocationDesc* (48B, alignas(16)).
    return call.push_i32(incident_id) &&
           call.push_u64(static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(desc)));
}

bool pack_shape_test_result_material_call(vise::NativeCall& call,
                                          int32_t shape_handle,
                                          int32_t* out_hit,
                                          vise::game::AlignedVec3* out_coords,
                                          vise::game::AlignedVec3* out_normal,
                                          uint32_t* out_material,
                                          vise::NativeHandle* out_entity) noexcept
{
    if (shape_handle == 0 || !out_hit || !out_coords || !out_normal || !out_material || !out_entity)
        return false;
    if (!is_aligned_16(out_coords) || !is_aligned_16(out_normal))
        return false;
    call = {};
    return call.push_i32(shape_handle) &&
           call.push_u64(static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(out_hit))) &&
           call.push_u64(static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(out_coords))) &&
           call.push_u64(static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(out_normal))) &&
           call.push_u64(static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(out_material))) &&
           call.push_u64(static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(out_entity)));
}

bool pack_shape_test_result_call(vise::NativeCall& call,
                                 int32_t shape_handle,
                                 int32_t* out_hit,
                                 vise::game::AlignedVec3* out_coords,
                                 vise::game::AlignedVec3* out_normal,
                                 vise::NativeHandle* out_entity,
                                 bool p5) noexcept
{
    if (shape_handle == 0 || !out_hit || !out_coords || !out_normal || !out_entity)
        return false;
    if (!is_aligned_16(out_coords) || !is_aligned_16(out_normal))
        return false;
    call = {};
    return call.push_i32(shape_handle) &&
           call.push_u64(static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(out_hit))) &&
           call.push_u64(static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(out_coords))) &&
           call.push_u64(static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(out_normal))) &&
           call.push_u64(static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(out_entity))) &&
           call.push_bool(p5);
}

vise::Vec3 camera_ray_end(vise::Vec3 cam_pos, vise::Vec3 cam_rot_rad, float max_dist) noexcept
{
    const float clamped =
        std::isfinite(max_dist) ? std::clamp(max_dist, 0.1f, kMaxCameraRaycastDist) : kDefaultCameraRaycastDist;
    const vise::Vec3 fwd = vise::game::rot_rad_to_forward(cam_rot_rad);
    return {
        cam_pos.x + fwd.x * clamped,
        cam_pos.y + fwd.y * clamped,
        cam_pos.z + fwd.z * clamped,
    };
}

uint64_t compute_outfit_fingerprint_hash(uint32_t equipped_outfit_hash,
                                         const uint64_t* item_pairs,
                                         std::size_t count)
{
    std::vector<uint64_t> sorted;
    if (item_pairs != nullptr && count > 0u) {
        const std::size_t clamped = std::min(count, kMaxOutfitFingerprintItems);
        sorted.assign(item_pairs, item_pairs + clamped);
        std::sort(sorted.begin(), sorted.end());
    }
    uint64_t acc = 0xCBF29CE484222325ull;
    acc ^= splitmix64(static_cast<uint64_t>(equipped_outfit_hash));
    acc *= 0x100000001B3ull;
    acc ^= splitmix64(static_cast<uint64_t>(sorted.size()));
    acc *= 0x100000001B3ull;
    for (const uint64_t pair : sorted) {
        acc ^= splitmix64(pair);
        acc *= 0x100000001B3ull;
    }
    return splitmix64(acc);
}

std::string format_fingerprint_hex(uint64_t value)
{
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out(18u, '0');
    out[0] = '0';
    out[1] = 'x';
    for (std::size_t i = 0u; i < 16u; ++i) {
        const unsigned shift = static_cast<unsigned>((15u - i) * 4u);
        out[2u + i] = kHex[(value >> shift) & 0x0Fu];
    }
    return out;
}

// ---------------------------------------------------------------------------
// Host-backed runtime operations
// ---------------------------------------------------------------------------

vise::NativeHandle resolve_ped_or_player(vise::Host host,
                                         std::optional<vise::NativeHandle> explicit_ped) noexcept
{
    if (explicit_ped.has_value())
        return *explicit_ped;
    if (!host || !host.has_natives())
        return {};
    const vise::game::NativeInvoker inv(host);
    auto ped = inv.call<vise::NativeHandle>(vise::natives::PLAYER::PLAYER_PED_ID);
    if (!ped.valid())
        ped = inv.call<vise::NativeHandle>(vise::natives::PLAYER::GET_PLAYER_PED, int32_t{0});
    return ped;
}

int32_t get_stars(vise::Host host, vise::NativeHandle ped) noexcept
{
    if (!host || !host.has_natives() || !ped.valid())
        return 0;
    const vise::game::NativeInvoker inv(host);
    if (const auto direct = inv.try_call<int32_t>(vise::natives::PLAYER::GET_PLAYER_WANTED_LEVEL, ped))
        return clamp_wanted_level(*direct);

    // Fallback to VISE::_LAW_GET_PED_STATE (h -> b, i32 stars, i32 score, i32 pursuers).
    vise::NativeCall nc{};
    if (nc.push_handle(ped) && host.invoke_native(kViseLawGetPedState, nc) == VISE_OK &&
        nc.ctx.return_count >= 2u && nc.return_bool(0u)) {
        return clamp_wanted_level(nc.return_i32(1u));
    }
    return 0;
}

bool set_stars(vise::Host host, vise::NativeHandle ped, int32_t level) noexcept
{
    if (!host || !host.has_natives() || !ped.valid())
        return false;
    const vise::game::NativeInvoker inv(host);
    return inv.invoke_void(vise::natives::PLAYER::SET_PLAYER_WANTED_LEVEL, ped,
                           clamp_wanted_level(level));
}

int32_t get_max_stars(vise::Host host) noexcept
{
    if (!host || !host.has_natives())
        return kMaxWantedLevel;
    const vise::game::NativeInvoker inv(host);
    if (const auto direct = inv.try_call<int32_t>(vise::natives::PLAYER::GET_MAX_WANTED_LEVEL))
        return clamp_wanted_level(*direct);
    if (const auto builtin = inv.try_call<int32_t>(kViseLawGetMaxWanted);
        builtin.has_value() && *builtin >= 0) {
        return clamp_wanted_level(*builtin);
    }
    return kMaxWantedLevel;
}

bool set_max_stars(vise::Host host, int32_t max_level) noexcept
{
    if (!host || !host.has_natives())
        return false;
    const vise::game::NativeInvoker inv(host);
    return inv.invoke_void(vise::natives::PLAYER::SET_MAX_WANTED_LEVEL,
                           clamp_wanted_level(max_level));
}

int32_t get_score(vise::Host host, vise::NativeHandle ped) noexcept
{
    if (!host || !host.has_natives() || !ped.valid())
        return 0;
    const vise::game::NativeInvoker inv(host);
    if (const auto direct = inv.try_call<int32_t>(vise::natives::LAW::GET_WANTED_SCORE, ped))
        return *direct;
    vise::NativeCall nc{};
    if (nc.push_handle(ped) && host.invoke_native(kViseLawGetPedState, nc) == VISE_OK &&
        nc.ctx.return_count >= 3u && nc.return_bool(0u)) {
        return nc.return_i32(2u);
    }
    return 0;
}

bool clear_wanted(vise::Host host, vise::NativeHandle ped) noexcept
{
    if (!host || !host.has_natives() || !ped.valid())
        return false;
    const vise::game::NativeInvoker inv(host);
    return inv.invoke_void(vise::natives::PLAYER::CLEAR_PLAYER_WANTED_LEVEL, ped);
}

bool set_difficulty(vise::Host host, vise::NativeHandle ped, float difficulty) noexcept
{
    if (!host || !host.has_natives() || !ped.valid() || !is_valid_difficulty(difficulty))
        return false;
    const vise::game::NativeInvoker inv(host);
    return inv.invoke_void(vise::natives::LAW::_SET_WANTED_LEVEL_DIFFICULTY_FOR_PED, ped,
                           difficulty);
}

LawIncidentInfo get_incident(vise::Host host,
                             vise::NativeHandle ped,
                             int32_t slot,
                             bool include_inactive) noexcept
{
    LawIncidentInfo out{};
    if (!host || !host.has_natives() || !ped.valid() || slot < 0)
        return out;
    const vise::game::NativeInvoker inv(host);

    if (const auto id = inv.try_call<int32_t>(vise::natives::LAW::_GET_WANTED_INCIDENT_FOR_PED,
                                              ped, slot, include_inactive)) {
        out.id = *id;
    } else if (slot == 0 && !include_inactive) {
        if (const auto fallback_id = inv.try_call<int32_t>(kViseLawGetPedIncidentId, ped);
            fallback_id.has_value() && *fallback_id > 0) {
            out.id = *fallback_id;
        }
    }

    if (const auto active = inv.try_call<bool>(vise::natives::LAW::IS_LAW_INCIDENT_ACTIVE,
                                               ped, slot, include_inactive)) {
        out.active = *active;
    }
    if (const auto evasion = inv.try_call<int32_t>(vise::natives::LAW::_GET_EVASION_STATE_FOR_PED,
                                                   ped, slot, include_inactive)) {
        out.evasion_state = *evasion;
    }
    if (const auto spotted = inv.try_call<bool>(vise::natives::LAW::_GET_IS_PED_SPOTTED_BY_LAW,
                                                ped, slot)) {
        out.spotted = *spotted;
    }
    if (const auto lost = inv.try_call<bool>(vise::natives::LAW::_HAS_LAW_LOST_TRACK_OF_PED, ped))
        out.lost_track = *lost;
    if (const auto since = inv.try_call<float>(vise::natives::LAW::_GET_TIME_SINCE_LAST_SEEN_BY_LAW,
                                               ped, slot, include_inactive)) {
        out.time_since_last_seen = *since;
    }
    if (const auto pursuers = inv.try_call<uint32_t>(vise::natives::LAW::_GET_NUM_LAW_PURSUERS, ped)) {
        out.pursuers = *pursuers;
    } else {
        vise::NativeCall nc{};
        if (nc.push_handle(ped) && host.invoke_native(kViseLawGetPedState, nc) == VISE_OK &&
            nc.ctx.return_count >= 4u && nc.return_bool(0u)) {
            const int32_t count = nc.return_i32(3u);
            out.pursuers = count > 0 ? static_cast<uint32_t>(count) : 0u;
        }
    }
    if (const auto last_saw = inv.try_call<vise::NativeHandle>(
            vise::natives::LAW::_GET_LAW_PED_THAT_LAST_SAW_PED, ped, slot, include_inactive)) {
        out.last_saw_ped = *last_saw;
    }
    if (out.id >= 0) {
        if (const auto sr = inv.try_call<float>(
                vise::natives::LAW::_GET_WANTED_INCIDENT_SEARCH_RADIUS, out.id)) {
            out.search_radius = *sr;
        }
        // Binary-verified: LAW::_GET_WANTED_INCIDENT_RADIUS (0xA738577037841648) takes incidentId
        // and calls 0x00F4BC40 -> 0x00F4BDE0 for the incident's response radius.
        if (const auto rr = inv.try_call<float>(
                vise::natives::LAW::_GET_WANTED_INCIDENT_RADIUS, out.id)) {
            out.response_radius = *rr;
        }
    }
    return out;
}

LawRecognitionInfo get_recognition(vise::Host host,
                                   vise::NativeHandle ped,
                                   uint32_t jurisdiction) noexcept
{
    LawRecognitionInfo out{};
    if (!host || !host.has_natives() || !ped.valid())
        return out;

    const auto query_one = [host, ped, jurisdiction](uint64_t hash) noexcept -> uint32_t {
        vise::NativeCall call{};
        if (!pack_recognition_call(call, ped, jurisdiction, true, false, false))
            return kRecognitionUnrecognized;
        if (host.invoke_native(hash, call) != VISE_OK)
            return kRecognitionUnrecognized;
        return static_cast<uint32_t>(call.return_u64());
    };

    out.appearance = query_one(vise::natives::LAW::_GET_RECOGNITION_STATE_FOR_PED_APPEARANCE);
    out.identity = query_one(vise::natives::LAW::_GET_RECOGNITION_STATE_FOR_PED_IDENTITY);
    out.vehicle = query_one(vise::natives::LAW::_GET_RECOGNITION_STATE_FOR_PED_VEHICLE);
    out.appearance_recognized = is_recognized_state(out.appearance);
    out.identity_recognized = is_recognized_state(out.identity);
    out.vehicle_recognized = is_recognized_state(out.vehicle);
    return out;
}

bool configure_clothing_heat(vise::Host host, uint32_t slot, uint32_t id, bool enabled) noexcept
{
    if (!host || !host.has_natives())
        return false;
    return vise::game::NativeInvoker(host).invoke_void(
        vise::natives::LAW::_CONFIGURE_CLOTHING_HEAT, slot, id, enabled);
}

bool apply_appearance_heat(vise::Host host, uint32_t slot, uint32_t id, bool enabled) noexcept
{
    if (!host || !host.has_natives())
        return false;
    return vise::game::NativeInvoker(host).invoke_void(
        vise::natives::LAW::_APPLY_APPEARANCE_HEAT, slot, id, enabled);
}

bool absolve_crimes(vise::Host host,
                    vise::NativeHandle ped,
                    uint32_t faction,
                    vise::NativeHandle other) noexcept
{
    if (!host || !host.has_natives())
        return false;
    vise::NativeCall call{};
    if (!pack_absolve_call(call, ped, faction, other))
        return false;
    return host.invoke_native(vise::natives::LAW::_ABSOLVE_PED_CRIMES, call) == VISE_OK;
}

bool absolve_recognition(vise::Host host,
                         vise::NativeHandle ped,
                         uint32_t faction,
                         vise::NativeHandle other) noexcept
{
    if (!host || !host.has_natives())
        return false;
    vise::NativeCall call{};
    if (!pack_absolve_call(call, ped, faction, other))
        return false;
    return host.invoke_native(vise::natives::LAW::_ABSOLVE_PED_RECOGNITION, call) == VISE_OK;
}

bool clear_crime_record(vise::Host host, vise::NativeHandle ped, bool flag) noexcept
{
    if (!host || !host.has_natives() || !ped.valid())
        return false;
    return vise::game::NativeInvoker(host).invoke_void(
        vise::natives::LAW::_CLEAR_CRIME_RECORD_FOR_PED, ped, flag);
}

bool discard_crimes(vise::Host host, vise::NativeHandle ped) noexcept
{
    if (!host || !host.has_natives() || !ped.valid())
        return false;
    return vise::game::NativeInvoker(host).invoke_void(
        vise::natives::LAW::_DISCARD_CRIMES_OF_PED, ped);
}

bool end_response(vise::Host host, vise::NativeHandle ped) noexcept
{
    if (!host || !host.has_natives() || !ped.valid())
        return false;
    return vise::game::NativeInvoker(host).invoke_void(
        vise::natives::LAW::_END_LAW_RESPONSE_FOR_PED, ped);
}

bool suppress_crime_this_frame(vise::Host host,
                               vise::NativeHandle ped,
                               int32_t max_sev,
                               uint32_t crime_hash,
                               int32_t min_sev,
                               int32_t flags) noexcept
{
    if (!host || !host.has_natives() || !ped.valid() || !is_valid_crime_severity(max_sev, min_sev))
        return false;
    return vise::game::NativeInvoker(host).invoke_void(
        vise::natives::LAW::SUPPRESS_CRIME_THIS_FRAME, ped, crime_hash, max_sev, min_sev, flags);
}

bool set_ignore(vise::Host host, vise::NativeHandle ped, const LawIgnoreOptions& opts) noexcept
{
    if (!host || !host.has_natives() || !ped.valid())
        return false;
    const vise::game::NativeInvoker inv(host);
    bool applied = false;
    bool all_ok = true;

    const auto apply = [&](const std::optional<bool>& opt, uint64_t hash, bool invert = false) {
        if (!opt.has_value())
            return;
        applied = true;
        const bool val = invert ? !(*opt) : *opt;
        if (!inv.invoke_void(hash, ped, val))
            all_ok = false;
    };

    apply(opts.police, vise::natives::PLAYER::SET_POLICE_IGNORE_PLAYER);
    apply(opts.everyone, vise::natives::PLAYER::SET_EVERYONE_IGNORE_PLAYER);
    apply(opts.law, vise::natives::LAW::_SET_LAW_IGNORE_PED);
    apply(opts.all_law, vise::natives::LAW::_SET_ALL_LAW_IGNORE_PED);
    apply(opts.all_police, vise::natives::LAW::_SET_ALL_POLICE_IGNORE_PED);
    apply(opts.force_law, vise::natives::LAW::_SET_FORCE_LAW_IGNORE_PED);
    apply(opts.ambient, vise::natives::LAW::_SET_AMBIENT_LAW_IGNORE_PED);
    apply(opts.witnesses, vise::natives::LAW::_SUPPRESS_WITNESSES_FOR_PED);
    apply(opts.witness_reports, vise::natives::LAW::_SUPPRESS_WITNESS_REPORTS_FOR_PED);
    apply(opts.detection, vise::natives::LAW::_SUPPRESS_LAW_DETECTION_FOR_PED);
    apply(opts.reactions, vise::natives::LAW::_SUPPRESS_LAW_REACTIONS_TO_PED);
    apply(opts.ped_crimes, vise::natives::LAW::_SET_ALL_PEDS_IGNORE_PED_CRIMES);
    // arrest=true means ignore/disable arrest => _SET_CAN_LAW_ARREST_PED(ped, false).
    apply(opts.arrest, vise::natives::LAW::_SET_CAN_LAW_ARREST_PED, true);
    return applied && all_ok;
}

bool set_escape_time(vise::Host host,
                     int32_t incident_id,
                     double seconds,
                     bool include_inactive) noexcept
{
    if (!host || !host.has_natives() || incident_id < 0)
        return false;
    const auto ms = seconds_to_escape_time_ms(seconds);
    if (!ms.has_value())
        return false;
    return vise::game::NativeInvoker(host).invoke_void(
        vise::natives::LAW::_SET_WANTED_ESCAPE_TIME, incident_id, *ms, include_inactive);
}

bool reset_escape_time(vise::Host host, int32_t incident_id, bool include_inactive) noexcept
{
    if (!host || !host.has_natives() || incident_id < 0)
        return false;
    const auto res = vise::game::NativeInvoker(host).try_call<int32_t>(
        vise::natives::LAW::_RESET_WANTED_ESCAPE_TIME, incident_id, include_inactive);
    return res.has_value();
}

bool set_last_seen(vise::Host host, int32_t incident_id, vise::Vec3 pos) noexcept
{
    if (!host || !host.has_natives() || incident_id < 0 || !vise::game::is_finite(pos))
        return false;
    return vise::game::NativeInvoker(host).invoke_void(
        vise::natives::LAW::_SET_INCIDENT_LAST_SEEN_COORDS, incident_id, pos);
}

bool set_area_radius(vise::Host host,
                     int32_t incident_id,
                     float radius,
                     bool include_inactive) noexcept
{
    if (!host || !host.has_natives() || incident_id < 0 || !std::isfinite(radius) || radius < 0.0f)
        return false;
    return vise::game::NativeInvoker(host).invoke_void(
        vise::natives::LAW::_SET_WANTED_AREA_RADIUS, incident_id, radius, include_inactive);
}

bool set_dispatch_delay(vise::Host host, int32_t incident_id, float seconds) noexcept
{
    if (!host || !host.has_natives() || incident_id < 0 || !std::isfinite(seconds) || seconds < 0.0f)
        return false;
    return vise::game::NativeInvoker(host).invoke_void(
        vise::natives::LAW::_SET_CRIME_INCIDENT_DISPATCH_DELAY, incident_id, seconds);
}

bool set_active_pursuit(vise::Host host, int32_t incident_id, bool enabled) noexcept
{
    if (!host || !host.has_natives() || incident_id < 0)
        return false;
    return vise::game::NativeInvoker(host).invoke_void(
        vise::natives::LAW::_SET_WANTED_ACTIVE_PURSUIT, incident_id, enabled);
}

bool set_chase_enabled(vise::Host host, int32_t incident_id, bool enabled) noexcept
{
    if (!host || !host.has_natives() || incident_id < 0)
        return false;
    return vise::game::NativeInvoker(host).invoke_void(
        vise::natives::LAW::_SET_WANTED_CHASE_ENABLED, incident_id, enabled);
}

bool set_search_enabled(vise::Host host, int32_t incident_id, bool enabled) noexcept
{
    if (!host || !host.has_natives() || incident_id < 0)
        return false;
    return vise::game::NativeInvoker(host).invoke_void(
        vise::natives::LAW::_SET_WANTED_DISPATCH_SEARCH_ENABLED, incident_id, enabled);
}

bool set_dispatch_cops(vise::Host host, int32_t incident_id, bool enabled) noexcept
{
    if (!host || !host.has_natives() || incident_id < 0)
        return false;
    return vise::game::NativeInvoker(host).invoke_void(
        vise::natives::PLAYER::SET_DISPATCH_COPS_FOR_PLAYER, incident_id, enabled);
}

uint32_t insert_location(vise::Host host, int32_t incident_id, vise::Vec3 pos) noexcept
{
    if (!host || !host.has_natives())
        return 0u;
    alignas(16) const IncidentLocationDesc desc = IncidentLocationDesc::from_vec3(pos);
    vise::NativeCall call{};
    if (!pack_insert_incident_location_call(call, incident_id, &desc))
        return 0u;
    if (host.invoke_native(vise::natives::LAW::_INSERT_INCIDENT_LOCATION, call) != VISE_OK)
        return 0u;
    return static_cast<uint32_t>(call.return_u64());
}

bool remove_location(vise::Host host, int32_t incident_id, uint32_t location_id) noexcept
{
    if (!host || !host.has_natives() || incident_id < 0)
        return false;
    const auto res = vise::game::NativeInvoker(host).try_call<bool>(
        vise::natives::LAW::_REMOVE_INCIDENT_LOCATION, incident_id, location_id);
    return res.has_value() && *res;
}

bool escalate_incident(vise::Host host, int32_t incident_id, bool include_inactive) noexcept
{
    if (!host || !host.has_natives() || incident_id < 0)
        return false;
    return vise::game::NativeInvoker(host).invoke_void(
        vise::natives::LAW::_ESCALATE_INCIDENT_RESPONSE, incident_id, include_inactive);
}

uint32_t get_jurisdiction(vise::Host host, vise::NativeHandle ped) noexcept
{
    if (!host || !host.has_natives() || !ped.valid())
        return 0u;
    return vise::game::NativeInvoker(host).call<uint32_t>(
        vise::natives::LAW::_GET_JURISDICTION_OF_PED, ped);
}

bool is_in_crime_area(vise::Host host, vise::NativeHandle ped, uint32_t faction_type) noexcept
{
    if (!host || !host.has_natives() || !ped.valid())
        return false;
    return vise::game::NativeInvoker(host).call<bool>(
        vise::natives::LAW::_IS_ENTITY_IN_ANY_CRIME_AREA_OF_FACTION_TYPE, ped, faction_type);
}

bool is_trespassing(vise::Host host, vise::NativeHandle ped, uint32_t area_mask) noexcept
{
    if (!host || !host.has_natives() || !ped.valid())
        return false;
    const uint32_t effective_mask = (area_mask & 7u) != 0u ? (area_mask & 7u) : kDefaultTrespassingAreaMask;
    return vise::game::NativeInvoker(host).call<bool>(
        vise::natives::LAW::_IS_TRESPASSING_IN_ANY_AREA, ped, effective_mask);
}

bool witnesses_active(vise::Host host, vise::NativeHandle ped) noexcept
{
    if (!host || !host.has_natives() || !ped.valid())
        return false;
    return vise::game::NativeInvoker(host).call<bool>(
        vise::natives::LAW::ARE_WITNESSES_ACTIVE, ped);
}

int32_t get_threat_state(vise::Host host, vise::NativeHandle ped) noexcept
{
    if (!host || !host.has_natives() || !ped.valid())
        return 0;
    const vise::game::NativeInvoker inv(host);
    if (const auto direct = inv.try_call<int32_t>(vise::natives::LAW::_GET_THREAT_STATE_OF_PED, ped))
        return *direct;
    if (const auto builtin = inv.try_call<int32_t>(kViseLawGetThreatState, ped))
        return *builtin;
    return 0;
}

std::optional<uint32_t> get_law_flags(vise::Host host, vise::NativeHandle ped) noexcept
{
    if (!host || !host.has_natives() || !ped.valid())
        return std::nullopt;
    vise::NativeCall nc{};
    if (!nc.push_handle(ped) || host.invoke_native(kViseLawGetPedFlags, nc) != VISE_OK ||
        nc.ctx.return_count < 2u || !nc.return_bool(0u)) {
        return std::nullopt;
    }
    return static_cast<uint32_t>(nc.return_u64(1u));
}

std::vector<vise::NativeHandle> get_cops_in_radius(vise::Host host,
                                                   vise::Vec3 center,
                                                   float radius,
                                                   int32_t max_results)
{
    std::vector<vise::NativeHandle> result;
    if (!host || !host.has_natives() || !vise::game::is_finite(center) ||
        !std::isfinite(radius) || radius <= 0.0f) {
        return result;
    }
    const int32_t cap = std::clamp(max_results, 1, kMaxCopsInRadiusCap);
    const vise::game::NativeInvoker inv(host);
    const auto count = inv.try_call<int32_t>(kVisePoolSnapshot, kPoolKindPed);
    if (!count.has_value() || *count <= 0)
        return result;

    const float radius_sq = radius * radius;
    std::vector<std::pair<float, vise::NativeHandle>> hits;
    hits.reserve(static_cast<std::size_t>(std::min<int32_t>(*count, cap)));

    for (int32_t i = 0; i < *count; ++i) {
        const auto ped = inv.call<vise::NativeHandle>(kVisePoolSnapshotAt, kPoolKindPed, i);
        if (!ped.valid())
            continue;
        if (!inv.call<bool>(vise::natives::PED::_IS_PED_A_COP, ped))
            continue;
        const auto coords = inv.try_call<vise::Vec3>(
            vise::natives::ENTITY::GET_ENTITY_COORDS, ped, true);
        if (!coords.has_value() || !vise::game::is_finite(*coords))
            continue;
        const float dx = coords->x - center.x;
        const float dy = coords->y - center.y;
        const float dz = coords->z - center.z;
        const float dist_sq = dx * dx + dy * dy + dz * dz;
        if (dist_sq <= radius_sq)
            hits.emplace_back(dist_sq, ped);
    }

    std::sort(hits.begin(), hits.end(),
              [](const auto& a, const auto& b) noexcept { return a.first < b.first; });
    const std::size_t out_n = std::min<std::size_t>(hits.size(), static_cast<std::size_t>(cap));
    result.reserve(out_n);
    for (std::size_t i = 0u; i < out_n; ++i)
        result.push_back(hits[i].second);
    return result;
}

// ---------------------------------------------------------------------------
// Ped blood / dirt / wetness / perception / outfit fingerprint
// ---------------------------------------------------------------------------

bool ped_is_bloody(vise::Host host, vise::NativeHandle ped) noexcept
{
    if (!host || !host.has_natives() || !ped.valid())
        return false;
    return vise::game::NativeInvoker(host).call<bool>(vise::natives::PED::_IS_BLOODY, ped);
}

bool ped_is_dirty(vise::Host host, vise::NativeHandle ped) noexcept
{
    if (!host || !host.has_natives() || !ped.valid())
        return false;
    return vise::game::NativeInvoker(host).call<bool>(vise::natives::PED::_IS_DIRTY, ped);
}

bool ped_fade_damage_zone(vise::Host host,
                          vise::NativeHandle ped,
                          int32_t zone,
                          float rate) noexcept
{
    if (!host || !host.has_natives() || !ped.valid() || !std::isfinite(rate))
        return false;
    return vise::game::NativeInvoker(host).invoke_void(
        vise::natives::PED::_FADE_PED_DAMAGE_BY_ZONE, ped, zone, rate);
}

bool ped_clear_blood(vise::Host host, vise::NativeHandle ped) noexcept
{
    if (!host || !host.has_natives() || !ped.valid())
        return false;
    return vise::game::NativeInvoker(host).invoke_void(
        vise::natives::PED::CLEAR_PED_BLOOD_DAMAGE, ped);
}

bool ped_clear_blood_zone(vise::Host host, vise::NativeHandle ped, int32_t zone) noexcept
{
    if (!host || !host.has_natives() || !ped.valid())
        return false;
    return vise::game::NativeInvoker(host).invoke_void(
        vise::natives::PED::CLEAR_PED_BLOOD_DAMAGE_BY_ZONE, ped, zone);
}

bool ped_apply_blood_zone(vise::Host host,
                          vise::NativeHandle ped,
                          float amount,
                          float p2,
                          float p3,
                          float max_cap) noexcept
{
    if (!host || !host.has_natives() || !ped.valid() ||
        !std::isfinite(amount) || !std::isfinite(p2) ||
        !std::isfinite(p3) || !std::isfinite(max_cap)) {
        return false;
    }
    // Binary-verified 6-cell ABI (0x04BC6910 -> 0x04BEF5D0 -> 0x006CF720):
    //   +0x00 Ped(16B), +0x10 f32 amount, +0x18 f32 p2, +0x20 f32 p3, +0x28 f32 max_cap.
    return vise::game::NativeInvoker(host).invoke_void(
        vise::natives::PED::APPLY_PED_BLOOD_DAMAGE_BY_ZONE, ped, amount, p2, p3, max_cap);
}

float ped_dirt_level(vise::Host host, vise::NativeHandle ped) noexcept
{
    if (!host || !host.has_natives() || !ped.valid())
        return 0.0f;
    return vise::game::NativeInvoker(host).call<float>(vise::natives::PED::_GET_PED_DIRT_LEVEL, ped);
}

bool ped_set_dirt_level(vise::Host host, vise::NativeHandle ped, float level) noexcept
{
    if (!host || !host.has_natives() || !ped.valid() || !std::isfinite(level))
        return false;
    return vise::game::NativeInvoker(host).invoke_void(
        vise::natives::PED::_SET_OUTFIT_DIRT_LEVEL, ped, clamp_unit_float(level));
}

float ped_wetness_level(vise::Host host, vise::NativeHandle ped) noexcept
{
    if (!host || !host.has_natives() || !ped.valid())
        return 0.0f;
    return vise::game::NativeInvoker(host).call<float>(
        vise::natives::PED::_GET_PED_WETNESS_LEVEL, ped);
}

bool ped_set_wetness_level(vise::Host host, vise::NativeHandle ped, float level) noexcept
{
    if (!host || !host.has_natives() || !ped.valid() || !std::isfinite(level))
        return false;
    return vise::game::NativeInvoker(host).invoke_void(
        vise::natives::PED::_SET_OUTFIT_WETNESS_LEVEL, ped, clamp_unit_float(level));
}

float ped_seeing_range(vise::Host host, vise::NativeHandle ped) noexcept
{
    if (!host || !host.has_natives() || !ped.valid())
        return 0.0f;
    return vise::game::NativeInvoker(host).call<float>(
        vise::natives::PED::_GET_PED_SEEING_RANGE, ped);
}

bool ped_is_cop(vise::Host host, vise::NativeHandle ped) noexcept
{
    if (!host || !host.has_natives() || !ped.valid())
        return false;
    return vise::game::NativeInvoker(host).call<bool>(vise::natives::PED::_IS_PED_A_COP, ped);
}

std::optional<std::string> ped_outfit_fingerprint(vise::Host host, vise::NativeHandle ped)
{
    if (!host || !host.has_natives() || !ped.valid())
        return std::nullopt;
    const vise::game::NativeInvoker inv(host);

    const auto equipped = inv.try_call<uint32_t>(
        vise::natives::PED::_GET_EQUIPPED_OUTFIT_FOR_PED, ped);
    const uint32_t equipped_hash = equipped.value_or(0u);
    bool observed_any = equipped.has_value();

    std::vector<uint64_t> pairs;
    const auto col = inv.try_call<uint32_t>(vise::natives::MISC::_REQUEST_OUTFIT_COLLECTION);
    if (col.has_value() && (*col & kInvalidOutfitCollectionSlot) != kInvalidOutfitCollectionSlot) {
        struct CollectionGuard {
            vise::game::NativeInvoker invoker;
            uint32_t handle;
            ~CollectionGuard() noexcept
            {
                (void)invoker.invoke_void(vise::natives::MISC::_RELEASE_OUTFIT_COLLECTION, handle);
            }
        } guard{inv, *col};

        const auto copied = inv.try_call<bool>(
            vise::natives::MISC::_COPY_PED_OUTFIT_TO_COLLECTION, ped, *col);
        if (copied.has_value() && *copied) {
            observed_any = true;
            for (int32_t idx = 0; idx < static_cast<int32_t>(kMaxOutfitFingerprintItems); ++idx) {
                const auto item_pair = inv.try_call<uint64_t>(
                    kViseGetOutfitCollectionItem, static_cast<int32_t>(*col), idx);
                if (!item_pair.has_value() || *item_pair == 0u)
                    break;
                pairs.push_back(*item_pair);
            }
        }
    }

    if (!observed_any)
        return std::nullopt;

    const uint64_t digest = compute_outfit_fingerprint_hash(equipped_hash, pairs.data(), pairs.size());
    return format_fingerprint_hex(digest);
}

// ---------------------------------------------------------------------------
// 16-byte aligned raycast & ground-Z probes
// ---------------------------------------------------------------------------

bool raycast_has_los(vise::Host host,
                     vise::NativeHandle ent_a,
                     vise::NativeHandle ent_b,
                     bool flag_a,
                     bool flag_b) noexcept
{
    if (!host || !host.has_natives())
        return false;
    vise::NativeCall call{};
    if (!pack_los_entity_call(call, ent_a, ent_b, flag_a, flag_b))
        return false;
    if (host.invoke_native(vise::natives::ENTITY::HAS_ENTITY_CLEAR_LOS_TO_ENTITY, call) != VISE_OK)
        return false;
    return call.return_bool();
}

bool raycast_has_los_to_coord(vise::Host host,
                              vise::NativeHandle ent,
                              vise::Vec3 coord,
                              bool flag_a,
                              bool flag_b) noexcept
{
    if (!host || !host.has_natives())
        return false;
    vise::NativeCall call{};
    if (!pack_los_coord_call(call, ent, coord, flag_a, flag_b))
        return false;
    if (host.invoke_native(vise::natives::ENTITY::HAS_ENTITY_CLEAR_LOS_TO_COORD, call) != VISE_OK)
        return false;
    return call.return_bool();
}

GroundProbeResult raycast_ground_z(vise::Host host, vise::Vec3 probe) noexcept
{
    GroundProbeResult out{};
    if (!host || !host.has_natives())
        return out;
    float gz = 0.0f;
    alignas(16) vise::game::AlignedVec3 normal{};
    vise::NativeCall call{};
    if (!pack_ground_z_call(call, probe, &gz, &normal))
        return out;
    if (host.invoke_native(vise::natives::MISC::GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD, call) != VISE_OK)
        return out;
    if (!call.return_bool())
        return out;
    out.found = true;
    out.z = gz;
    out.normal = normal.to_vec3();
    return out;
}

RaycastProbeResult raycast_probe(vise::Host host,
                                 vise::Vec3 from,
                                 vise::Vec3 to,
                                 int32_t flags,
                                 vise::NativeHandle ignore_entity,
                                 int32_t options) noexcept
{
    RaycastProbeResult out{};
    if (!host || !host.has_natives() ||
        !vise::game::is_finite(from) || !vise::game::is_finite(to)) {
        return out;
    }
    const vise::game::NativeInvoker inv(host);
    const auto shape = inv.try_call<int32_t>(
        vise::natives::SHAPETEST::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE,
        from, to, flags, ignore_entity, options);
    if (!shape.has_value() || *shape == 0)
        return out;

    int32_t did_hit = 0;
    alignas(16) vise::game::AlignedVec3 hit_coords{};
    alignas(16) vise::game::AlignedVec3 hit_normal{};
    uint32_t material = 0u;
    alignas(16) vise::NativeHandle hit_entity{};

    vise::NativeCall mat_call{};
    if (pack_shape_test_result_material_call(
            mat_call, *shape, &did_hit, &hit_coords, &hit_normal, &material, &hit_entity) &&
        host.invoke_native(vise::natives::SHAPETEST::GET_SHAPE_TEST_RESULT_INCLUDING_MATERIAL,
                           mat_call) == VISE_OK) {
        if (static_cast<uint32_t>(mat_call.return_u64()) == 2u) {
            out.hit = did_hit != 0;
            out.coords = hit_coords.to_vec3();
            out.normal = hit_normal.to_vec3();
            out.entity = hit_entity;
            out.material = material;
            return out;
        }
    }

    did_hit = 0;
    hit_coords = {};
    hit_normal = {};
    hit_entity = {};
    vise::NativeCall plain_call{};
    if (pack_shape_test_result_call(
            plain_call, *shape, &did_hit, &hit_coords, &hit_normal, &hit_entity, false) &&
        host.invoke_native(vise::natives::SHAPETEST::GET_SHAPE_TEST_RESULT, plain_call) == VISE_OK) {
        if (static_cast<uint32_t>(plain_call.return_u64()) == 2u) {
            out.hit = did_hit != 0;
            out.coords = hit_coords.to_vec3();
            out.normal = hit_normal.to_vec3();
            out.entity = hit_entity;
        }
    }
    return out;
}

RaycastProbeResult raycast_from_camera(vise::Host host,
                                       float max_dist,
                                       int32_t flags,
                                       std::optional<vise::NativeHandle> ignore_entity,
                                       int32_t options) noexcept
{
    RaycastProbeResult out{};
    if (!host || !host.has_natives())
        return out;
    const vise::game::NativeInvoker inv(host);
    const auto cam_pos = inv.try_call<vise::Vec3>(vise::natives::CAMERA::GET_GAMEPLAY_CAM_COORD);
    const auto cam_rot = inv.try_call<vise::Vec3>(
        vise::natives::CAMERA::GET_GAMEPLAY_CAM_ROT, int32_t{2});
    if (!cam_pos.has_value() || !cam_rot.has_value() ||
        !vise::game::is_finite(*cam_pos) || !vise::game::is_finite(*cam_rot)) {
        return out;
    }
    const vise::Vec3 to = camera_ray_end(*cam_pos, *cam_rot, max_dist);
    const vise::NativeHandle ignore =
        ignore_entity.has_value() ? *ignore_entity : resolve_ped_or_player(host, std::nullopt);
    return raycast_probe(host, *cam_pos, to, flags, ignore, options);
}

// ---------------------------------------------------------------------------
// Vehicle license plate helpers
// ---------------------------------------------------------------------------

std::optional<std::string> vehicle_get_plate(vise::Host host, vise::NativeHandle veh)
{
    if (!host || !host.has_natives() || !veh.valid())
        return std::nullopt;
    std::array<char, 16> buf{};
    vise::NativeCall call{};
    if (!call.push_handle(veh) ||
        !call.push_u64(static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(buf.data()))) ||
        !call.push_i32(static_cast<int32_t>(buf.size()))) {
        return std::nullopt;
    }
    if (host.invoke_native(kViseGetVehiclePlateText, call) != VISE_OK)
        return std::nullopt;
    const int32_t len = call.return_i32();
    if (len <= 0 || static_cast<std::size_t>(len) >= buf.size())
        return std::nullopt;
    return std::string(buf.data(), static_cast<std::size_t>(len));
}

bool vehicle_set_plate(vise::Host host, vise::NativeHandle veh, std::string_view text) noexcept
{
    if (!host || !host.has_natives() || !veh.valid() || !is_valid_plate_text(text))
        return false;
    std::array<char, kMaxPlateTextLen + 1u> buf{};
    std::memcpy(buf.data(), text.data(), text.size());
    buf[text.size()] = '\0';
    vise::NativeCall call{};
    if (!call.push_handle(veh) ||
        !call.push_u64(static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(buf.data())))) {
        return false;
    }
    if (host.invoke_native(kViseSetVehiclePlateText, call) != VISE_OK)
        return false;
    return call.return_bool();
}

} // namespace vise::luau::law
