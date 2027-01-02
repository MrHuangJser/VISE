#pragma once

#include <vise.hpp>
#include <vise_game.hpp>
#include <vise_natives.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vise::luau::law {

// Binary-verified GTA VI 1.0.2.1 Law / Wanted constants.
inline constexpr int32_t kMinWantedLevel = 0;
inline constexpr int32_t kMaxWantedLevel = 6;
inline constexpr int32_t kMaxCrimeSeverityExclusive = 9;
inline constexpr int32_t kDefaultCrimeMaxSeverity = 8;
inline constexpr uint32_t kRecognitionUnrecognized = 1u;
inline constexpr uint32_t kRecognitionRecognized = 3u;
inline constexpr uint32_t kDefaultTrespassingAreaMask = 7u; // bits 0..2
inline constexpr int32_t kDefaultRaycastFlags = -1;
inline constexpr int32_t kDefaultRaycastOptions = 4;
inline constexpr float kDefaultCameraRaycastDist = 100.0f;
inline constexpr float kMaxCameraRaycastDist = 5000.0f;
inline constexpr int32_t kDefaultCopsInRadiusMax = 32;
inline constexpr int32_t kMaxCopsInRadiusCap = 128;
inline constexpr int32_t kMaxEscapeTimeMs = 600000000;
inline constexpr std::size_t kMaxOutfitFingerprintItems = 256u;
inline constexpr std::size_t kMaxPlateTextLen = 8u;

// Binary-verified CPedECS_C4A + 0x10 m_lawFlags bit indices and allowed mask.
inline constexpr uint32_t kLawFlagAmbientLawIgnorePed = 1u << 4u;
inline constexpr uint32_t kLawFlagCannotBeArrestedByLaw = 1u << 5u;
inline constexpr uint32_t kLawFlagEveryoneIgnorePed = 1u << 6u;
inline constexpr uint32_t kLawFlagPoliceIgnorePed = 1u << 11u;
inline constexpr uint32_t kLawFlagAllLawIgnorePed = 1u << 18u;
inline constexpr uint32_t kLawFlagAllPoliceIgnorePed = 1u << 20u;
inline constexpr uint32_t kLawFlagSuppressLawReactions = 1u << 22u;
inline constexpr uint32_t kLawFlagSuppressLawDetection = 1u << 23u;
inline constexpr uint32_t kLawFlagSuppressWitnessReports = 1u << 24u;
inline constexpr uint32_t kLawFlagSuppressWitnesses = 1u << 25u;
inline constexpr uint32_t kLawFlagLawIgnorePed = 1u << 26u;
inline constexpr uint32_t kLawFlagAllPedsIgnorePedCrimes = 1u << 27u;
inline constexpr uint32_t kAllowedLawFlagsMask = 0x0FD40870u;

static_assert(
    (kLawFlagAmbientLawIgnorePed | kLawFlagCannotBeArrestedByLaw | kLawFlagEveryoneIgnorePed |
     kLawFlagPoliceIgnorePed | kLawFlagAllLawIgnorePed | kLawFlagAllPoliceIgnorePed |
     kLawFlagSuppressLawReactions | kLawFlagSuppressLawDetection | kLawFlagSuppressWitnessReports |
     kLawFlagSuppressWitnesses | kLawFlagLawIgnorePed | kLawFlagAllPedsIgnorePedCrimes) ==
    kAllowedLawFlagsMask);

// Binary-verified GTA VI 1.0.2.1 DispatchType parEnumData (0xC1FB74DB, 0..13).
inline constexpr int32_t kDispatchInvalid = 0;
inline constexpr int32_t kDispatchPoliceAutomobile = 1;
inline constexpr int32_t kDispatchPoliceHelicopter = 2;
inline constexpr int32_t kDispatchFire = 3;
inline constexpr int32_t kDispatchSwatAutomobile = 4;
inline constexpr int32_t kDispatchAmbulance = 5;
inline constexpr int32_t kDispatchPoliceRiders = 6;
inline constexpr int32_t kDispatchPoliceRoadblock = 7;
inline constexpr int32_t kDispatchSwatHelicopter = 8;
inline constexpr int32_t kDispatchPoliceBoat = 9;
inline constexpr int32_t kDispatchOnFoot = 10;
inline constexpr int32_t kDispatchPoliceDogs = 11;
inline constexpr int32_t kDispatchPolicePlane = 13;

// VISE core built-in native hashes leveraged directly by the Luau SDK.
inline constexpr uint64_t kViseLawGetPedState = 0x564953454C415753ull;    // "VISELAWS"
inline constexpr uint64_t kViseLawGetPedFlags = 0x564953454C415746ull;    // "VISELAWF"
inline constexpr uint64_t kViseLawGetMaxWanted = 0x564953454C41574Dull;   // "VISELAWM"
inline constexpr uint64_t kViseLawGetThreatState = 0x564953454C415754ull; // "VISELAWT"
inline constexpr uint64_t kViseLawGetPedIncidentId = 0x564953454C415749ull; // "VISELAWI"
inline constexpr uint64_t kVisePoolSnapshot = 0x56495345504C534Eull;      // "VISEPLSN"
inline constexpr uint64_t kVisePoolSnapshotAt = 0x56495345504C5341ull;    // "VISEPLSA"
inline constexpr uint64_t kViseGetOutfitCollectionItem = 0x564953454F434931ull; // "VISEOCI1"
inline constexpr uint64_t kViseSetVehiclePlateText = 0x5649534556504C53ull;     // "VISEVPLS"
inline constexpr uint64_t kViseGetVehiclePlateText = 0x5649534556504C47ull;     // "VISEVPLG"

// ---------------------------------------------------------------------------
// Pure portable validation, clamping, and ABI-packing helpers
// ---------------------------------------------------------------------------

[[nodiscard]] constexpr int32_t clamp_wanted_level(int32_t level) noexcept
{
    if (level < kMinWantedLevel)
        return kMinWantedLevel;
    if (level > kMaxWantedLevel)
        return kMaxWantedLevel;
    return level;
}

[[nodiscard]] constexpr float clamp_unit_float(float value) noexcept
{
    if (value < 0.0f)
        return 0.0f;
    if (value > 1.0f)
        return 1.0f;
    return value;
}

[[nodiscard]] inline bool is_valid_difficulty(float value) noexcept
{
    return std::isfinite(value) && value >= 0.0f && value <= 1.0f;
}

[[nodiscard]] constexpr bool is_valid_crime_severity(int32_t max_sev, int32_t min_sev = 0) noexcept
{
    return min_sev >= 0 && max_sev >= min_sev && max_sev < kMaxCrimeSeverityExclusive;
}

[[nodiscard]] constexpr bool is_valid_dispatch_type(int32_t dispatch_type) noexcept
{
    return dispatch_type >= kDispatchInvalid && dispatch_type <= kDispatchPolicePlane;
}

[[nodiscard]] constexpr bool is_recognized_state(uint32_t state) noexcept
{
    return state == kRecognitionRecognized;
}

[[nodiscard]] constexpr bool is_valid_law_flag_bit(int32_t bit_index) noexcept
{
    if (bit_index < 0 || bit_index >= 32)
        return false;
    return (kAllowedLawFlagsMask & (1u << static_cast<uint32_t>(bit_index))) != 0u;
}

[[nodiscard]] inline bool is_valid_plate_text(std::string_view text) noexcept
{
    if (text.empty() || text.size() > kMaxPlateTextLen)
        return false;
    for (const char ch : text) {
        const auto byte = static_cast<unsigned char>(ch);
        if (byte < 0x20u || byte > 0x7Eu)
            return false;
    }
    return true;
}

[[nodiscard]] inline std::optional<int32_t> seconds_to_escape_time_ms(double seconds) noexcept
{
    if (!std::isfinite(seconds) || seconds < 0.0)
        return std::nullopt;
    const double scaled = std::round(seconds * 1000.0);
    if (scaled > static_cast<double>(kMaxEscapeTimeMs))
        return kMaxEscapeTimeMs;
    return static_cast<int32_t>(scaled);
}

[[nodiscard]] inline bool is_aligned_16(const void* ptr) noexcept
{
    return (reinterpret_cast<std::uintptr_t>(ptr) & 0xFu) == 0u;
}

// Packs the binary-verified 7-cell LAW::_GET_RECOGNITION_STATE_FOR_PED_* ABI:
//   +0x00 Ped(16B), +0x10 u32 juris, +0x18 BOOL flag_a, +0x20 UNUSED (0),
//   +0x28 BOOL flag_b, +0x30 BOOL flag_c.
[[nodiscard]] bool pack_recognition_call(vise::NativeCall& call,
                                         vise::NativeHandle ped,
                                         uint32_t jurisdiction,
                                         bool flag_a = true,
                                         bool flag_b = false,
                                         bool flag_c = false) noexcept;

// Packs the binary-verified 5-cell LAW::_ABSOLVE_PED_CRIMES / _RECOGNITION ABI:
//   +0x00 Ped(16B), +0x10 u32 faction, +0x18 Entity(16B) other.
[[nodiscard]] bool pack_absolve_call(vise::NativeCall& call,
                                     vise::NativeHandle ped,
                                     uint32_t faction,
                                     vise::NativeHandle other) noexcept;

// Packs the binary-verified 6-cell ENTITY::HAS_ENTITY_CLEAR_LOS_TO_ENTITY ABI:
//   +0x00 EntA(16B), +0x10 EntB(16B), +0x20 BOOL flag_a, +0x28 BOOL flag_b.
[[nodiscard]] bool pack_los_entity_call(vise::NativeCall& call,
                                        vise::NativeHandle ent_a,
                                        vise::NativeHandle ent_b,
                                        bool flag_a = false,
                                        bool flag_b = false) noexcept;

// Packs the binary-verified 6-cell ENTITY::HAS_ENTITY_CLEAR_LOS_TO_COORD ABI:
//   +0x00 Ent(16B), +0x10 Vec3(16B), +0x20 BOOL flag_a, +0x28 BOOL flag_b.
[[nodiscard]] bool pack_los_coord_call(vise::NativeCall& call,
                                       vise::NativeHandle ent,
                                       vise::Vec3 coord,
                                       bool flag_a = false,
                                       bool flag_b = false) noexcept;

// Packs the binary-verified 4-cell MISC::GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD ABI.
// Rejects non-finite coordinates or unaligned out_normal (stub executes vmovaps).
[[nodiscard]] bool pack_ground_z_call(vise::NativeCall& call,
                                      vise::Vec3 probe,
                                      float* out_z,
                                      vise::game::AlignedVec3* out_normal) noexcept;

// 16-byte aligned 48-byte descriptor read by LAW::_INSERT_INCIDENT_LOCATION
// (0x02F42781 vmovaps [rsi] + 0x02F4280E/12 vmovups ymm0,[rsi] & ymm1,[rsi+0x10]).
struct alignas(16) IncidentLocationDesc {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 0.0f;
    uint64_t reserved[4]{};

    [[nodiscard]] constexpr vise::Vec3 to_vec3() const noexcept { return {x, y, z}; }

    [[nodiscard]] static constexpr IncidentLocationDesc from_vec3(vise::Vec3 v) noexcept
    {
        return {v.x, v.y, v.z, 0.0f, {0u, 0u, 0u, 0u}};
    }
};
static_assert(sizeof(IncidentLocationDesc) == 48u);
static_assert(alignof(IncidentLocationDesc) == 16u);

// Packs the binary-verified 2-cell LAW::_INSERT_INCIDENT_LOCATION ABI.
// Rejects null or unaligned desc (0x02F42781 executes aligned vmovaps [rsi],
// 0x02F4280E/12 copy 48 bytes via ymm0/ymm1).
[[nodiscard]] bool pack_insert_incident_location_call(
    vise::NativeCall& call,
    int32_t incident_id,
    const IncidentLocationDesc* desc) noexcept;

// Packs the binary-verified 6-cell SHAPETEST::GET_SHAPE_TEST_RESULT_INCLUDING_MATERIAL ABI.
// Rejects null or unaligned vector output buffers (0x044831BF/C9 execute vmovaps).
[[nodiscard]] bool pack_shape_test_result_material_call(
    vise::NativeCall& call,
    int32_t shape_handle,
    int32_t* out_hit,
    vise::game::AlignedVec3* out_coords,
    vise::game::AlignedVec3* out_normal,
    uint32_t* out_material,
    vise::NativeHandle* out_entity) noexcept;

// Packs the binary-verified 6-cell SHAPETEST::GET_SHAPE_TEST_RESULT ABI.
[[nodiscard]] bool pack_shape_test_result_call(
    vise::NativeCall& call,
    int32_t shape_handle,
    int32_t* out_hit,
    vise::game::AlignedVec3* out_coords,
    vise::game::AlignedVec3* out_normal,
    vise::NativeHandle* out_entity,
    bool p5 = false) noexcept;

// Computes ray endpoint from camera position, GTA VI 1.0.2.1 radian Euler rotation, and distance.
[[nodiscard]] vise::Vec3 camera_ray_end(vise::Vec3 cam_pos,
                                        vise::Vec3 cam_rot_rad,
                                        float max_dist) noexcept;

// Computes a deterministic, order-independent 64-bit outfit fingerprint hash from
// the ped's equipped outfit hash and worn (item, variant) pairs.
[[nodiscard]] uint64_t compute_outfit_fingerprint_hash(uint32_t equipped_outfit_hash,
                                                       const uint64_t* item_pairs,
                                                       std::size_t count);

// Formats a 64-bit hash as uppercase "0x%016llX".
[[nodiscard]] std::string format_fingerprint_hex(uint64_t value);

// ---------------------------------------------------------------------------
// High-level runtime structs & host-backed operations
// ---------------------------------------------------------------------------

struct LawIncidentInfo {
    int32_t id = -1;
    bool active = false;
    int32_t evasion_state = -1;
    bool spotted = false;
    bool lost_track = false;
    float time_since_last_seen = -1.0f;
    uint32_t pursuers = 0u;
    vise::NativeHandle last_saw_ped{};
    float search_radius = 0.0f;
    float response_radius = 0.0f;
};

struct LawRecognitionInfo {
    uint32_t appearance = kRecognitionUnrecognized;
    uint32_t identity = kRecognitionUnrecognized;
    uint32_t vehicle = kRecognitionUnrecognized;
    bool appearance_recognized = false;
    bool identity_recognized = false;
    bool vehicle_recognized = false;
};

struct LawIgnoreOptions {
    std::optional<bool> police;
    std::optional<bool> everyone;
    std::optional<bool> law;
    std::optional<bool> all_law;
    std::optional<bool> all_police;
    std::optional<bool> force_law;
    std::optional<bool> ambient;
    std::optional<bool> witnesses;
    std::optional<bool> witness_reports;
    std::optional<bool> detection;
    std::optional<bool> reactions;
    std::optional<bool> ped_crimes;
    // true = ignore/block arrest (calls LAW::_SET_CAN_LAW_ARREST_PED(ped, false)).
    std::optional<bool> arrest;
};

struct GroundProbeResult {
    bool found = false;
    float z = 0.0f;
    vise::Vec3 normal{};
};

struct RaycastProbeResult {
    bool hit = false;
    vise::Vec3 coords{};
    vise::Vec3 normal{};
    vise::NativeHandle entity{};
    uint32_t material = 0u;
};

// Resolves explicit ped handle or falls back to local player ped.
[[nodiscard]] vise::NativeHandle resolve_ped_or_player(
    vise::Host host,
    std::optional<vise::NativeHandle> explicit_ped) noexcept;

// Law & wanted queries/controls
[[nodiscard]] int32_t get_stars(vise::Host host, vise::NativeHandle ped) noexcept;
[[nodiscard]] bool set_stars(vise::Host host, vise::NativeHandle ped, int32_t level) noexcept;
[[nodiscard]] int32_t get_max_stars(vise::Host host) noexcept;
[[nodiscard]] bool set_max_stars(vise::Host host, int32_t max_level) noexcept;
[[nodiscard]] int32_t get_score(vise::Host host, vise::NativeHandle ped) noexcept;
[[nodiscard]] bool clear_wanted(vise::Host host, vise::NativeHandle ped) noexcept;
[[nodiscard]] bool set_difficulty(vise::Host host, vise::NativeHandle ped, float difficulty) noexcept;
[[nodiscard]] LawIncidentInfo get_incident(vise::Host host,
                                           vise::NativeHandle ped,
                                           int32_t slot = 0,
                                           bool include_inactive = false) noexcept;
[[nodiscard]] LawRecognitionInfo get_recognition(vise::Host host,
                                                 vise::NativeHandle ped,
                                                 uint32_t jurisdiction = 0u) noexcept;
[[nodiscard]] bool configure_clothing_heat(vise::Host host,
                                           uint32_t slot,
                                           uint32_t id,
                                           bool enabled) noexcept;
[[nodiscard]] bool apply_appearance_heat(vise::Host host,
                                         uint32_t slot,
                                         uint32_t id,
                                         bool enabled) noexcept;
[[nodiscard]] bool absolve_crimes(vise::Host host,
                                  vise::NativeHandle ped,
                                  uint32_t faction = 0u,
                                  vise::NativeHandle other = {}) noexcept;
[[nodiscard]] bool absolve_recognition(vise::Host host,
                                       vise::NativeHandle ped,
                                       uint32_t faction = 0u,
                                       vise::NativeHandle other = {}) noexcept;
[[nodiscard]] bool clear_crime_record(vise::Host host,
                                      vise::NativeHandle ped,
                                      bool flag = false) noexcept;
[[nodiscard]] bool discard_crimes(vise::Host host, vise::NativeHandle ped) noexcept;
[[nodiscard]] bool end_response(vise::Host host, vise::NativeHandle ped) noexcept;
[[nodiscard]] bool suppress_crime_this_frame(vise::Host host,
                                             vise::NativeHandle ped,
                                             int32_t max_sev = kDefaultCrimeMaxSeverity,
                                             uint32_t crime_hash = 0u,
                                             int32_t min_sev = 0,
                                             int32_t flags = 0) noexcept;
[[nodiscard]] bool set_ignore(vise::Host host,
                              vise::NativeHandle ped,
                              const LawIgnoreOptions& opts) noexcept;

// Incident controls
[[nodiscard]] bool set_escape_time(vise::Host host,
                                   int32_t incident_id,
                                   double seconds,
                                   bool include_inactive = false) noexcept;
[[nodiscard]] bool reset_escape_time(vise::Host host,
                                     int32_t incident_id,
                                     bool include_inactive = false) noexcept;
[[nodiscard]] bool set_last_seen(vise::Host host,
                                 int32_t incident_id,
                                 vise::Vec3 pos) noexcept;
[[nodiscard]] bool set_area_radius(vise::Host host,
                                   int32_t incident_id,
                                   float radius,
                                   bool include_inactive = false) noexcept;
[[nodiscard]] bool set_dispatch_delay(vise::Host host,
                                      int32_t incident_id,
                                      float seconds) noexcept;
[[nodiscard]] bool set_active_pursuit(vise::Host host,
                                      int32_t incident_id,
                                      bool enabled) noexcept;
[[nodiscard]] bool set_chase_enabled(vise::Host host,
                                     int32_t incident_id,
                                     bool enabled) noexcept;
[[nodiscard]] bool set_search_enabled(vise::Host host,
                                      int32_t incident_id,
                                      bool enabled) noexcept;
[[nodiscard]] bool set_dispatch_cops(vise::Host host,
                                     int32_t incident_id,
                                     bool enabled) noexcept;
[[nodiscard]] uint32_t insert_location(vise::Host host,
                                       int32_t incident_id,
                                       vise::Vec3 pos) noexcept;
[[nodiscard]] bool remove_location(vise::Host host,
                                   int32_t incident_id,
                                   uint32_t location_id = 0u) noexcept;
[[nodiscard]] bool escalate_incident(vise::Host host,
                                     int32_t incident_id,
                                     bool include_inactive = false) noexcept;

// World / ped law queries
[[nodiscard]] uint32_t get_jurisdiction(vise::Host host, vise::NativeHandle ped) noexcept;
[[nodiscard]] bool is_in_crime_area(vise::Host host,
                                    vise::NativeHandle ped,
                                    uint32_t faction_type = 0u) noexcept;
[[nodiscard]] bool is_trespassing(vise::Host host,
                                  vise::NativeHandle ped,
                                  uint32_t area_mask = kDefaultTrespassingAreaMask) noexcept;
[[nodiscard]] bool witnesses_active(vise::Host host, vise::NativeHandle ped) noexcept;
[[nodiscard]] int32_t get_threat_state(vise::Host host, vise::NativeHandle ped) noexcept;
[[nodiscard]] std::optional<uint32_t> get_law_flags(vise::Host host,
                                                    vise::NativeHandle ped) noexcept;
[[nodiscard]] std::vector<vise::NativeHandle> get_cops_in_radius(
    vise::Host host,
    vise::Vec3 center,
    float radius,
    int32_t max_results = kDefaultCopsInRadiusMax);

// Ped blood / dirt / wetness / perception / outfit fingerprint
[[nodiscard]] bool ped_is_bloody(vise::Host host, vise::NativeHandle ped) noexcept;
[[nodiscard]] bool ped_is_dirty(vise::Host host, vise::NativeHandle ped) noexcept;
[[nodiscard]] bool ped_fade_damage_zone(vise::Host host,
                                        vise::NativeHandle ped,
                                        int32_t zone,
                                        float rate) noexcept;
[[nodiscard]] bool ped_clear_blood(vise::Host host, vise::NativeHandle ped) noexcept;
[[nodiscard]] bool ped_clear_blood_zone(vise::Host host,
                                        vise::NativeHandle ped,
                                        int32_t zone) noexcept;
[[nodiscard]] bool ped_apply_blood_zone(vise::Host host,
                                        vise::NativeHandle ped,
                                        float amount,
                                        float p2 = 0.0f,
                                        float p3 = 0.0f,
                                        float max_cap = 2.0f) noexcept;
[[nodiscard]] float ped_dirt_level(vise::Host host, vise::NativeHandle ped) noexcept;
[[nodiscard]] bool ped_set_dirt_level(vise::Host host,
                                      vise::NativeHandle ped,
                                      float level) noexcept;
[[nodiscard]] float ped_wetness_level(vise::Host host, vise::NativeHandle ped) noexcept;
[[nodiscard]] bool ped_set_wetness_level(vise::Host host,
                                         vise::NativeHandle ped,
                                         float level) noexcept;
[[nodiscard]] float ped_seeing_range(vise::Host host, vise::NativeHandle ped) noexcept;
[[nodiscard]] bool ped_is_cop(vise::Host host, vise::NativeHandle ped) noexcept;
[[nodiscard]] std::optional<std::string> ped_outfit_fingerprint(vise::Host host,
                                                                vise::NativeHandle ped);

// 16-byte aligned raycast & ground-Z probes
[[nodiscard]] bool raycast_has_los(vise::Host host,
                                   vise::NativeHandle ent_a,
                                   vise::NativeHandle ent_b,
                                   bool flag_a = false,
                                   bool flag_b = false) noexcept;
[[nodiscard]] bool raycast_has_los_to_coord(vise::Host host,
                                            vise::NativeHandle ent,
                                            vise::Vec3 coord,
                                            bool flag_a = false,
                                            bool flag_b = false) noexcept;
[[nodiscard]] GroundProbeResult raycast_ground_z(vise::Host host, vise::Vec3 probe) noexcept;
[[nodiscard]] RaycastProbeResult raycast_probe(vise::Host host,
                                               vise::Vec3 from,
                                               vise::Vec3 to,
                                               int32_t flags = kDefaultRaycastFlags,
                                               vise::NativeHandle ignore_entity = {},
                                               int32_t options = kDefaultRaycastOptions) noexcept;
[[nodiscard]] RaycastProbeResult raycast_from_camera(
    vise::Host host,
    float max_dist = kDefaultCameraRaycastDist,
    int32_t flags = kDefaultRaycastFlags,
    std::optional<vise::NativeHandle> ignore_entity = std::nullopt,
    int32_t options = kDefaultRaycastOptions) noexcept;

// Vehicle license plate helpers wrapping VISE::_GET/_SET_VEHICLE_PLATE_TEXT
[[nodiscard]] std::optional<std::string> vehicle_get_plate(vise::Host host,
                                                           vise::NativeHandle veh);
[[nodiscard]] bool vehicle_set_plate(vise::Host host,
                                     vise::NativeHandle veh,
                                     std::string_view text) noexcept;

} // namespace vise::luau::law
