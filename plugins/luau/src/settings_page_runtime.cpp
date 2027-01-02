#include "settings_page_runtime.hpp"

#include <lualib.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace vise::luau {

namespace {

// Verified VISE built-in wardrobe & outfit native hashes (see core/include/vise/
// native_items.hpp, outfit_content_tags.hpp, outfit_collections.hpp,
// outfit_items.hpp, and model_outfits.hpp).
inline constexpr uint64_t kNativeWardrobeGrant = 0x5649534557475254ULL;           // "VISEWGRT"
inline constexpr uint64_t kNativeWardrobeGrantV = 0x5649534557475256ULL;          // "VISEWGRV"
inline constexpr uint64_t kNativeWardrobeSlotOf = 0x5649534557534C54ULL;          // "VISEWSLT"
inline constexpr uint64_t kNativeSetOutfitContentTag = 0x564953454F435431ULL;     // "VISEOCT1"
inline constexpr uint64_t kNativeIsOutfitContentTagOn = 0x564953454F435432ULL;    // "VISEOCT2"
inline constexpr uint64_t kNativeGetOutfitItemContentTag = 0x564953454F435433ULL; // "VISEOCT3"
inline constexpr uint64_t kNativeOutfitCollectionLoad = 0x564953454F434C31ULL;    // "VISEOCL1"
inline constexpr uint64_t kNativeOutfitCollectionItem = 0x564953454F434931ULL;    // "VISEOCI1"
inline constexpr uint64_t kNativeModelOutfitRequest = 0x564953454D4F5231ULL;      // "VISEMOR1"

inline constexpr std::size_t kMaxSettingsListOptions = 128u;
inline constexpr double kMaxExactLuaInt = 9007199254740992.0;

[[nodiscard]] constexpr bool bridge_has(const vise_gameui_api_v1& bridge,
                                        std::size_t offset,
                                        std::size_t width) noexcept
{
    return static_cast<std::size_t>(bridge.size) >= offset + width;
}

[[nodiscard]] int abs_index(lua_State* vm, int idx) noexcept
{
    if (idx < 0 && idx > LUA_REGISTRYINDEX)
        return lua_gettop(vm) + idx + 1;
    return idx;
}

[[nodiscard]] SettingsPageRuntimeState& state_from_upvalue(lua_State* vm) noexcept
{
    return *static_cast<SettingsPageRuntimeState*>(lua_touserdata(vm, lua_upvalueindex(1)));
}

[[nodiscard]] const vise_gameui_api_v1* resolve_gameui(const SettingsPageRuntimeState& state) noexcept
{
    if (!state.hooks.get_gameui)
        return nullptr;
    return state.hooks.get_gameui(state.hooks.user);
}

[[nodiscard]] vise::Host* resolve_host(const SettingsPageRuntimeState& state) noexcept
{
    if (!state.hooks.get_host)
        return nullptr;
    return state.hooks.get_host(state.hooks.user);
}

[[nodiscard]] bool is_outside_tick(const SettingsPageRuntimeState& state) noexcept
{
    return state.hooks.is_outside_tick ? state.hooks.is_outside_tick(state.hooks.user) : false;
}

int push_gameui_error(lua_State* vm, const char* reason)
{
    lua_pushboolean(vm, 0);
    lua_pushstring(vm, reason ? reason : "error");
    return 2;
}

int push_gameui_status(lua_State* vm, vise_status_t status)
{
    return push_gameui_error(vm, vise_status_name(status));
}

int push_gameui_unavailable(lua_State* vm)
{
    return push_gameui_error(vm, "game ui bridge unavailable");
}

int push_gameui_id(lua_State* vm, vise_status_t status, uint32_t id)
{
    if (status != VISE_OK)
        return push_gameui_status(vm, status);
    lua_pushnumber(vm, static_cast<double>(id));
    return 1;
}

int push_gameui_ok(lua_State* vm, vise_status_t status)
{
    if (status != VISE_OK)
        return push_gameui_status(vm, status);
    lua_pushboolean(vm, 1);
    return 1;
}

int push_wardrobe_error(lua_State* vm, const char* reason)
{
    lua_pushnil(vm);
    lua_pushstring(vm, reason ? reason : "error");
    return 2;
}

// Case-insensitive ASCII Jenkins One-At-A-Time uint32 hash (matches `vise.joaat`).
[[nodiscard]] constexpr uint32_t compute_joaat32(std::string_view text) noexcept
{
    uint32_t hash = 0u;
    for (char c : text) {
        auto b = static_cast<unsigned char>(c);
        if (b >= static_cast<unsigned char>('A') && b <= static_cast<unsigned char>('Z'))
            b = static_cast<unsigned char>(b + (static_cast<unsigned char>('a') -
                                                static_cast<unsigned char>('A')));
        hash += static_cast<uint32_t>(b);
        hash += (hash << 10u);
        hash ^= (hash >> 6u);
    }
    hash += (hash << 3u);
    hash ^= (hash >> 11u);
    hash += (hash << 15u);
    return hash;
}

[[nodiscard]] constexpr unsigned char mm3_lower(char ch) noexcept
{
    auto b = static_cast<unsigned char>(ch);
    if (b >= static_cast<unsigned char>('A') && b <= static_cast<unsigned char>('Z'))
        return static_cast<unsigned char>(b + (static_cast<unsigned char>('a') -
                                               static_cast<unsigned char>('A')));
    if (b == static_cast<unsigned char>('\\'))
        return static_cast<unsigned char>('/');
    return b;
}

[[nodiscard]] constexpr uint64_t mm3_rotl64(uint64_t x, unsigned int r) noexcept
{
    return (x << r) | (x >> (64u - r));
}

[[nodiscard]] constexpr uint64_t mm3_fmix64(uint64_t k) noexcept
{
    k ^= k >> 33u;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33u;
    k *= 0xc4ceb9fe1a85ec53ULL;
    k ^= k >> 33u;
    return k;
}

// Case-insensitive MurmurHash3_x64_128 low 64-bit hash (seed = 0, A-Z -> a-z, '\' -> '/'),
// matching `vise.mm3_64` and GTA VI 1.0.2.1 `CModelInfo` keys.
[[nodiscard]] uint64_t compute_mm3_64(std::string_view text) noexcept
{
    constexpr uint64_t c1 = 0x87c37b91114253d5ULL;
    constexpr uint64_t c2 = 0x4cf5ad432745937fULL;

    const std::size_t len = text.size();
    const std::size_t nblocks = len / 16u;
    uint64_t h1 = 0u;
    uint64_t h2 = 0u;

    for (std::size_t i = 0u; i < nblocks; ++i) {
        uint64_t k1 = 0u;
        uint64_t k2 = 0u;
        const std::size_t base = i * 16u;
        for (std::size_t b = 0u; b < 8u; ++b) {
            k1 |= static_cast<uint64_t>(mm3_lower(text[base + b])) << (b * 8u);
            k2 |= static_cast<uint64_t>(mm3_lower(text[base + 8u + b])) << (b * 8u);
        }

        k1 *= c1;
        k1 = mm3_rotl64(k1, 31u);
        k1 *= c2;
        h1 ^= k1;

        h1 = mm3_rotl64(h1, 27u);
        h1 += h2;
        h1 = h1 * 5u + 0x52dce729ULL;

        k2 *= c2;
        k2 = mm3_rotl64(k2, 33u);
        k2 *= c1;
        h2 ^= k2;

        h2 = mm3_rotl64(h2, 31u);
        h2 += h1;
        h2 = h2 * 5u + 0x38495ab5ULL;
    }

    const std::size_t tail = nblocks * 16u;
    uint64_t k1 = 0u;
    uint64_t k2 = 0u;

    switch (len & 15u) {
    case 15u: k2 ^= static_cast<uint64_t>(mm3_lower(text[tail + 14u])) << 48u; [[fallthrough]];
    case 14u: k2 ^= static_cast<uint64_t>(mm3_lower(text[tail + 13u])) << 40u; [[fallthrough]];
    case 13u: k2 ^= static_cast<uint64_t>(mm3_lower(text[tail + 12u])) << 32u; [[fallthrough]];
    case 12u: k2 ^= static_cast<uint64_t>(mm3_lower(text[tail + 11u])) << 24u; [[fallthrough]];
    case 11u: k2 ^= static_cast<uint64_t>(mm3_lower(text[tail + 10u])) << 16u; [[fallthrough]];
    case 10u: k2 ^= static_cast<uint64_t>(mm3_lower(text[tail + 9u])) << 8u; [[fallthrough]];
    case 9u:
        k2 ^= static_cast<uint64_t>(mm3_lower(text[tail + 8u]));
        k2 *= c2;
        k2 = mm3_rotl64(k2, 33u);
        k2 *= c1;
        h2 ^= k2;
        [[fallthrough]];
    case 8u: k1 ^= static_cast<uint64_t>(mm3_lower(text[tail + 7u])) << 56u; [[fallthrough]];
    case 7u: k1 ^= static_cast<uint64_t>(mm3_lower(text[tail + 6u])) << 48u; [[fallthrough]];
    case 6u: k1 ^= static_cast<uint64_t>(mm3_lower(text[tail + 5u])) << 40u; [[fallthrough]];
    case 5u: k1 ^= static_cast<uint64_t>(mm3_lower(text[tail + 4u])) << 32u; [[fallthrough]];
    case 4u: k1 ^= static_cast<uint64_t>(mm3_lower(text[tail + 3u])) << 24u; [[fallthrough]];
    case 3u: k1 ^= static_cast<uint64_t>(mm3_lower(text[tail + 2u])) << 16u; [[fallthrough]];
    case 2u: k1 ^= static_cast<uint64_t>(mm3_lower(text[tail + 1u])) << 8u; [[fallthrough]];
    case 1u:
        k1 ^= static_cast<uint64_t>(mm3_lower(text[tail]));
        k1 *= c1;
        k1 = mm3_rotl64(k1, 31u);
        k1 *= c2;
        h1 ^= k1;
        break;
    default:
        break;
    }

    h1 ^= static_cast<uint64_t>(len);
    h2 ^= static_cast<uint64_t>(len);
    h1 += h2;
    h2 += h1;
    h1 = mm3_fmix64(h1);
    h2 = mm3_fmix64(h2);
    h1 += h2;
    return h1;
}

void format_hex_u64(uint64_t value, std::array<char, 18>& out) noexcept
{
    static constexpr char kHex[] = "0123456789ABCDEF";
    out[0] = '0';
    out[1] = 'x';
    for (int i = 0; i < 16; ++i) {
        const unsigned int shift = static_cast<unsigned int>((15 - i) * 4);
        out[static_cast<std::size_t>(2 + i)] = kHex[(value >> shift) & 0xFu];
    }
}

[[nodiscard]] bool parse_u64_digits(std::string_view text, uint64_t& out) noexcept
{
    if (text.empty())
        return false;
    bool hex = false;
    if (text.size() >= 2u && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
        hex = true;
        text.remove_prefix(2u);
        if (text.empty() || text.size() > 16u)
            return false;
    }
    uint64_t acc = 0u;
    if (hex) {
        for (char c : text) {
            uint64_t digit = 0u;
            if (c >= '0' && c <= '9')
                digit = static_cast<uint64_t>(c - '0');
            else if (c >= 'a' && c <= 'f')
                digit = static_cast<uint64_t>(10 + (c - 'a'));
            else if (c >= 'A' && c <= 'F')
                digit = static_cast<uint64_t>(10 + (c - 'A'));
            else
                return false;
            acc = (acc << 4u) | digit;
        }
        out = acc;
        return true;
    }
    for (char c : text) {
        if (c < '0' || c > '9')
            return false;
        const uint64_t digit = static_cast<uint64_t>(c - '0');
        if (acc > (std::numeric_limits<uint64_t>::max() - digit) / 10u)
            return false;
        acc = acc * 10u + digit;
    }
    out = acc;
    return true;
}

[[nodiscard]] bool read_i32_exact(lua_State* vm, int idx, int32_t& out) noexcept
{
    if (lua_type(vm, idx) != LUA_TNUMBER)
        return false;
    const double val = lua_tonumber(vm, idx);
    if (!std::isfinite(val) || std::floor(val) != val ||
        val < static_cast<double>(std::numeric_limits<int32_t>::min()) ||
        val > static_cast<double>(std::numeric_limits<int32_t>::max())) {
        return false;
    }
    out = static_cast<int32_t>(val);
    return true;
}

[[nodiscard]] bool read_u32_id(lua_State* vm, int idx, uint32_t& out) noexcept
{
    if (lua_type(vm, idx) != LUA_TNUMBER)
        return false;
    const double val = lua_tonumber(vm, idx);
    if (!std::isfinite(val) || std::floor(val) != val || val < 0.0 || val > 4294967295.0)
        return false;
    out = static_cast<uint32_t>(val);
    return true;
}

[[nodiscard]] bool read_f32_finite(lua_State* vm, int idx, float& out) noexcept
{
    if (lua_type(vm, idx) != LUA_TNUMBER)
        return false;
    const double val = lua_tonumber(vm, idx);
    if (!std::isfinite(val))
        return false;
    const float f = static_cast<float>(val);
    if (!std::isfinite(f))
        return false;
    out = f;
    return true;
}

[[nodiscard]] bool read_bool_or_01(lua_State* vm, int idx, bool& out) noexcept
{
    const int t = lua_type(vm, idx);
    if (t == LUA_TBOOLEAN) {
        out = lua_toboolean(vm, idx) != 0;
        return true;
    }
    if (t == LUA_TNUMBER) {
        const double v = lua_tonumber(vm, idx);
        if (v == 0.0) {
            out = false;
            return true;
        }
        if (v == 1.0) {
            out = true;
            return true;
        }
    }
    return false;
}

// Parses a 32-bit hash argument: uint32 number, "0x..." hex string, or JOAAT32 name string.
[[nodiscard]] bool read_u32_hash_arg(lua_State* vm, int idx, uint32_t& out, bool allow_name) noexcept
{
    const int t = lua_type(vm, idx);
    if (t == LUA_TNUMBER) {
        const double val = lua_tonumber(vm, idx);
        if (!std::isfinite(val) || std::floor(val) != val || val < 0.0 || val > 4294967295.0)
            return false;
        out = static_cast<uint32_t>(val);
        return true;
    }
    if (t == LUA_TSTRING) {
        std::size_t len = 0u;
        const char* raw = lua_tolstring(vm, idx, &len);
        if (!raw || len == 0u || std::memchr(raw, '\0', len) != nullptr)
            return false;
        const std::string_view sv(raw, len);
        if (sv.size() >= 2u && sv[0] == '0' && (sv[1] == 'x' || sv[1] == 'X')) {
            uint64_t parsed = 0u;
            if (!parse_u64_digits(sv, parsed) || parsed > 0xFFFFFFFFULL)
                return false;
            out = static_cast<uint32_t>(parsed);
            return true;
        }
        if (!allow_name)
            return false;
        out = compute_joaat32(sv);
        return true;
    }
    return false;
}

// Parses a 64-bit hash argument: exact integer number, "0x..." hex string,
// decimal uint64 string, or (when `hash_name_mm3` is true) a model name hashed via MM3-64.
[[nodiscard]] bool read_u64_hash_arg(lua_State* vm, int idx, uint64_t& out, bool hash_name_mm3) noexcept
{
    const int t = lua_type(vm, idx);
    if (t == LUA_TNUMBER) {
        const double val = lua_tonumber(vm, idx);
        if (!std::isfinite(val) || std::floor(val) != val || val < 0.0 || val > kMaxExactLuaInt)
            return false;
        out = static_cast<uint64_t>(val);
        return true;
    }
    if (t == LUA_TSTRING) {
        std::size_t len = 0u;
        const char* raw = lua_tolstring(vm, idx, &len);
        if (!raw || len == 0u || std::memchr(raw, '\0', len) != nullptr)
            return false;
        const std::string_view sv(raw, len);
        uint64_t parsed = 0u;
        if (parse_u64_digits(sv, parsed)) {
            out = parsed;
            return true;
        }
        if (hash_name_mm3) {
            out = compute_mm3_64(sv);
            return true;
        }
        return false;
    }
    return false;
}

[[nodiscard]] bool read_cstr_no_nul(lua_State* vm, int idx, std::string& out)
{
    if (lua_type(vm, idx) != LUA_TSTRING)
        return false;
    std::size_t len = 0u;
    const char* raw = lua_tolstring(vm, idx, &len);
    if (!raw || std::memchr(raw, '\0', len) != nullptr)
        return false;
    out.assign(raw, len);
    return true;
}

[[nodiscard]] bool parse_row_kind(lua_State* vm, int idx, int32_t& out_kind) noexcept
{
    const int t = lua_type(vm, idx);
    if (t == LUA_TNUMBER) {
        int32_t k = 0;
        if (!read_i32_exact(vm, idx, k) || k < VISE_SETTINGS_ROW_BOOL || k > VISE_SETTINGS_ROW_ACTION)
            return false;
        out_kind = k;
        return true;
    }
    if (t == LUA_TSTRING) {
        std::size_t len = 0u;
        const char* s = lua_tolstring(vm, idx, &len);
        if (!s)
            return false;
        const std::string_view name(s, len);
        if (name == "bool" || name == "toggle") {
            out_kind = VISE_SETTINGS_ROW_BOOL;
            return true;
        }
        if (name == "int") {
            out_kind = VISE_SETTINGS_ROW_INT;
            return true;
        }
        if (name == "float") {
            out_kind = VISE_SETTINGS_ROW_FLOAT;
            return true;
        }
        if (name == "list") {
            out_kind = VISE_SETTINGS_ROW_LIST;
            return true;
        }
        if (name == "action") {
            out_kind = VISE_SETTINGS_ROW_ACTION;
            return true;
        }
    }
    return false;
}

[[nodiscard]] const char* wardrobe_grant_reason(int32_t code) noexcept
{
    switch (code) {
    case 0: return "added";
    case 1: return "already_owned";
    case -1: return "wardrobe not ready";
    case -2: return "wardrobe not found";
    case -3: return "no item record";
    case -4: return "item factory refused";
    case -5: return "wardrobe refused";
    case -6: return "wardrobe fault";
    case -7: return "wardrobe slot unknown";
    case -8:
    case -9:
    case -10: return "wardrobe guid map refused";
    case -11: return "wardrobe guid belongs to another item";
    default: return "wardrobe grant failed";
    }
}

void VISE_CALL on_settings_page_closed_trampoline(void* user, uint32_t page_id) noexcept
{
    if (!user || page_id == 0u)
        return;
    auto* state = static_cast<SettingsPageRuntimeState*>(user);
    try {
        std::lock_guard<std::mutex> lock(state->closed_mutex);
        state->pending_closed_pages.push_back(page_id);
    } catch (...) {
    }
}

[[nodiscard]] SettingsPageRuntimeState::OwnedPage* find_owned_page(SettingsPageRuntimeState& state,
                                                                   uint32_t page_id) noexcept
{
    for (auto& page : state.pages) {
        if (page.id == page_id)
            return &page;
    }
    return nullptr;
}

[[nodiscard]] SettingsPageRuntimeState::OwnedRow* find_owned_row(SettingsPageRuntimeState& state,
                                                                 uint32_t row_id) noexcept
{
    for (auto& row : state.rows) {
        if (row.row_id == row_id)
            return &row;
    }
    return nullptr;
}

void invoke_lua_callback_1(lua_State* vm,
                           SettingsPageRuntimeState& state,
                           int& cb_ref,
                           const char* err_context,
                           auto&& push_arg)
{
    if (cb_ref == LUA_NOREF)
        return;
    const int saved_top = lua_gettop(vm);
    if (state.hooks.prepare_callback)
        state.hooks.prepare_callback(state.hooks.user);
    lua_getref(vm, cb_ref);
    push_arg(vm);
    if (state.hooks.set_in_tick_event)
        state.hooks.set_in_tick_event(state.hooks.user, true);
    const int status = lua_pcall(vm, 1, 0, 0);
    if (state.hooks.set_in_tick_event)
        state.hooks.set_in_tick_event(state.hooks.user, false);
    if (status != LUA_OK) {
        if (state.hooks.report_error)
            state.hooks.report_error(state.hooks.user, vm, err_context);
        if (cb_ref != LUA_NOREF)
            lua_unref(vm, std::exchange(cb_ref, LUA_NOREF));
    }
    lua_settop(vm, saved_top);
}

// ============================================================================
// Native Settings Pages (`vise.gameui.settings_page.*`)
// ============================================================================

int l_settings_page_create(lua_State* vm)
{
    auto& state = state_from_upvalue(vm);
    const auto* bridge = resolve_gameui(state);
    if (!bridge)
        return push_gameui_unavailable(vm);
    if (!bridge_has(*bridge, offsetof(vise_gameui_api_v1, settings_page_create),
                    sizeof(bridge->settings_page_create)) ||
        !bridge->settings_page_create) {
        return push_gameui_status(vm, VISE_ERR_NOT_SUPPORTED);
    }

    std::string title;
    if (!read_cstr_no_nul(vm, 1, title) || title.empty())
        return push_gameui_error(vm, "title must be a non-empty string");

    try {
        state.pages.reserve(state.pages.size() + 1u);
    } catch (...) {
        return push_gameui_status(vm, VISE_ERR_OUT_OF_MEMORY);
    }

    uint32_t page_id = 0u;
    const vise_status_t status = bridge->settings_page_create(bridge->ctx, title.c_str(), &page_id);
    if (status != VISE_OK || page_id == 0u)
        return push_gameui_status(vm, status == VISE_OK ? VISE_ERR_INTERNAL : status);

    state.pages.push_back(SettingsPageRuntimeState::OwnedPage{page_id, LUA_NOREF, false});
    return push_gameui_id(vm, status, page_id);
}

int l_settings_page_destroy(lua_State* vm)
{
    auto& state = state_from_upvalue(vm);
    const auto* bridge = resolve_gameui(state);
    if (!bridge)
        return push_gameui_unavailable(vm);
    if (!bridge_has(*bridge, offsetof(vise_gameui_api_v1, settings_page_destroy),
                    sizeof(bridge->settings_page_destroy)) ||
        !bridge->settings_page_destroy) {
        return push_gameui_status(vm, VISE_ERR_NOT_SUPPORTED);
    }

    uint32_t page_id = 0u;
    if (!read_u32_id(vm, 1, page_id) || page_id == 0u)
        return push_gameui_error(vm, "page_id must be a positive uint32");

    // Unregister any native close callback before destroying the page so no
    // UI-thread callback races with teardown.
    if (auto* owned = find_owned_page(state, page_id); owned && owned->native_close_hooked) {
        if (bridge_has(*bridge, offsetof(vise_gameui_api_v1, on_settings_page_closed),
                       sizeof(bridge->on_settings_page_closed)) &&
            bridge->on_settings_page_closed) {
            (void)bridge->on_settings_page_closed(bridge->ctx, page_id, nullptr, nullptr);
        }
        owned->native_close_hooked = false;
    }

    const vise_status_t status = bridge->settings_page_destroy(bridge->ctx, page_id);
    if (status == VISE_OK || status == VISE_ERR_NOT_FOUND) {
        for (auto& page : state.pages) {
            if (page.id == page_id && page.close_cb_ref != LUA_NOREF)
                lua_unref(vm, std::exchange(page.close_cb_ref, LUA_NOREF));
        }
        std::erase_if(state.pages, [page_id](const auto& p) { return p.id == page_id; });
        std::erase_if(state.tabs, [page_id](const auto& t) { return t.page_id == page_id; });
        std::erase_if(state.sections, [page_id](const auto& s) { return s.page_id == page_id; });
        for (auto& row : state.rows) {
            if (row.page_id == page_id) {
                if (row.callback_ref != LUA_NOREF)
                    lua_unref(vm, std::exchange(row.callback_ref, LUA_NOREF));
                row.row_id = 0u;
            }
        }
        std::erase_if(state.rows, [](const auto& r) { return r.row_id == 0u; });
        {
            std::lock_guard<std::mutex> lock(state.closed_mutex);
            std::erase(state.pending_closed_pages, page_id);
        }
    }
    return push_gameui_ok(vm, status);
}

int l_settings_page_tab_add(lua_State* vm)
{
    auto& state = state_from_upvalue(vm);
    const auto* bridge = resolve_gameui(state);
    if (!bridge)
        return push_gameui_unavailable(vm);
    if (!bridge_has(*bridge, offsetof(vise_gameui_api_v1, settings_page_tab_add),
                    sizeof(bridge->settings_page_tab_add)) ||
        !bridge->settings_page_tab_add) {
        return push_gameui_status(vm, VISE_ERR_NOT_SUPPORTED);
    }

    uint32_t page_id = 0u;
    if (!read_u32_id(vm, 1, page_id) || page_id == 0u)
        return push_gameui_error(vm, "page_id must be a positive uint32");
    std::string label;
    if (!read_cstr_no_nul(vm, 2, label) || label.empty())
        return push_gameui_error(vm, "label must be a non-empty string");

    try {
        state.tabs.reserve(state.tabs.size() + 1u);
    } catch (...) {
        return push_gameui_status(vm, VISE_ERR_OUT_OF_MEMORY);
    }

    uint32_t tab_id = 0u;
    const vise_status_t status =
        bridge->settings_page_tab_add(bridge->ctx, page_id, label.c_str(), &tab_id);
    if (status != VISE_OK || tab_id == 0u)
        return push_gameui_status(vm, status == VISE_OK ? VISE_ERR_INTERNAL : status);

    state.tabs.push_back(SettingsPageRuntimeState::OwnedTab{page_id, tab_id});
    return push_gameui_id(vm, status, tab_id);
}

int l_settings_page_section_add(lua_State* vm)
{
    auto& state = state_from_upvalue(vm);
    const auto* bridge = resolve_gameui(state);
    if (!bridge)
        return push_gameui_unavailable(vm);
    if (!bridge_has(*bridge, offsetof(vise_gameui_api_v1, settings_page_section_add),
                    sizeof(bridge->settings_page_section_add)) ||
        !bridge->settings_page_section_add) {
        return push_gameui_status(vm, VISE_ERR_NOT_SUPPORTED);
    }

    uint32_t tab_id = 0u;
    if (!read_u32_id(vm, 1, tab_id) || tab_id == 0u)
        return push_gameui_error(vm, "tab_id must be a positive uint32");
    std::string label;
    if (!read_cstr_no_nul(vm, 2, label) || label.empty())
        return push_gameui_error(vm, "label must be a non-empty string");

    try {
        state.sections.reserve(state.sections.size() + 1u);
    } catch (...) {
        return push_gameui_status(vm, VISE_ERR_OUT_OF_MEMORY);
    }

    uint32_t section_id = 0u;
    const vise_status_t status =
        bridge->settings_page_section_add(bridge->ctx, tab_id, label.c_str(), &section_id);
    if (status != VISE_OK || section_id == 0u)
        return push_gameui_status(vm, status == VISE_OK ? VISE_ERR_INTERNAL : status);

    uint32_t page_id = 0u;
    for (const auto& t : state.tabs) {
        if (t.tab_id == tab_id) {
            page_id = t.page_id;
            break;
        }
    }
    state.sections.push_back(SettingsPageRuntimeState::OwnedSection{page_id, tab_id, section_id});
    return push_gameui_id(vm, status, section_id);
}

// Reads an array of 1..128 non-empty strings from Lua table at `tbl_idx` into `out`.
[[nodiscard]] bool read_string_options_array(lua_State* vm,
                                             int tbl_idx,
                                             std::vector<std::string>& out,
                                             const char*& err_msg)
{
    tbl_idx = abs_index(vm, tbl_idx);
    if (lua_type(vm, tbl_idx) != LUA_TTABLE) {
        err_msg = "list options must be an array of strings";
        return false;
    }
    const int count = static_cast<int>(lua_objlen(vm, tbl_idx));
    if (count < 1 || static_cast<std::size_t>(count) > kMaxSettingsListOptions) {
        err_msg = "list options must contain 1 to 128 strings";
        return false;
    }
    out.clear();
    out.reserve(static_cast<std::size_t>(count));
    for (int i = 1; i <= count; ++i) {
        lua_rawgeti(vm, tbl_idx, i);
        std::string item;
        const bool ok = read_cstr_no_nul(vm, -1, item) && !item.empty();
        lua_pop(vm, 1);
        if (!ok) {
            err_msg = "each list option must be a non-empty string without NUL";
            return false;
        }
        out.push_back(std::move(item));
    }
    return true;
}

// `row_add(section_id, spec_table)` OR `row_add(section_id, label, kind?, value_or_opts?, on_change?)`
int l_settings_page_row_add(lua_State* vm)
{
    auto& state = state_from_upvalue(vm);
    const auto* bridge = resolve_gameui(state);
    if (!bridge)
        return push_gameui_unavailable(vm);
    if (!bridge_has(*bridge, offsetof(vise_gameui_api_v1, settings_page_row_add),
                    sizeof(bridge->settings_page_row_add)) ||
        !bridge->settings_page_row_add) {
        return push_gameui_status(vm, VISE_ERR_NOT_SUPPORTED);
    }

    uint32_t section_id = 0u;
    if (!read_u32_id(vm, 1, section_id) || section_id == 0u)
        return push_gameui_error(vm, "section_id must be a positive uint32");

    std::string label;
    std::string help;
    bool has_help = false;
    int32_t kind = VISE_SETTINGS_ROW_BOOL;
    std::vector<std::string> owned_options;
    int cb_stack_idx = 0;

    vise_gameui_settings_row_desc_v1 desc{};
    desc.size = sizeof(desc);
    desc.int_min = 0;
    desc.int_max = 100;
    desc.int_step = 1;
    desc.float_min = 0.0f;
    desc.float_max = 1.0f;
    desc.float_step = 0.1f;

    bool has_value = false;
    bool has_default = false;

    auto read_opts_table = [&](int tidx, bool require_label) -> const char* {
        tidx = abs_index(vm, tidx);
        if (require_label) {
            lua_getfield(vm, tidx, "label");
            const bool ok = read_cstr_no_nul(vm, -1, label) && !label.empty();
            lua_pop(vm, 1);
            if (!ok)
                return "row spec requires a non-empty string label";
        }
        lua_getfield(vm, tidx, "kind");
        if (!lua_isnil(vm, -1)) {
            const bool ok = parse_row_kind(vm, -1, kind);
            lua_pop(vm, 1);
            if (!ok)
                return "kind must be \"bool\", \"int\", \"float\", \"list\", \"action\", or 0..4";
        } else {
            lua_pop(vm, 1);
            lua_getfield(vm, tidx, "type");
            if (!lua_isnil(vm, -1)) {
                const bool ok = parse_row_kind(vm, -1, kind);
                lua_pop(vm, 1);
                if (!ok)
                    return "type must be \"bool\", \"int\", \"float\", \"list\", \"action\", or 0..4";
            } else {
                lua_pop(vm, 1);
            }
        }

        lua_getfield(vm, tidx, "help");
        if (!lua_isnil(vm, -1)) {
            if (!read_cstr_no_nul(vm, -1, help)) {
                lua_pop(vm, 1);
                return "help must be a string without NUL";
            }
            has_help = true;
        }
        lua_pop(vm, 1);

        if (kind == VISE_SETTINGS_ROW_BOOL) {
            lua_getfield(vm, tidx, "value");
            if (!lua_isnil(vm, -1)) {
                bool b = false;
                if (!read_bool_or_01(vm, -1, b)) {
                    lua_pop(vm, 1);
                    return "bool row value must be boolean or 0/1";
                }
                desc.int_value = b ? 1 : 0;
                has_value = true;
            }
            lua_pop(vm, 1);

            lua_getfield(vm, tidx, "default");
            if (!lua_isnil(vm, -1)) {
                bool b = false;
                if (!read_bool_or_01(vm, -1, b)) {
                    lua_pop(vm, 1);
                    return "bool row default must be boolean or 0/1";
                }
                desc.int_default = b ? 1 : 0;
                has_default = true;
            }
            lua_pop(vm, 1);
        } else if (kind == VISE_SETTINGS_ROW_INT) {
            lua_getfield(vm, tidx, "min");
            if (!lua_isnil(vm, -1)) {
                if (!read_i32_exact(vm, -1, desc.int_min)) {
                    lua_pop(vm, 1);
                    return "int row min must be an int32";
                }
            }
            lua_pop(vm, 1);

            lua_getfield(vm, tidx, "max");
            if (!lua_isnil(vm, -1)) {
                if (!read_i32_exact(vm, -1, desc.int_max)) {
                    lua_pop(vm, 1);
                    return "int row max must be an int32";
                }
            }
            lua_pop(vm, 1);

            lua_getfield(vm, tidx, "step");
            if (!lua_isnil(vm, -1)) {
                if (!read_i32_exact(vm, -1, desc.int_step) || desc.int_step <= 0) {
                    lua_pop(vm, 1);
                    return "int row step must be a positive int32";
                }
            }
            lua_pop(vm, 1);

            lua_getfield(vm, tidx, "value");
            if (!lua_isnil(vm, -1)) {
                if (!read_i32_exact(vm, -1, desc.int_value)) {
                    lua_pop(vm, 1);
                    return "int row value must be an int32";
                }
                has_value = true;
            }
            lua_pop(vm, 1);

            lua_getfield(vm, tidx, "default");
            if (!lua_isnil(vm, -1)) {
                if (!read_i32_exact(vm, -1, desc.int_default)) {
                    lua_pop(vm, 1);
                    return "int row default must be an int32";
                }
                has_default = true;
            }
            lua_pop(vm, 1);
        } else if (kind == VISE_SETTINGS_ROW_FLOAT) {
            lua_getfield(vm, tidx, "min");
            if (!lua_isnil(vm, -1)) {
                if (!read_f32_finite(vm, -1, desc.float_min)) {
                    lua_pop(vm, 1);
                    return "float row min must be a finite number";
                }
            }
            lua_pop(vm, 1);

            lua_getfield(vm, tidx, "max");
            if (!lua_isnil(vm, -1)) {
                if (!read_f32_finite(vm, -1, desc.float_max)) {
                    lua_pop(vm, 1);
                    return "float row max must be a finite number";
                }
            }
            lua_pop(vm, 1);

            lua_getfield(vm, tidx, "step");
            if (!lua_isnil(vm, -1)) {
                if (!read_f32_finite(vm, -1, desc.float_step) || desc.float_step <= 0.0f) {
                    lua_pop(vm, 1);
                    return "float row step must be a positive finite number";
                }
            }
            lua_pop(vm, 1);

            lua_getfield(vm, tidx, "value");
            if (!lua_isnil(vm, -1)) {
                if (!read_f32_finite(vm, -1, desc.float_value)) {
                    lua_pop(vm, 1);
                    return "float row value must be a finite number";
                }
                has_value = true;
            }
            lua_pop(vm, 1);

            lua_getfield(vm, tidx, "default");
            if (!lua_isnil(vm, -1)) {
                if (!read_f32_finite(vm, -1, desc.float_default)) {
                    lua_pop(vm, 1);
                    return "float row default must be a finite number";
                }
                has_default = true;
            }
            lua_pop(vm, 1);
        } else if (kind == VISE_SETTINGS_ROW_LIST) {
            lua_getfield(vm, tidx, "options");
            const char* opt_err = nullptr;
            const bool ok = read_string_options_array(vm, -1, owned_options, opt_err);
            lua_pop(vm, 1);
            if (!ok)
                return opt_err;

            lua_getfield(vm, tidx, "value");
            if (!lua_isnil(vm, -1)) {
                if (!read_i32_exact(vm, -1, desc.int_value)) {
                    lua_pop(vm, 1);
                    return "list row value must be a 0-based int32 index";
                }
                has_value = true;
            }
            lua_pop(vm, 1);

            lua_getfield(vm, tidx, "default");
            if (!lua_isnil(vm, -1)) {
                if (!read_i32_exact(vm, -1, desc.int_default)) {
                    lua_pop(vm, 1);
                    return "list row default must be a 0-based int32 index";
                }
                has_default = true;
            }
            lua_pop(vm, 1);
        }

        lua_getfield(vm, tidx, "on_change");
        if (!lua_isnil(vm, -1)) {
            if (lua_type(vm, -1) != LUA_TFUNCTION) {
                lua_pop(vm, 1);
                return "on_change must be a function";
            }
            cb_stack_idx = lua_gettop(vm); // leaves callback on stack until ref'd
        } else {
            lua_pop(vm, 1);
            lua_getfield(vm, tidx, "on_action");
            if (!lua_isnil(vm, -1)) {
                if (lua_type(vm, -1) != LUA_TFUNCTION) {
                    lua_pop(vm, 1);
                    return "on_action must be a function";
                }
                cb_stack_idx = lua_gettop(vm);
            } else {
                lua_pop(vm, 1);
            }
        }
        return nullptr;
    };

    if (lua_type(vm, 2) == LUA_TTABLE) {
        const char* err = read_opts_table(2, true);
        if (err)
            return push_gameui_error(vm, err);
        if (cb_stack_idx == 0 && !lua_isnoneornil(vm, 3)) {
            if (lua_type(vm, 3) != LUA_TFUNCTION)
                return push_gameui_error(vm, "on_change must be a function");
            cb_stack_idx = 3;
        }
    } else {
        if (!read_cstr_no_nul(vm, 2, label) || label.empty())
            return push_gameui_error(vm, "label must be a non-empty string or row spec table");
        if (!lua_isnoneornil(vm, 3) && !parse_row_kind(vm, 3, kind))
            return push_gameui_error(
                vm, "kind must be \"bool\", \"int\", \"float\", \"list\", \"action\", or 0..4");

        if (!lua_isnoneornil(vm, 4)) {
            if (lua_type(vm, 4) == LUA_TTABLE) {
                if (kind == VISE_SETTINGS_ROW_LIST && lua_objlen(vm, 4) > 0u) {
                    const char* opt_err = nullptr;
                    if (!read_string_options_array(vm, 4, owned_options, opt_err))
                        return push_gameui_error(vm, opt_err);
                } else {
                    const char* err = read_opts_table(4, false);
                    if (err)
                        return push_gameui_error(vm, err);
                }
            } else if (kind == VISE_SETTINGS_ROW_BOOL) {
                bool b = false;
                if (!read_bool_or_01(vm, 4, b))
                    return push_gameui_error(vm, "bool row value must be boolean or 0/1");
                desc.int_value = b ? 1 : 0;
                has_value = true;
            } else if (kind == VISE_SETTINGS_ROW_INT) {
                if (!read_i32_exact(vm, 4, desc.int_value))
                    return push_gameui_error(vm, "int row value must be an int32");
                has_value = true;
            } else if (kind == VISE_SETTINGS_ROW_FLOAT) {
                if (!read_f32_finite(vm, 4, desc.float_value))
                    return push_gameui_error(vm, "float row value must be a finite number");
                has_value = true;
            } else if (kind == VISE_SETTINGS_ROW_ACTION) {
                if (lua_type(vm, 4) == LUA_TFUNCTION) {
                    cb_stack_idx = 4;
                } else if (read_cstr_no_nul(vm, 4, help)) {
                    has_help = true;
                } else {
                    return push_gameui_error(vm, "action row arg 4 must be a callback, help string, or options table");
                }
            } else {
                return push_gameui_error(vm, "list row requires an options array or spec table");
            }
        } else if (kind == VISE_SETTINGS_ROW_LIST) {
            return push_gameui_error(vm, "list row requires options");
        }

        if (cb_stack_idx == 0 && !lua_isnoneornil(vm, 5)) {
            if (lua_type(vm, 5) != LUA_TFUNCTION)
                return push_gameui_error(vm, "on_change must be a function");
            cb_stack_idx = 5;
        }
    }

    if (cb_stack_idx != 0 &&
        (!bridge_has(*bridge, offsetof(vise_gameui_api_v1, settings_page_row_poll),
                     sizeof(bridge->settings_page_row_poll)) ||
         !bridge->settings_page_row_poll)) {
        return push_gameui_status(vm, VISE_ERR_NOT_SUPPORTED);
    }

    // Fill coherent defaults before calling Core.
    desc.kind = kind;
    desc.label = label.c_str();
    desc.help = has_help ? help.c_str() : nullptr;

    if (kind == VISE_SETTINGS_ROW_BOOL) {
        if (!has_default)
            desc.int_default = desc.int_value;
    } else if (kind == VISE_SETTINGS_ROW_INT) {
        if (desc.int_min > desc.int_max)
            return push_gameui_error(vm, "int row min must be <= max");
        if (!has_value)
            desc.int_value = desc.int_min;
        desc.int_value = std::clamp(desc.int_value, desc.int_min, desc.int_max);
        if (!has_default)
            desc.int_default = desc.int_value;
        desc.int_default = std::clamp(desc.int_default, desc.int_min, desc.int_max);
    } else if (kind == VISE_SETTINGS_ROW_FLOAT) {
        if (desc.float_min > desc.float_max)
            return push_gameui_error(vm, "float row min must be <= max");
        if (!has_value)
            desc.float_value = desc.float_min;
        desc.float_value = std::clamp(desc.float_value, desc.float_min, desc.float_max);
        if (!has_default)
            desc.float_default = desc.float_value;
        desc.float_default = std::clamp(desc.float_default, desc.float_min, desc.float_max);
    } else if (kind == VISE_SETTINGS_ROW_LIST) {
        const int32_t max_idx = static_cast<int32_t>(owned_options.size()) - 1;
        if (!has_value)
            desc.int_value = 0;
        desc.int_value = std::clamp(desc.int_value, 0, max_idx);
        if (!has_default)
            desc.int_default = desc.int_value;
        desc.int_default = std::clamp(desc.int_default, 0, max_idx);
    }

    std::vector<const char*> option_ptrs;
    if (kind == VISE_SETTINGS_ROW_LIST) {
        option_ptrs.reserve(owned_options.size());
        for (const auto& opt : owned_options)
            option_ptrs.push_back(opt.c_str());
        desc.options = option_ptrs.data();
        desc.option_count = static_cast<uint32_t>(option_ptrs.size());
    }

    try {
        state.rows.reserve(state.rows.size() + 1u);
    } catch (...) {
        return push_gameui_status(vm, VISE_ERR_OUT_OF_MEMORY);
    }

    int cb_ref = LUA_NOREF;
    if (cb_stack_idx != 0) {
        lua_pushvalue(vm, cb_stack_idx);
        cb_ref = lua_ref(vm, -1);
        lua_pop(vm, 1);
    }

    uint32_t row_id = 0u;
    const vise_status_t status =
        bridge->settings_page_row_add(bridge->ctx, section_id, &desc, &row_id);
    if (status != VISE_OK || row_id == 0u) {
        if (cb_ref != LUA_NOREF)
            lua_unref(vm, cb_ref);
        return push_gameui_status(vm, status == VISE_OK ? VISE_ERR_INTERNAL : status);
    }

    uint32_t page_id = 0u;
    uint32_t tab_id = 0u;
    for (const auto& sec : state.sections) {
        if (sec.section_id == section_id) {
            page_id = sec.page_id;
            tab_id = sec.tab_id;
            break;
        }
    }
    state.rows.push_back(
        SettingsPageRuntimeState::OwnedRow{page_id, tab_id, section_id, row_id, kind, cb_ref});
    return push_gameui_id(vm, status, row_id);
}

int l_settings_page_row_set(lua_State* vm)
{
    auto& state = state_from_upvalue(vm);
    const auto* bridge = resolve_gameui(state);
    if (!bridge)
        return push_gameui_unavailable(vm);

    uint32_t row_id = 0u;
    if (!read_u32_id(vm, 1, row_id) || row_id == 0u)
        return push_gameui_error(vm, "row_id must be a positive uint32");

    const auto* tracked = find_owned_row(state, row_id);
    const bool has_set_int =
        bridge_has(*bridge, offsetof(vise_gameui_api_v1, settings_page_row_set_int),
                   sizeof(bridge->settings_page_row_set_int)) &&
        bridge->settings_page_row_set_int != nullptr;
    const bool has_set_float =
        bridge_has(*bridge, offsetof(vise_gameui_api_v1, settings_page_row_set_float),
                   sizeof(bridge->settings_page_row_set_float)) &&
        bridge->settings_page_row_set_float != nullptr;

    if (tracked != nullptr) {
        if (tracked->kind == VISE_SETTINGS_ROW_ACTION)
            return push_gameui_error(vm, "action rows do not hold a value");
        if (tracked->kind == VISE_SETTINGS_ROW_FLOAT) {
            if (!has_set_float)
                return push_gameui_status(vm, VISE_ERR_NOT_SUPPORTED);
            float fval = 0.0f;
            if (!read_f32_finite(vm, 2, fval))
                return push_gameui_error(vm, "float row value must be a finite number");
            return push_gameui_ok(vm, bridge->settings_page_row_set_float(bridge->ctx, row_id, fval));
        }
        if (!has_set_int)
            return push_gameui_status(vm, VISE_ERR_NOT_SUPPORTED);
        int32_t ival = 0;
        if (tracked->kind == VISE_SETTINGS_ROW_BOOL) {
            bool b = false;
            if (!read_bool_or_01(vm, 2, b))
                return push_gameui_error(vm, "bool row value must be boolean or 0/1");
            ival = b ? 1 : 0;
        } else if (!read_i32_exact(vm, 2, ival)) {
            return push_gameui_error(vm, "row value must be an int32");
        }
        return push_gameui_ok(vm, bridge->settings_page_row_set_int(bridge->ctx, row_id, ival));
    }

    // Untracked row id: infer int vs float from Lua type.
    if (lua_type(vm, 2) == LUA_TBOOLEAN) {
        if (!has_set_int)
            return push_gameui_status(vm, VISE_ERR_NOT_SUPPORTED);
        return push_gameui_ok(
            vm, bridge->settings_page_row_set_int(bridge->ctx, row_id, lua_toboolean(vm, 2) ? 1 : 0));
    }
    int32_t ival = 0;
    if (read_i32_exact(vm, 2, ival) && has_set_int) {
        const vise_status_t st = bridge->settings_page_row_set_int(bridge->ctx, row_id, ival);
        if (st != VISE_ERR_INVALID_ARG || !has_set_float)
            return push_gameui_ok(vm, st);
    }
    float fval = 0.0f;
    if (read_f32_finite(vm, 2, fval)) {
        if (!has_set_float)
            return push_gameui_status(vm, VISE_ERR_NOT_SUPPORTED);
        return push_gameui_ok(vm, bridge->settings_page_row_set_float(bridge->ctx, row_id, fval));
    }
    return push_gameui_error(vm, "value must be a boolean or finite number");
}

int l_settings_page_row_set_range(lua_State* vm)
{
    auto& state = state_from_upvalue(vm);
    const auto* bridge = resolve_gameui(state);
    if (!bridge)
        return push_gameui_unavailable(vm);
    if (!bridge_has(*bridge, offsetof(vise_gameui_api_v1, settings_page_row_set_range),
                    sizeof(bridge->settings_page_row_set_range)) ||
        !bridge->settings_page_row_set_range) {
        return push_gameui_status(vm, VISE_ERR_NOT_SUPPORTED);
    }

    uint32_t row_id = 0u;
    if (!read_u32_id(vm, 1, row_id) || row_id == 0u)
        return push_gameui_error(vm, "row_id must be a positive uint32");

    const auto* tracked = find_owned_row(state, row_id);
    if (tracked && tracked->kind == VISE_SETTINGS_ROW_FLOAT) {
        float fmin = 0.0f;
        float fmax = 0.0f;
        float fstep = 0.0f;
        if (!read_f32_finite(vm, 2, fmin) || !read_f32_finite(vm, 3, fmax) || fmin > fmax)
            return push_gameui_error(vm, "float range requires finite min <= max");
        if (!lua_isnoneornil(vm, 4) && (!read_f32_finite(vm, 4, fstep) || fstep < 0.0f))
            return push_gameui_error(vm, "float step must be a non-negative finite number");
        return push_gameui_ok(
            vm, bridge->settings_page_row_set_range(bridge->ctx, row_id, 0, 0, 0, fmin, fmax, fstep));
    }

    int32_t imin = 0;
    int32_t imax = 0;
    int32_t istep = 0;
    if (read_i32_exact(vm, 2, imin) && read_i32_exact(vm, 3, imax) && imin <= imax) {
        if (!lua_isnoneornil(vm, 4) && (!read_i32_exact(vm, 4, istep) || istep < 0))
            return push_gameui_error(vm, "int step must be a non-negative int32");
        float fmin = static_cast<float>(imin);
        float fmax = static_cast<float>(imax);
        float fstep = static_cast<float>(istep);
        return push_gameui_ok(
            vm, bridge->settings_page_row_set_range(bridge->ctx, row_id, imin, imax, istep, fmin, fmax, fstep));
    }

    float fmin = 0.0f;
    float fmax = 0.0f;
    float fstep = 0.0f;
    if (!read_f32_finite(vm, 2, fmin) || !read_f32_finite(vm, 3, fmax) || fmin > fmax)
        return push_gameui_error(vm, "range requires finite min <= max");
    if (!lua_isnoneornil(vm, 4) && (!read_f32_finite(vm, 4, fstep) || fstep < 0.0f))
        return push_gameui_error(vm, "step must be a non-negative finite number");
    return push_gameui_ok(
        vm, bridge->settings_page_row_set_range(bridge->ctx, row_id, 0, 0, 0, fmin, fmax, fstep));
}

int l_settings_page_row_set_help(lua_State* vm)
{
    auto& state = state_from_upvalue(vm);
    const auto* bridge = resolve_gameui(state);
    if (!bridge)
        return push_gameui_unavailable(vm);
    if (!bridge_has(*bridge, offsetof(vise_gameui_api_v1, settings_page_row_set_help),
                    sizeof(bridge->settings_page_row_set_help)) ||
        !bridge->settings_page_row_set_help) {
        return push_gameui_status(vm, VISE_ERR_NOT_SUPPORTED);
    }

    uint32_t row_id = 0u;
    if (!read_u32_id(vm, 1, row_id) || row_id == 0u)
        return push_gameui_error(vm, "row_id must be a positive uint32");

    std::string help;
    if (!lua_isnoneornil(vm, 2) && !read_cstr_no_nul(vm, 2, help))
        return push_gameui_error(vm, "help must be a string without NUL");

    return push_gameui_ok(
        vm, bridge->settings_page_row_set_help(bridge->ctx, row_id, help.empty() ? nullptr : help.c_str()));
}

int l_settings_page_row_set_visible_when(lua_State* vm)
{
    auto& state = state_from_upvalue(vm);
    const auto* bridge = resolve_gameui(state);
    if (!bridge)
        return push_gameui_unavailable(vm);
    if (!bridge_has(*bridge, offsetof(vise_gameui_api_v1, settings_page_row_set_visible_when),
                    sizeof(bridge->settings_page_row_set_visible_when)) ||
        !bridge->settings_page_row_set_visible_when) {
        return push_gameui_status(vm, VISE_ERR_NOT_SUPPORTED);
    }

    uint32_t row_id = 0u;
    if (!read_u32_id(vm, 1, row_id) || row_id == 0u)
        return push_gameui_error(vm, "row_id must be a positive uint32");

    uint32_t controller_row_id = 0u;
    if (!lua_isnoneornil(vm, 2)) {
        if (!read_u32_id(vm, 2, controller_row_id))
            return push_gameui_error(vm, "controller_row_id must be a uint32 or nil");
    }

    if (controller_row_id == 0u) {
        return push_gameui_ok(
            vm, bridge->settings_page_row_set_visible_when(bridge->ctx, row_id, 0u, 0, 0));
    }

    int32_t min_val = 1;
    if (!lua_isnoneornil(vm, 3)) {
        if (lua_type(vm, 3) == LUA_TBOOLEAN) {
            min_val = lua_toboolean(vm, 3) ? 1 : 0;
        } else if (!read_i32_exact(vm, 3, min_val)) {
            return push_gameui_error(vm, "min_value must be an int32 or boolean");
        }
    }

    int32_t max_val = min_val;
    if (!lua_isnoneornil(vm, 4)) {
        if (lua_type(vm, 4) == LUA_TBOOLEAN) {
            max_val = lua_toboolean(vm, 4) ? 1 : 0;
        } else if (!read_i32_exact(vm, 4, max_val)) {
            return push_gameui_error(vm, "max_value must be an int32 or boolean");
        }
    }

    return push_gameui_ok(vm, bridge->settings_page_row_set_visible_when(
                                  bridge->ctx, row_id, controller_row_id, min_val, max_val));
}

int l_settings_page_row_poll(lua_State* vm)
{
    auto& state = state_from_upvalue(vm);
    const auto* bridge = resolve_gameui(state);
    if (!bridge)
        return push_gameui_unavailable(vm);
    if (!bridge_has(*bridge, offsetof(vise_gameui_api_v1, settings_page_row_poll),
                    sizeof(bridge->settings_page_row_poll)) ||
        !bridge->settings_page_row_poll) {
        return push_gameui_status(vm, VISE_ERR_NOT_SUPPORTED);
    }

    uint32_t row_id = 0u;
    if (!read_u32_id(vm, 1, row_id) || row_id == 0u)
        return push_gameui_error(vm, "row_id must be a positive uint32");

    int32_t int_val = 0;
    float float_val = 0.0f;
    int32_t changed = 0;
    const vise_status_t status =
        bridge->settings_page_row_poll(bridge->ctx, row_id, &int_val, &float_val, &changed);
    if (status != VISE_OK)
        return push_gameui_status(vm, status);

    const auto* tracked = find_owned_row(state, row_id);
    if (tracked && tracked->kind == VISE_SETTINGS_ROW_BOOL)
        lua_pushboolean(vm, int_val != 0);
    else if (tracked && tracked->kind == VISE_SETTINGS_ROW_FLOAT)
        lua_pushnumber(vm, static_cast<double>(float_val));
    else
        lua_pushnumber(vm, static_cast<double>(int_val));
    lua_pushboolean(vm, changed != 0);
    return 2;
}

int l_settings_page_open(lua_State* vm)
{
    auto& state = state_from_upvalue(vm);
    const auto* bridge = resolve_gameui(state);
    if (!bridge)
        return push_gameui_unavailable(vm);
    if (!bridge_has(*bridge, offsetof(vise_gameui_api_v1, settings_page_open),
                    sizeof(bridge->settings_page_open)) ||
        !bridge->settings_page_open) {
        return push_gameui_status(vm, VISE_ERR_NOT_SUPPORTED);
    }

    uint32_t page_id = 0u;
    if (!read_u32_id(vm, 1, page_id) || page_id == 0u)
        return push_gameui_error(vm, "page_id must be a positive uint32");

    return push_gameui_ok(vm, bridge->settings_page_open(bridge->ctx, page_id));
}

int l_settings_page_is_open(lua_State* vm)
{
    auto& state = state_from_upvalue(vm);
    const auto* bridge = resolve_gameui(state);
    if (!bridge)
        return push_gameui_unavailable(vm);
    if (!bridge_has(*bridge, offsetof(vise_gameui_api_v1, settings_page_is_open),
                    sizeof(bridge->settings_page_is_open)) ||
        !bridge->settings_page_is_open) {
        return push_gameui_status(vm, VISE_ERR_NOT_SUPPORTED);
    }

    uint32_t page_id = 0u;
    if (!read_u32_id(vm, 1, page_id) || page_id == 0u)
        return push_gameui_error(vm, "page_id must be a positive uint32");

    int32_t open = 0;
    const vise_status_t status = bridge->settings_page_is_open(bridge->ctx, page_id, &open);
    if (status != VISE_OK)
        return push_gameui_status(vm, status);
    lua_pushboolean(vm, open != 0);
    return 1;
}

int l_settings_page_get_focused_row(lua_State* vm)
{
    auto& state = state_from_upvalue(vm);
    const auto* bridge = resolve_gameui(state);
    if (!bridge)
        return push_gameui_unavailable(vm);
    if (!bridge_has(*bridge, offsetof(vise_gameui_api_v1, settings_page_get_focused_row),
                    sizeof(bridge->settings_page_get_focused_row)) ||
        !bridge->settings_page_get_focused_row) {
        return push_gameui_status(vm, VISE_ERR_NOT_SUPPORTED);
    }

    uint32_t page_id = 0u;
    if (!read_u32_id(vm, 1, page_id) || page_id == 0u)
        return push_gameui_error(vm, "page_id must be a positive uint32");

    uint32_t focused_row = 0u;
    const vise_status_t status =
        bridge->settings_page_get_focused_row(bridge->ctx, page_id, &focused_row);
    return push_gameui_id(vm, status, focused_row);
}

int l_settings_page_select_tab(lua_State* vm)
{
    auto& state = state_from_upvalue(vm);
    const auto* bridge = resolve_gameui(state);
    if (!bridge)
        return push_gameui_unavailable(vm);
    if (!bridge_has(*bridge, offsetof(vise_gameui_api_v1, settings_page_select_tab),
                    sizeof(bridge->settings_page_select_tab)) ||
        !bridge->settings_page_select_tab) {
        return push_gameui_status(vm, VISE_ERR_NOT_SUPPORTED);
    }

    uint32_t page_id = 0u;
    uint32_t tab_id = 0u;
    if (!read_u32_id(vm, 1, page_id) || page_id == 0u)
        return push_gameui_error(vm, "page_id must be a positive uint32");
    if (!read_u32_id(vm, 2, tab_id) || tab_id == 0u)
        return push_gameui_error(vm, "tab_id must be a positive uint32");

    return push_gameui_ok(vm, bridge->settings_page_select_tab(bridge->ctx, page_id, tab_id));
}

int l_settings_page_on_close(lua_State* vm)
{
    auto& state = state_from_upvalue(vm);
    const auto* bridge = resolve_gameui(state);
    if (!bridge)
        return push_gameui_unavailable(vm);
    if (!bridge_has(*bridge, offsetof(vise_gameui_api_v1, on_settings_page_closed),
                    sizeof(bridge->on_settings_page_closed)) ||
        !bridge->on_settings_page_closed) {
        return push_gameui_status(vm, VISE_ERR_NOT_SUPPORTED);
    }

    uint32_t page_id = 0u;
    if (!read_u32_id(vm, 1, page_id) || page_id == 0u)
        return push_gameui_error(vm, "page_id must be a positive uint32");

    const bool clearing = lua_isnoneornil(vm, 2);
    if (!clearing && lua_type(vm, 2) != LUA_TFUNCTION)
        return push_gameui_error(vm, "callback must be a function or nil");

    auto* owned = find_owned_page(state, page_id);
    if (!owned) {
        try {
            state.pages.push_back(SettingsPageRuntimeState::OwnedPage{page_id, LUA_NOREF, false});
            owned = &state.pages.back();
        } catch (...) {
            return push_gameui_status(vm, VISE_ERR_OUT_OF_MEMORY);
        }
    }

    if (clearing) {
        const vise_status_t status =
            bridge->on_settings_page_closed(bridge->ctx, page_id, nullptr, nullptr);
        if (status == VISE_OK || status == VISE_ERR_NOT_FOUND) {
            owned->native_close_hooked = false;
            if (owned->close_cb_ref != LUA_NOREF)
                lua_unref(vm, std::exchange(owned->close_cb_ref, LUA_NOREF));
        }
        return push_gameui_ok(vm, status);
    }

    lua_pushvalue(vm, 2);
    const int new_ref = lua_ref(vm, -1);
    lua_pop(vm, 1);

    const vise_status_t status = bridge->on_settings_page_closed(
        bridge->ctx, page_id, &on_settings_page_closed_trampoline, &state);
    if (status != VISE_OK) {
        lua_unref(vm, new_ref);
        return push_gameui_status(vm, status);
    }

    if (owned->close_cb_ref != LUA_NOREF)
        lua_unref(vm, owned->close_cb_ref);
    owned->close_cb_ref = new_ref;
    owned->native_close_hooked = true;
    state.hooked_bridge = bridge;
    return push_gameui_ok(vm, VISE_OK);
}

// ============================================================================
// Extended `vise.wardrobe.*` bindings
// ============================================================================

int l_wardrobe_grant(lua_State* vm)
{
    auto& state = state_from_upvalue(vm);
    if (is_outside_tick(state))
        return push_wardrobe_error(vm, "grant requires a script tick");
    auto* host = resolve_host(state);
    if (!host)
        return push_wardrobe_error(vm, "unavailable");

    uint32_t item_hash = 0u;
    if (!read_u32_hash_arg(vm, 1, item_hash, true) || item_hash == 0u)
        return push_wardrobe_error(vm, "expected a non-zero item hash or name");

    uint32_t slot_hash = 0u;
    if (!lua_isnoneornil(vm, 2) && !read_u32_hash_arg(vm, 2, slot_hash, true))
        return push_wardrobe_error(vm, "expected a uint32 slot hash or name");

    uint32_t mode = 1u;
    if (!lua_isnoneornil(vm, 3) && !read_u32_id(vm, 3, mode))
        return push_wardrobe_error(vm, "expected a uint32 mode");

    uint32_t variant = 0u;
    if (!lua_isnoneornil(vm, 4) && !read_u32_hash_arg(vm, 4, variant, true))
        return push_wardrobe_error(vm, "expected a uint32 variant hash or name");

    vise::NativeCall call{};
    if (!call.push_u32(item_hash) || !call.push_u32(slot_hash) || !call.push_u32(mode))
        return push_wardrobe_error(vm, "out_of_memory");
    uint64_t native_hash = kNativeWardrobeGrant;
    if (variant != 0u) {
        if (!call.push_u32(variant))
            return push_wardrobe_error(vm, "out_of_memory");
        native_hash = kNativeWardrobeGrantV;
    }

    const vise_status_t status = host->invoke_native(native_hash, call);
    if (status != VISE_OK)
        return push_wardrobe_error(vm, vise_status_name(status));

    const int32_t code = call.return_i32();
    lua_pushboolean(vm, code >= 0 ? 1 : 0);
    lua_pushstring(vm, wardrobe_grant_reason(code));
    lua_pushnumber(vm, static_cast<double>(code));
    return 3;
}

int l_wardrobe_slot_of(lua_State* vm)
{
    auto& state = state_from_upvalue(vm);
    if (is_outside_tick(state))
        return push_wardrobe_error(vm, "slot_of requires a script tick");
    auto* host = resolve_host(state);
    if (!host)
        return push_wardrobe_error(vm, "unavailable");

    uint32_t item_hash = 0u;
    if (!read_u32_hash_arg(vm, 1, item_hash, true) || item_hash == 0u)
        return push_wardrobe_error(vm, "expected a non-zero item hash or name");

    vise::NativeCall call{};
    if (!call.push_u32(item_hash))
        return push_wardrobe_error(vm, "out_of_memory");
    const vise_status_t status = host->invoke_native(kNativeWardrobeSlotOf, call);
    if (status != VISE_OK)
        return push_wardrobe_error(vm, vise_status_name(status));

    lua_pushnumber(vm, static_cast<double>(call.return_u32()));
    return 1;
}

int l_wardrobe_set_content_tag(lua_State* vm)
{
    auto& state = state_from_upvalue(vm);
    if (is_outside_tick(state))
        return push_wardrobe_error(vm, "set_content_tag requires a script tick");
    auto* host = resolve_host(state);
    if (!host)
        return push_wardrobe_error(vm, "unavailable");

    uint64_t tag = 0u;
    if (!read_u64_hash_arg(vm, 1, tag, false) || tag == 0u)
        return push_wardrobe_error(vm, "tag_hash must be a non-zero 64-bit hex/decimal key");

    bool enabled = false;
    if (!read_bool_or_01(vm, 2, enabled))
        return push_wardrobe_error(vm, "enabled must be a boolean or 0/1");

    vise::NativeCall call{};
    if (!call.push_u64(tag) || !call.push_bool(enabled))
        return push_wardrobe_error(vm, "out_of_memory");
    const vise_status_t status = host->invoke_native(kNativeSetOutfitContentTag, call);
    if (status != VISE_OK)
        return push_wardrobe_error(vm, vise_status_name(status));

    lua_pushboolean(vm, call.return_bool() ? 1 : 0);
    return 1;
}

int l_wardrobe_is_content_tag_on(lua_State* vm)
{
    auto& state = state_from_upvalue(vm);
    if (is_outside_tick(state))
        return push_wardrobe_error(vm, "is_content_tag_on requires a script tick");
    auto* host = resolve_host(state);
    if (!host)
        return push_wardrobe_error(vm, "unavailable");

    uint64_t tag = 0u;
    if (!read_u64_hash_arg(vm, 1, tag, false) || tag == 0u)
        return push_wardrobe_error(vm, "tag_hash must be a non-zero 64-bit hex/decimal key");

    vise::NativeCall call{};
    if (!call.push_u64(tag))
        return push_wardrobe_error(vm, "out_of_memory");
    const vise_status_t status = host->invoke_native(kNativeIsOutfitContentTagOn, call);
    if (status != VISE_OK)
        return push_wardrobe_error(vm, vise_status_name(status));

    lua_pushboolean(vm, call.return_bool() ? 1 : 0);
    return 1;
}

int l_wardrobe_item_content_tag(lua_State* vm)
{
    auto& state = state_from_upvalue(vm);
    if (is_outside_tick(state))
        return push_wardrobe_error(vm, "item_content_tag requires a script tick");
    auto* host = resolve_host(state);
    if (!host)
        return push_wardrobe_error(vm, "unavailable");

    uint32_t item_hash = 0u;
    if (!read_u32_hash_arg(vm, 1, item_hash, true) || item_hash == 0u)
        return push_wardrobe_error(vm, "expected a non-zero item hash or name");

    uint32_t variant = 0u;
    if (!lua_isnoneornil(vm, 2) && !read_u32_hash_arg(vm, 2, variant, true))
        return push_wardrobe_error(vm, "expected a uint32 variant hash or name");

    vise::NativeCall call{};
    if (!call.push_u32(item_hash) || !call.push_u32(variant))
        return push_wardrobe_error(vm, "out_of_memory");
    const vise_status_t status = host->invoke_native(kNativeGetOutfitItemContentTag, call);
    if (status != VISE_OK)
        return push_wardrobe_error(vm, vise_status_name(status));

    const uint64_t tag = call.return_u64();
    if (tag == 0u) {
        lua_pushnil(vm);
        return 1;
    }
    std::array<char, 18> hex{};
    format_hex_u64(tag, hex);
    lua_pushlstring(vm, hex.data(), hex.size());
    return 1;
}

int l_wardrobe_load_collection(lua_State* vm)
{
    auto& state = state_from_upvalue(vm);
    if (is_outside_tick(state))
        return push_wardrobe_error(vm, "load_collection requires a script tick");
    auto* host = resolve_host(state);
    if (!host)
        return push_wardrobe_error(vm, "unavailable");

    int32_t collection_id = 0;
    if (!read_i32_exact(vm, 1, collection_id))
        return push_wardrobe_error(vm, "collection_id must be an int32");

    vise::NativeCall call{};
    if (!call.push_i32(collection_id))
        return push_wardrobe_error(vm, "out_of_memory");
    const vise_status_t status = host->invoke_native(kNativeOutfitCollectionLoad, call);
    if (status != VISE_OK)
        return push_wardrobe_error(vm, vise_status_name(status));

    lua_pushboolean(vm, call.return_bool() ? 1 : 0);
    return 1;
}

int l_wardrobe_collection_item(lua_State* vm)
{
    auto& state = state_from_upvalue(vm);
    if (is_outside_tick(state))
        return push_wardrobe_error(vm, "collection_item requires a script tick");
    auto* host = resolve_host(state);
    if (!host)
        return push_wardrobe_error(vm, "unavailable");

    int32_t collection_id = 0;
    int32_t index = 0;
    if (!read_i32_exact(vm, 1, collection_id))
        return push_wardrobe_error(vm, "collection_id must be an int32");
    if (!read_i32_exact(vm, 2, index))
        return push_wardrobe_error(vm, "index must be an int32");

    vise::NativeCall call{};
    if (!call.push_i32(collection_id) || !call.push_i32(index))
        return push_wardrobe_error(vm, "out_of_memory");
    const vise_status_t status = host->invoke_native(kNativeOutfitCollectionItem, call);
    if (status != VISE_OK)
        return push_wardrobe_error(vm, vise_status_name(status));

    const uint64_t packed = call.return_u64();
    if (packed == 0u) {
        lua_pushnil(vm);
        return 1;
    }

    std::array<char, 18> hex{};
    format_hex_u64(packed, hex);
    const uint32_t item_hash = static_cast<uint32_t>(packed & 0xFFFFFFFFULL);
    const uint32_t variant = static_cast<uint32_t>(packed >> 32u);
    lua_pushlstring(vm, hex.data(), hex.size());
    lua_pushnumber(vm, static_cast<double>(item_hash));
    lua_pushnumber(vm, static_cast<double>(variant));
    return 3;
}

int l_wardrobe_request_model_outfit(lua_State* vm)
{
    auto& state = state_from_upvalue(vm);
    if (is_outside_tick(state))
        return push_wardrobe_error(vm, "request_model_outfit requires a script tick");
    auto* host = resolve_host(state);
    if (!host)
        return push_wardrobe_error(vm, "unavailable");

    uint64_t model_hash = 0u;
    if (!read_u64_hash_arg(vm, 1, model_hash, true) || model_hash == 0u)
        return push_wardrobe_error(vm, "model must be a non-zero 64-bit hash or model name");

    uint32_t outfit_hash = 0u;
    if (!read_u32_hash_arg(vm, 2, outfit_hash, true) || outfit_hash == 0u)
        return push_wardrobe_error(vm, "outfit must be a non-zero uint32 hash or name");

    vise::NativeCall call{};
    if (!call.push_u64(model_hash) || !call.push_u32(outfit_hash))
        return push_wardrobe_error(vm, "out_of_memory");
    const vise_status_t status = host->invoke_native(kNativeModelOutfitRequest, call);
    if (status != VISE_OK)
        return push_wardrobe_error(vm, vise_status_name(status));

    const vise::NativeHandle handle = call.return_handle();
    if (!handle.valid()) {
        lua_pushnil(vm);
        return 1;
    }

    char raw[16]{};
    std::memcpy(raw, &handle.lo, 8u);
    std::memcpy(raw + 8u, &handle.hi, 8u);
    lua_pushlstring(vm, raw, sizeof(raw));
    return 1;
}

void push_bound_method(lua_State* vm,
                       SettingsPageRuntimeState& state,
                       lua_CFunction fn,
                       const char* debug_name,
                       const char* field_name)
{
    lua_pushlightuserdata(vm, &state);
    lua_pushcclosure(vm, fn, debug_name, 1);
    lua_setfield(vm, -2, field_name);
}

} // namespace

SettingsPageRuntimeState::~SettingsPageRuntimeState() noexcept
{
    release_settings_page_runtime(nullptr, *this);
}

bool register_settings_page_and_wardrobe_api(lua_State* vm,
                                             int vise_table_idx,
                                             SettingsPageRuntimeState& state,
                                             const SettingsPageHostHooks& hooks)
{
    if (!vm)
        return false;

    state.hooks = hooks;

    const int saved_top = lua_gettop(vm);
    int resolved_vise_idx = 0;
    if (vise_table_idx == 0) {
        lua_getglobal(vm, "vise");
        if (lua_type(vm, -1) != LUA_TTABLE) {
            lua_settop(vm, saved_top);
            return false;
        }
        resolved_vise_idx = lua_gettop(vm);
    } else {
        resolved_vise_idx = abs_index(vm, vise_table_idx);
        if (lua_type(vm, resolved_vise_idx) != LUA_TTABLE)
            return false;
    }

    const int vise_was_ro = lua_getreadonly(vm, resolved_vise_idx);
    if (vise_was_ro)
        lua_setreadonly(vm, resolved_vise_idx, 0);

    // 1. Attach `vise.gameui.settings_page`.
    lua_getfield(vm, resolved_vise_idx, "gameui");
    if (lua_type(vm, -1) != LUA_TTABLE) {
        lua_pop(vm, 1);
        lua_createtable(vm, 0, 1);
        lua_pushvalue(vm, -1);
        lua_setfield(vm, resolved_vise_idx, "gameui");
    }
    const int gameui_idx = lua_gettop(vm);
    const int gameui_was_ro = lua_getreadonly(vm, gameui_idx);
    if (gameui_was_ro)
        lua_setreadonly(vm, gameui_idx, 0);

    lua_createtable(vm, 0, 15);
    push_bound_method(vm, state, l_settings_page_create, "vise.gameui.settings_page.create", "create");
    push_bound_method(vm, state, l_settings_page_destroy, "vise.gameui.settings_page.destroy", "destroy");
    push_bound_method(vm, state, l_settings_page_tab_add, "vise.gameui.settings_page.tab_add", "tab_add");
    push_bound_method(vm, state, l_settings_page_section_add, "vise.gameui.settings_page.section_add", "section_add");
    push_bound_method(vm, state, l_settings_page_row_add, "vise.gameui.settings_page.row_add", "row_add");
    push_bound_method(vm, state, l_settings_page_row_set, "vise.gameui.settings_page.row_set", "row_set");
    push_bound_method(vm, state, l_settings_page_row_set_range, "vise.gameui.settings_page.row_set_range", "row_set_range");
    push_bound_method(vm, state, l_settings_page_row_set_help, "vise.gameui.settings_page.row_set_help", "row_set_help");
    push_bound_method(vm, state, l_settings_page_row_set_visible_when,
                      "vise.gameui.settings_page.row_set_visible_when", "row_set_visible_when");
    push_bound_method(vm, state, l_settings_page_row_poll, "vise.gameui.settings_page.row_poll", "row_poll");
    push_bound_method(vm, state, l_settings_page_open, "vise.gameui.settings_page.open", "open");
    push_bound_method(vm, state, l_settings_page_is_open, "vise.gameui.settings_page.is_open", "is_open");
    push_bound_method(vm, state, l_settings_page_get_focused_row,
                      "vise.gameui.settings_page.get_focused_row", "get_focused_row");
    push_bound_method(vm, state, l_settings_page_select_tab, "vise.gameui.settings_page.select_tab", "select_tab");
    push_bound_method(vm, state, l_settings_page_on_close, "vise.gameui.settings_page.on_close", "on_close");
    lua_setreadonly(vm, -1, 1);
    lua_setfield(vm, gameui_idx, "settings_page");

    if (gameui_was_ro)
        lua_setreadonly(vm, gameui_idx, 1);
    lua_pop(vm, 1);

    // 2. Extend `vise.wardrobe`.
    lua_getfield(vm, resolved_vise_idx, "wardrobe");
    if (lua_type(vm, -1) != LUA_TTABLE) {
        lua_pop(vm, 1);
        lua_createtable(vm, 0, 8);
        lua_pushvalue(vm, -1);
        lua_setfield(vm, resolved_vise_idx, "wardrobe");
    }
    const int wardrobe_idx = lua_gettop(vm);
    const int wardrobe_was_ro = lua_getreadonly(vm, wardrobe_idx);
    if (wardrobe_was_ro)
        lua_setreadonly(vm, wardrobe_idx, 0);

    push_bound_method(vm, state, l_wardrobe_grant, "vise.wardrobe.grant", "grant");
    push_bound_method(vm, state, l_wardrobe_slot_of, "vise.wardrobe.slot_of", "slot_of");
    push_bound_method(vm, state, l_wardrobe_set_content_tag, "vise.wardrobe.set_content_tag", "set_content_tag");
    push_bound_method(vm, state, l_wardrobe_is_content_tag_on, "vise.wardrobe.is_content_tag_on", "is_content_tag_on");
    push_bound_method(vm, state, l_wardrobe_item_content_tag, "vise.wardrobe.item_content_tag", "item_content_tag");
    push_bound_method(vm, state, l_wardrobe_load_collection, "vise.wardrobe.load_collection", "load_collection");
    push_bound_method(vm, state, l_wardrobe_collection_item, "vise.wardrobe.collection_item", "collection_item");
    push_bound_method(vm, state, l_wardrobe_request_model_outfit,
                      "vise.wardrobe.request_model_outfit", "request_model_outfit");

    if (wardrobe_was_ro)
        lua_setreadonly(vm, wardrobe_idx, 1);
    lua_pop(vm, 1);

    if (vise_was_ro)
        lua_setreadonly(vm, resolved_vise_idx, 1);

    lua_settop(vm, saved_top);
    return true;
}

void pump_settings_page_events(lua_State* vm, SettingsPageRuntimeState& state)
{
    if (!vm)
        return;

    // 1. Poll tracked rows with `on_change` callbacks.
    if (!state.rows.empty()) {
        const auto* bridge = resolve_gameui(state);
        if (bridge &&
            bridge_has(*bridge, offsetof(vise_gameui_api_v1, settings_page_row_poll),
                       sizeof(bridge->settings_page_row_poll)) &&
            bridge->settings_page_row_poll) {
            const std::size_t count = state.rows.size();
            for (std::size_t i = 0u; i < count && i < state.rows.size(); ++i) {
                const auto entry = state.rows[i];
                if (entry.row_id == 0u || entry.callback_ref == LUA_NOREF)
                    continue;
                int32_t int_val = 0;
                float float_val = 0.0f;
                int32_t changed = 0;
                const vise_status_t status = bridge->settings_page_row_poll(
                    bridge->ctx, entry.row_id, &int_val, &float_val, &changed);
                if (status == VISE_ERR_NOT_FOUND) {
                    lua_unref(vm, entry.callback_ref);
                    if (i < state.rows.size() && state.rows[i].row_id == entry.row_id)
                        state.rows[i].callback_ref = LUA_NOREF;
                    continue;
                }
                if (status != VISE_OK || changed == 0)
                    continue;

                int cb_ref = entry.callback_ref;
                invoke_lua_callback_1(vm, state, cb_ref, "settings page row callback failed",
                                      [&](lua_State* L) {
                                          if (entry.kind == VISE_SETTINGS_ROW_BOOL)
                                              lua_pushboolean(L, int_val != 0);
                                          else if (entry.kind == VISE_SETTINGS_ROW_FLOAT)
                                              lua_pushnumber(L, static_cast<double>(float_val));
                                          else
                                              lua_pushnumber(L, static_cast<double>(int_val));
                                      });
                if (cb_ref == LUA_NOREF) {
                    if (auto* live = find_owned_row(state, entry.row_id))
                        live->callback_ref = LUA_NOREF;
                }
            }
        }
    }

    // 2. Drain UI-thread `on_close` notifications safely outside the mutex.
    std::vector<uint32_t> closed_batch;
    {
        std::lock_guard<std::mutex> lock(state.closed_mutex);
        if (!state.pending_closed_pages.empty())
            closed_batch.swap(state.pending_closed_pages);
    }

    for (uint32_t page_id : closed_batch) {
        auto* page = find_owned_page(state, page_id);
        if (!page || page->close_cb_ref == LUA_NOREF)
            continue;
        int cb_ref = page->close_cb_ref;
        invoke_lua_callback_1(vm, state, cb_ref, "settings page on_close callback failed",
                              [page_id](lua_State* L) {
                                  lua_pushnumber(L, static_cast<double>(page_id));
                              });
        if (cb_ref == LUA_NOREF) {
            if (auto* live = find_owned_page(state, page_id))
                live->close_cb_ref = LUA_NOREF;
        }
    }
}

void release_settings_page_runtime(lua_State* vm, SettingsPageRuntimeState& state) noexcept
{
    const auto* bridge = resolve_gameui(state);
    const auto* close_bridge = bridge ? bridge : state.hooked_bridge;

    // Unregister every native close callback BEFORE destroying pages or clearing state.
    if (close_bridge &&
        bridge_has(*close_bridge, offsetof(vise_gameui_api_v1, on_settings_page_closed),
                   sizeof(close_bridge->on_settings_page_closed)) &&
        close_bridge->on_settings_page_closed) {
        for (auto& page : state.pages) {
            if (page.native_close_hooked) {
                (void)close_bridge->on_settings_page_closed(close_bridge->ctx, page.id, nullptr, nullptr);
                page.native_close_hooked = false;
            }
        }
    }

    if (bridge &&
        bridge_has(*bridge, offsetof(vise_gameui_api_v1, settings_page_destroy),
                   sizeof(bridge->settings_page_destroy)) &&
        bridge->settings_page_destroy) {
        for (const auto& page : state.pages) {
            if (page.id != 0u)
                (void)bridge->settings_page_destroy(bridge->ctx, page.id);
        }
    }

    if (vm != nullptr) {
        for (auto& page : state.pages) {
            if (page.close_cb_ref != LUA_NOREF)
                lua_unref(vm, std::exchange(page.close_cb_ref, LUA_NOREF));
        }
        for (auto& row : state.rows) {
            if (row.callback_ref != LUA_NOREF)
                lua_unref(vm, std::exchange(row.callback_ref, LUA_NOREF));
        }
    }

    state.pages.clear();
    state.tabs.clear();
    state.sections.clear();
    state.rows.clear();
    {
        std::lock_guard<std::mutex> lock(state.closed_mutex);
        state.pending_closed_pages.clear();
    }
    state.hooked_bridge = nullptr;
}

} // namespace vise::luau
