#include "../src/law_runtime.hpp"

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>

namespace {

using namespace vise::luau::law;

bool check_impl(bool ok, const char* func, int line, const char* expr) noexcept
{
    if (!ok)
        std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", func, line, expr);
    return ok;
}

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!check_impl((cond), __func__, __LINE__, #cond))                                        \
            return false;                                                                          \
    } while (false)

bool nearly_equal(float a, float b, float eps = 1e-4f) noexcept
{
    return std::fabs(a - b) <= eps;
}

bool test_constants_and_bitmasks()
{
    CHECK(kMinWantedLevel == 0);
    CHECK(kMaxWantedLevel == 6);
    CHECK(kMaxCrimeSeverityExclusive == 9);
    CHECK(kDefaultCrimeMaxSeverity == 8);
    CHECK(kRecognitionUnrecognized == 1u);
    CHECK(kRecognitionRecognized == 3u);
    CHECK(kDefaultTrespassingAreaMask == 7u);
    CHECK(kAllowedLawFlagsMask == 0x0FD40870u);

    constexpr std::array<int32_t, 12> kExpectedBits = {
        4, 5, 6, 11, 18, 20, 22, 23, 24, 25, 26, 27,
    };
    uint32_t rebuilt = 0u;
    for (const int32_t bit : kExpectedBits) {
        CHECK(is_valid_law_flag_bit(bit));
        rebuilt |= (1u << static_cast<uint32_t>(bit));
    }
    CHECK(rebuilt == kAllowedLawFlagsMask);

    int valid_count = 0;
    for (int32_t bit = 0; bit < 32; ++bit) {
        if (is_valid_law_flag_bit(bit))
            ++valid_count;
    }
    CHECK(valid_count == 12);
    CHECK(!is_valid_law_flag_bit(-1));
    CHECK(!is_valid_law_flag_bit(0));
    CHECK(!is_valid_law_flag_bit(3));
    CHECK(!is_valid_law_flag_bit(31));
    CHECK(!is_valid_law_flag_bit(32));

    CHECK(kDispatchInvalid == 0);
    CHECK(kDispatchPoliceAutomobile == 1);
    CHECK(kDispatchPoliceHelicopter == 2);
    CHECK(kDispatchFire == 3);
    CHECK(kDispatchSwatAutomobile == 4);
    CHECK(kDispatchAmbulance == 5);
    CHECK(kDispatchPoliceRiders == 6);
    CHECK(kDispatchPoliceRoadblock == 7);
    CHECK(kDispatchSwatHelicopter == 8);
    CHECK(kDispatchPoliceBoat == 9);
    CHECK(kDispatchOnFoot == 10);
    CHECK(kDispatchPoliceDogs == 11);
    CHECK(kDispatchPolicePlane == 13);

    alignas(16) const IncidentLocationDesc desc = IncidentLocationDesc::from_vec3({1.5f, -2.5f, 3.25f});
    CHECK(sizeof(IncidentLocationDesc) == 48u);
    CHECK(alignof(IncidentLocationDesc) == 16u);
    CHECK(is_aligned_16(&desc));
    CHECK(nearly_equal(desc.x, 1.5f) && nearly_equal(desc.y, -2.5f) && nearly_equal(desc.z, 3.25f));
    CHECK(nearly_equal(desc.w, 0.0f));
    for (const uint64_t r : desc.reserved)
        CHECK(r == 0u);
    const vise::Vec3 roundtrip = desc.to_vec3();
    CHECK(nearly_equal(roundtrip.x, 1.5f) && nearly_equal(roundtrip.y, -2.5f) &&
          nearly_equal(roundtrip.z, 3.25f));
    return true;
}

bool test_clamping_and_validation()
{
    CHECK(clamp_wanted_level(-99) == 0);
    CHECK(clamp_wanted_level(0) == 0);
    CHECK(clamp_wanted_level(3) == 3);
    CHECK(clamp_wanted_level(6) == 6);
    CHECK(clamp_wanted_level(42) == 6);

    CHECK(nearly_equal(clamp_unit_float(-1.5f), 0.0f));
    CHECK(nearly_equal(clamp_unit_float(0.0f), 0.0f));
    CHECK(nearly_equal(clamp_unit_float(0.37f), 0.37f));
    CHECK(nearly_equal(clamp_unit_float(1.0f), 1.0f));
    CHECK(nearly_equal(clamp_unit_float(2.25f), 1.0f));

    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    CHECK(is_valid_difficulty(0.0f));
    CHECK(is_valid_difficulty(0.5f));
    CHECK(is_valid_difficulty(1.0f));
    CHECK(!is_valid_difficulty(-0.01f));
    CHECK(!is_valid_difficulty(1.01f));
    CHECK(!is_valid_difficulty(nan));
    CHECK(!is_valid_difficulty(inf));
    CHECK(!is_valid_difficulty(-inf));

    CHECK(is_valid_crime_severity(8, 0));
    CHECK(is_valid_crime_severity(0, 0));
    CHECK(is_valid_crime_severity(5, 2));
    CHECK(!is_valid_crime_severity(-1, 0));
    CHECK(!is_valid_crime_severity(9, 0));
    CHECK(!is_valid_crime_severity(2, 3));
    CHECK(!is_valid_crime_severity(5, -1));

    CHECK(is_valid_dispatch_type(0));
    CHECK(is_valid_dispatch_type(1));
    CHECK(is_valid_dispatch_type(13));
    CHECK(!is_valid_dispatch_type(-1));
    CHECK(!is_valid_dispatch_type(14));

    CHECK(is_recognized_state(3u));
    CHECK(!is_recognized_state(0u));
    CHECK(!is_recognized_state(1u));
    CHECK(!is_recognized_state(2u));
    CHECK(!is_recognized_state(4u));

    CHECK(is_valid_plate_text("VISE6"));
    CHECK(is_valid_plate_text("ABC 1234"));
    CHECK(is_valid_plate_text("1"));
    CHECK(!is_valid_plate_text(""));
    CHECK(!is_valid_plate_text("123456789"));
    CHECK(!is_valid_plate_text("ABC\nDEF"));
    CHECK(!is_valid_plate_text("ABC\x7F"));
    CHECK(!is_valid_plate_text("ABC\x80"));

    const auto ms0 = seconds_to_escape_time_ms(0.0);
    const auto ms1 = seconds_to_escape_time_ms(12.5);
    const auto ms2 = seconds_to_escape_time_ms(0.0016);
    const auto ms_cap = seconds_to_escape_time_ms(9999999.0);
    CHECK(ms0.has_value() && *ms0 == 0);
    CHECK(ms1.has_value() && *ms1 == 12500);
    CHECK(ms2.has_value() && *ms2 == 2);
    CHECK(ms_cap.has_value() && *ms_cap == kMaxEscapeTimeMs);
    CHECK(!seconds_to_escape_time_ms(-0.1).has_value());
    CHECK(!seconds_to_escape_time_ms(std::numeric_limits<double>::quiet_NaN()).has_value());
    CHECK(!seconds_to_escape_time_ms(std::numeric_limits<double>::infinity()).has_value());
    return true;
}

bool test_abi_packers()
{
    const vise::NativeHandle ped{0x1111222233334444ull, 0x5555666677778888ull};
    const vise::NativeHandle other{0xAAAABBBBCCCCDDDDull, 0x0102030405060708ull};
    const vise::NativeHandle invalid{};
    const float nan = std::numeric_limits<float>::quiet_NaN();

    // 7-cell recognition ABI (+0x20 skipped cell MUST be 0).
    {
        vise::NativeCall call{};
        CHECK(!pack_recognition_call(call, invalid, 0x1234u, true, false, false));
        CHECK(pack_recognition_call(call, ped, 0xABCDEF01u, true, false, true));
        CHECK(call.ctx.arg_count == 7u);
        CHECK(call.ctx.args[0] == ped.lo);
        CHECK(call.ctx.args[1] == ped.hi);
        CHECK(call.ctx.args[2] == 0xABCDEF01u);
        CHECK(call.ctx.args[3] == 1u);
        CHECK(call.ctx.args[4] == 0u);
        CHECK(call.ctx.args[5] == 0u);
        CHECK(call.ctx.args[6] == 1u);
    }

    // 5-cell absolve ABI.
    {
        vise::NativeCall call{};
        CHECK(!pack_absolve_call(call, invalid, 0u, invalid));
        CHECK(pack_absolve_call(call, ped, 0x42u, other));
        CHECK(call.ctx.arg_count == 5u);
        CHECK(call.ctx.args[0] == ped.lo);
        CHECK(call.ctx.args[1] == ped.hi);
        CHECK(call.ctx.args[2] == 0x42u);
        CHECK(call.ctx.args[3] == other.lo);
        CHECK(call.ctx.args[4] == other.hi);

        CHECK(pack_absolve_call(call, ped, 0u, invalid));
        CHECK(call.ctx.arg_count == 5u);
        CHECK(call.ctx.args[3] == 0u && call.ctx.args[4] == 0u);
    }

    // 6-cell LOS entity ABI.
    {
        vise::NativeCall call{};
        CHECK(!pack_los_entity_call(call, invalid, other, false, false));
        CHECK(!pack_los_entity_call(call, ped, invalid, false, false));
        CHECK(pack_los_entity_call(call, ped, other, true, false));
        CHECK(call.ctx.arg_count == 6u);
        CHECK(call.ctx.args[0] == ped.lo && call.ctx.args[1] == ped.hi);
        CHECK(call.ctx.args[2] == other.lo && call.ctx.args[3] == other.hi);
        CHECK(call.ctx.args[4] == 1u && call.ctx.args[5] == 0u);
    }

    // 6-cell LOS coord ABI.
    {
        vise::NativeCall call{};
        CHECK(!pack_los_coord_call(call, invalid, {1.0f, 2.0f, 3.0f}, false, false));
        CHECK(!pack_los_coord_call(call, ped, {nan, 2.0f, 3.0f}, false, false));
        CHECK(pack_los_coord_call(call, ped, {1.5f, -2.5f, 3.25f}, false, true));
        CHECK(call.ctx.arg_count == 6u);
        CHECK(call.ctx.args[0] == ped.lo && call.ctx.args[1] == ped.hi);
        const float x = std::bit_cast<float>(static_cast<uint32_t>(call.ctx.args[2] & 0xFFFFFFFFu));
        const float y = std::bit_cast<float>(static_cast<uint32_t>(call.ctx.args[2] >> 32u));
        const float z = std::bit_cast<float>(static_cast<uint32_t>(call.ctx.args[3] & 0xFFFFFFFFu));
        CHECK(nearly_equal(x, 1.5f) && nearly_equal(y, -2.5f) && nearly_equal(z, 3.25f));
        CHECK(call.ctx.args[4] == 0u && call.ctx.args[5] == 1u);
    }

    // 4-cell ground-Z ABI with 16-byte alignment guard on out_normal.
    {
        vise::NativeCall call{};
        float out_z = 0.0f;
        alignas(16) vise::game::AlignedVec3 out_normal{};
        alignas(16) std::array<uint8_t, 32> unaligned_buf{};
        auto* const bad_normal =
            reinterpret_cast<vise::game::AlignedVec3*>(unaligned_buf.data() + 4u);

        CHECK(!pack_ground_z_call(call, {nan, 0.0f, 0.0f}, &out_z, &out_normal));
        CHECK(!pack_ground_z_call(call, {0.0f, 0.0f, 10.0f}, nullptr, &out_normal));
        CHECK(!pack_ground_z_call(call, {0.0f, 0.0f, 10.0f}, &out_z, bad_normal));

        CHECK(pack_ground_z_call(call, {10.0f, 20.0f, 30.0f}, &out_z, &out_normal));
        CHECK(call.ctx.arg_count == 4u);
        CHECK(call.ctx.args[2] == static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(&out_z)));
        CHECK(call.ctx.args[3] ==
              static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(&out_normal)));

        CHECK(pack_ground_z_call(call, {10.0f, 20.0f, 30.0f}, &out_z, nullptr));
        CHECK(call.ctx.arg_count == 4u && call.ctx.args[3] == 0u);
    }

    // 2-cell _INSERT_INCIDENT_LOCATION ABI with 16-byte aligned 48-byte descriptor.
    {
        vise::NativeCall call{};
        alignas(16) const IncidentLocationDesc ok_desc =
            IncidentLocationDesc::from_vec3({12.0f, -34.0f, 5.5f});
        alignas(16) const IncidentLocationDesc nan_desc =
            IncidentLocationDesc::from_vec3({nan, 0.0f, 0.0f});
        alignas(16) std::array<uint8_t, 64> unaligned_buf{};
        const auto* const bad_desc =
            reinterpret_cast<const IncidentLocationDesc*>(unaligned_buf.data() + 4u);

        CHECK(!pack_insert_incident_location_call(call, -1, &ok_desc));
        CHECK(!pack_insert_incident_location_call(call, 5, nullptr));
        CHECK(!pack_insert_incident_location_call(call, 5, bad_desc));
        CHECK(!pack_insert_incident_location_call(call, 5, &nan_desc));

        CHECK(pack_insert_incident_location_call(call, 7, &ok_desc));
        CHECK(call.ctx.arg_count == 2u);
        CHECK(call.ctx.args[0] == 7u);
        CHECK(call.ctx.args[1] ==
              static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(&ok_desc)));
    }

    // 6-cell shapetest result packers with 16-byte SIMD alignment guards.
    {
        vise::NativeCall call{};
        int32_t hit = 0;
        alignas(16) vise::game::AlignedVec3 coords{};
        alignas(16) vise::game::AlignedVec3 normal{};
        uint32_t mat = 0u;
        alignas(16) vise::NativeHandle ent{};
        alignas(16) std::array<uint8_t, 32> unaligned_buf{};
        auto* const bad_vec =
            reinterpret_cast<vise::game::AlignedVec3*>(unaligned_buf.data() + 4u);

        CHECK(!pack_shape_test_result_material_call(call, 0, &hit, &coords, &normal, &mat, &ent));
        CHECK(!pack_shape_test_result_material_call(call, 9, nullptr, &coords, &normal, &mat, &ent));
        CHECK(!pack_shape_test_result_material_call(call, 9, &hit, bad_vec, &normal, &mat, &ent));
        CHECK(!pack_shape_test_result_material_call(call, 9, &hit, &coords, bad_vec, &mat, &ent));
        CHECK(pack_shape_test_result_material_call(call, 9, &hit, &coords, &normal, &mat, &ent));
        CHECK(call.ctx.arg_count == 6u);
        CHECK(call.ctx.args[0] == 9u);

        CHECK(!pack_shape_test_result_call(call, 0, &hit, &coords, &normal, &ent, false));
        CHECK(!pack_shape_test_result_call(call, 9, &hit, bad_vec, &normal, &ent, false));
        CHECK(!pack_shape_test_result_call(call, 9, &hit, &coords, bad_vec, &ent, false));
        CHECK(pack_shape_test_result_call(call, 9, &hit, &coords, &normal, &ent, true));
        CHECK(call.ctx.arg_count == 6u);
        CHECK(call.ctx.args[5] == 1u);
    }

    return true;
}

bool test_camera_ray_and_fingerprint()
{
    const vise::Vec3 origin{10.0f, 20.0f, 30.0f};
    const vise::Vec3 zero_rot{0.0f, 0.0f, 0.0f};
    const vise::Vec3 fwd = vise::game::rot_rad_to_forward(zero_rot);
    const vise::Vec3 end50 = camera_ray_end(origin, zero_rot, 50.0f);
    CHECK(nearly_equal(end50.x, origin.x + fwd.x * 50.0f));
    CHECK(nearly_equal(end50.y, origin.y + fwd.y * 50.0f));
    CHECK(nearly_equal(end50.z, origin.z + fwd.z * 50.0f));

    // Distance clamping: negative -> 0.1, huge -> kMaxCameraRaycastDist, NaN -> default 100.
    const vise::Vec3 end_min = camera_ray_end(origin, zero_rot, -5.0f);
    CHECK(nearly_equal(end_min.y, origin.y + fwd.y * 0.1f));

    const vise::Vec3 end_max = camera_ray_end(origin, zero_rot, 999999.0f);
    CHECK(nearly_equal(end_max.y, origin.y + fwd.y * kMaxCameraRaycastDist, 1e-2f));

    const vise::Vec3 end_nan =
        camera_ray_end(origin, zero_rot, std::numeric_limits<float>::quiet_NaN());
    CHECK(nearly_equal(end_nan.y, origin.y + fwd.y * kDefaultCameraRaycastDist));

    // Outfit fingerprint hashing: deterministic, order-independent, sensitive to changes.
    constexpr std::array<uint64_t, 3> items_a = {
        0x00000001000000AAull,
        0x00000002000000BBull,
        0x00000003000000CCull,
    };
    constexpr std::array<uint64_t, 3> items_b = {
        0x00000003000000CCull,
        0x00000001000000AAull,
        0x00000002000000BBull,
    };
    constexpr std::array<uint64_t, 3> items_diff = {
        0x00000001000000AAull,
        0x00000002000000BBull,
        0x00000004000000CCull,
    };

    const uint64_t h1 = compute_outfit_fingerprint_hash(0x12345678u, items_a.data(), items_a.size());
    const uint64_t h2 = compute_outfit_fingerprint_hash(0x12345678u, items_b.data(), items_b.size());
    const uint64_t h_outfit =
        compute_outfit_fingerprint_hash(0x87654321u, items_a.data(), items_a.size());
    const uint64_t h_item =
        compute_outfit_fingerprint_hash(0x12345678u, items_diff.data(), items_diff.size());
    const uint64_t h_empty = compute_outfit_fingerprint_hash(0x12345678u, nullptr, 0u);

    CHECK(h1 == h2);
    CHECK(h1 != h_outfit);
    CHECK(h1 != h_item);
    CHECK(h1 != h_empty);

    CHECK(format_fingerprint_hex(0ull) == "0x0000000000000000");
    const std::string hex = format_fingerprint_hex(0x0123456789ABCDEFull);
    CHECK(hex.size() == 18u);
    CHECK(hex == "0x0123456789ABCDEF");
    return true;
}

} // namespace

int main()
{
    if (!test_constants_and_bitmasks())
        return 1;
    if (!test_clamping_and_validation())
        return 1;
    if (!test_abi_packers())
        return 1;
    if (!test_camera_ray_and_fingerprint())
        return 1;
    return 0;
}
