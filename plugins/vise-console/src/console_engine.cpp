#include "console_engine.hpp"
#include "console_diagnostics.hpp"

#include <vise/mod_package.hpp>
#include <vise/native_registry.hpp>
#include <vise_game.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <iomanip>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace vise::console {
namespace {
using namespace std::string_view_literals;
using Error = std::runtime_error;
namespace fs = std::filesystem;

constexpr size_t kMaxAliasDepth = 8;
constexpr size_t kMaxAliasNameLen = 32;
constexpr size_t kMaxAliasBodyLen = 512;
constexpr size_t kMaxHistoryFileBytes = 256u * 1024u;
constexpr size_t kMaxHistoryLineBytes = 1024u;

constexpr std::array<std::string_view, 23> kBuiltinCommands = {
    "alias",    "clear",   "emit",   "eval",    "filter",  "find",   "hash", "help",
    "history",  "log",     "lua",    "packages","peek",    "perf",   "plugins",
    "reload",   "scripts", "search", "set",     "status",  "unalias","vars", "vfs",
};

std::string upper(std::string_view text)
{
    std::string result(text);
    for (char& c : result)
        if (c >= 'a' && c <= 'z')
            c = static_cast<char>(c - 'a' + 'A');
    return result;
}

std::string lower(std::string_view text)
{
    std::string result(text);
    for (char& c : result)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    return result;
}

bool contains_substr(std::string_view haystack, std::string_view needle, bool case_sensitive)
{
    if (needle.empty())
        return true;
    if (case_sensitive)
        return haystack.find(needle) != std::string_view::npos;
    return lower(haystack).find(lower(needle)) != std::string::npos;
}

bool starts_with_icase(std::string_view text, std::string_view prefix)
{
    if (prefix.size() > text.size())
        return false;
    for (size_t i = 0; i < prefix.size(); ++i) {
        char a = text[i];
        char b = prefix[i];
        if (a >= 'A' && a <= 'Z')
            a = static_cast<char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z')
            b = static_cast<char>(b - 'A' + 'a');
        if (a != b)
            return false;
    }
    return true;
}

std::string_view level_name(vise_log_level_t level)
{
    switch (level) {
    case VISE_LOG_TRACE: return "TRACE";
    case VISE_LOG_DEBUG: return "DEBUG";
    case VISE_LOG_INFO: return "INFO";
    case VISE_LOG_WARN: return "WARN";
    case VISE_LOG_ERROR: return "ERROR";
    }
    return "LOG";
}

std::optional<vise_log_level_t> parse_log_level(std::string_view token)
{
    const auto k = upper(token);
    if (k == "TRACE")
        return VISE_LOG_TRACE;
    if (k == "DEBUG")
        return VISE_LOG_DEBUG;
    if (k == "INFO")
        return VISE_LOG_INFO;
    if (k == "WARN" || k == "WARNING")
        return VISE_LOG_WARN;
    if (k == "ERROR" || k == "ERR")
        return VISE_LOG_ERROR;
    return std::nullopt;
}

std::string hex(uint64_t value, int width = 16)
{
    std::ostringstream s;
    s << "0x" << std::uppercase << std::hex << std::setfill('0') << std::setw(width) << value;
    return s.str();
}

std::string result(uint64_t value)
{
    std::ostringstream s;
    s << hex(value) << " (i64=" << std::bit_cast<int64_t>(value)
      << ", f32=" << std::bit_cast<float>(static_cast<uint32_t>(value)) << ')';
    return s.str();
}

template<class T>
T number(std::string_view text, int base = 10)
{
    if (text.empty())
        throw Error("missing number");
    T value{};
    if constexpr (std::is_floating_point_v<T>) {
        std::istringstream input{std::string(text)};
        input.imbue(std::locale::classic());
        if (input >> std::noskipws >> value && input.eof() && std::isfinite(value))
            return value;
    } else {
        const auto end = text.data() + text.size();
        const auto parsed = std::from_chars(text.data(), end, value, base);
        if (parsed.ec == std::errc{} && parsed.ptr == end)
            return value;
    }
    throw Error("invalid number or variable: " + std::string(text));
}

uint64_t integer(std::string_view text)
{
    if (text.starts_with("0x") || text.starts_with("0X"))
        return number<uint64_t>(text.substr(2), 16);
    return number<uint64_t>(text);
}

std::string_view trim(std::string_view s)
{
    const auto start = s.find_first_not_of(" \t\r\n");
    return start == s.npos ? ""sv : s.substr(start, s.find_last_not_of(" \t\r\n") - start + 1);
}

std::string unquote(std::string_view s)
{
    if (s.size() < 2 || s.front() != '"' || s.back() != '"')
        throw Error("expected quoted string");
    std::string value;
    for (size_t i = 1; i < s.size() - 1; ++i) {
        if (s[i] == '"')
            throw Error("unexpected quote");
        if (s[i] == '\\' && (s[i+1] == '"' || s[i+1] == '\\'))
            ++i;
        value += s[i];
    }
    return value;
}

// Only split at top level. Quoted spaces and vector commas belong to the expression.
std::vector<std::string> tokens(std::string_view line)
{
    std::vector<std::string> words;
    bool quoted = false, grouped = false;
    size_t start = 0;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (quoted && c == '\\') {
            ++i;
        } else if (c == '"') {
            quoted = !quoted;
        } else if (!quoted && (c == '(' || c == ')')) {
            if (grouped == (c == '('))
                throw Error("invalid parentheses");
            grouped = c == '(';
        } else if (!quoted && !grouped && (c == ' ' || c == '\t' || c == '=')) {
            if (i > start)
                words.emplace_back(line.substr(start, i - start));
            if (c == '=')
                words.emplace_back("=");
            start = i + 1;
        }
    }
    if (quoted || grouped)
        throw Error("unclosed quote or parenthesis");
    if (start < line.size())
        words.emplace_back(line.substr(start));
    return words;
}

std::string_view leading_word(std::string_view trimmed)
{
    const auto sep = trimmed.find_first_of(" \t=");
    return sep == std::string_view::npos ? trimmed : trimmed.substr(0, sep);
}

std::string sanitize_history_line(std::string_view raw)
{
    while (!raw.empty() && (raw.back() == '\r' || raw.back() == '\n'))
        raw.remove_suffix(1);
    raw = trim(raw);
    if (raw.empty() || raw.size() > kMaxHistoryLineBytes)
        return {};
    std::string clean;
    clean.reserve(raw.size());
    for (const char c : raw) {
        const auto uc = static_cast<unsigned char>(c);
        if (c == '\t')
            clean.push_back(' ');
        else if (uc < 0x20u || uc == 0x7Fu)
            return {};
        else
            clean.push_back(c);
    }
    return clean;
}

void push_unique_icase(std::vector<std::string>& out, std::set<std::string>& seen, std::string item)
{
    const auto key = lower(item);
    if (seen.insert(key).second)
        out.push_back(std::move(item));
}

void rank_candidates(const std::vector<std::string>& pool, std::string_view prefix,
                     std::vector<std::string>& out, std::set<std::string>& seen)
{
    std::vector<std::string> first, rest;
    for (const auto& item : pool) {
        if (prefix.empty() || starts_with_icase(item, prefix))
            first.push_back(item);
        else if (contains_substr(item, prefix, false))
            rest.push_back(item);
    }
    auto cmp = [](const std::string& a, const std::string& b) { return lower(a) < lower(b); };
    std::sort(first.begin(), first.end(), cmp);
    std::sort(rest.begin(), rest.end(), cmp);
    for (auto& s : first)
        push_unique_icase(out, seen, std::move(s));
    for (auto& s : rest)
        push_unique_icase(out, seen, std::move(s));
}

// The registry validates verified_x64_sig but discards it. Retain the optional
// display hints from flat, validated native records in the generated map.
std::map<std::string, std::string> hints(std::string_view json)
{
    std::map<std::string, std::string> found;
    constexpr auto key = "\"verified_x64_sig\""sv;
    for (auto pos = json.find(key); pos != json.npos; pos = json.find(key, pos + key.size())) {
        const auto start = json.rfind('{', pos);
        if (start == json.npos)
            continue;
        auto record = json.substr(start, json.find('}', pos) - start);
        auto field = [record](std::string_view name) {
            auto i = record.find(name);
            if (i == record.npos || (i = record.find('"', i + name.size())) == record.npos)
                return std::string{};
            return std::string(record.substr(i + 1, record.find('"', i + 1) - i - 1));
        };
        found[upper(field("\"name\""))] = field(key);
    }
    return found;
}
struct ViseBuiltin {
    std::string_view name;
    uint64_t hash;
};

// Exact 64-bit hashes from core/include/vise/*.hpp and sdk/include/vise_story.hpp.
constexpr ViseBuiltin kViseBuiltins[] = {
    {"VISE::_SHOW_HINT", 0x56495345484E5431ull},
    {"VISE::_SET_INTERACTION_PROMPT_TEXT", 0x5649534549505431ull},
    {"VISE::_SET_TEXT_LABEL", 0x5649534554584C31ull},
    {"VISE::_CLEAR_TEXT_LABEL", 0x5649534554584C30ull},
    {"VISE::_GET_TEXT_LABEL", 0x5649534554584C47ull},
    {"VISE::_ADD_TEXT_MESSAGE", 0x5649534554584D31ull},
    {"VISE::_LOAD_OUTFIT_COLLECTION", 0x564953454F434C31ull},
    {"VISE::_REQUEST_MODEL_OUTFIT", 0x564953454D4F5231ull},
    {"VISE::_GET_OUTFIT_COLLECTION_ITEM", 0x564953454F434931ull},
    {"VISE::_SET_OUTFIT_CONTENT_TAG", 0x564953454F435431ull},
    {"VISE::_IS_OUTFIT_CONTENT_TAG_ON", 0x564953454F435432ull},
    {"VISE::_GET_OUTFIT_ITEM_CONTENT_TAG", 0x564953454F435433ull},
    {"VISE::_CREATE_VEHICLE", 0x5649534543525631ull},
    {"VISE::_CREATE_PED", 0x5649534550454431ull},
    {"VISE::_CREATE_OBJECT", 0x5649534543524F31ull},
    {"VISE::_CREATE_PED_TRACKED", 0x5649534554525031ull},
    {"VISE::_CREATE_VEHICLE_TRACKED", 0x5649534554525631ull},
    {"VISE::_CREATE_OBJECT_TRACKED", 0x5649534554524F31ull},
    {"VISE::_CREATE_RESULT", 0x5649534554525231ull},
    {"VISE::_CREATE_RELEASE", 0x5649534554525831ull},
    {"VISE::_GET_VEHICLE_PART_PARAM_F32", 0x5649534556504746ull},
    {"VISE::_SET_VEHICLE_PART_PARAM_F32", 0x5649534556505346ull},
    {"VISE::_GET_VEHICLE_PART_PARAM_I32", 0x5649534556504749ull},
    {"VISE::_SET_VEHICLE_PART_PARAM_I32", 0x5649534556505349ull},
    {"VISE::_GET_VEHICLE_PART_PARAM_BOOL", 0x5649534556504742ull},
    {"VISE::_SET_VEHICLE_PART_PARAM_BOOL", 0x5649534556505342ull},
    {"VISE::_RESET_VEHICLE_PART_PARAM", 0x5649534556505254ull},
    {"VISE::_GET_VEHICLE_PART_COUNT", 0x5649534556505043ull},
    {"VISE::_GET_VEHICLE_PART_ID_AT", 0x5649534556505049ull},
    {"VISE::_GET_VEHICLE_PARAM_COUNT", 0x5649534556504D43ull},
    {"VISE::_GET_VEHICLE_PARAM_AT", 0x5649534556504D49ull},
    {"VISE::_PED_BONE_SET_ROTATION", 0x5649534550425352ull},
    {"VISE::_PED_BONE_SET_OFFSET", 0x564953455042534Full},
    {"VISE::_PED_BONE_SET_SCALE", 0x5649534550425353ull},
    {"VISE::_PED_BONE_CLEAR", 0x564953455042434Cull},
    {"VISE::_PED_BONE_CLEAR_ALL", 0x5649534550424341ull},
    {"VISE::_PED_BONE_OVERRIDE_COUNT", 0x5649534550424F43ull},
    {"VISE::_PED_BONE_COUNT", 0x5649534550424354ull},
    {"VISE::_WEAPON_INFO_COUNT", 0x5649534557494354ull},
    {"VISE::_WEAPON_INFO_HASH_AT", 0x5649534557494841ull},
    {"VISE::_WEAPON_INFO_GET_U32", 0x5649534557494755ull},
    {"VISE::_WEAPON_INFO_SET_U32", 0x5649534557495355ull},
    {"VISE::_WEAPON_INFO_RESET", 0x5649534557495253ull},
    {"VISE::_WEAPON_INFO_RESET_ALL", 0x5649534557495241ull},
    {"VISE::_GET_VEHICLE_HANDLING_F32", 0x5649534556484746ull},
    {"VISE::_GET_VEHICLE_CURRENT_GEAR", 0x5649534556434752ull},
    {"VISE::_SET_VEHICLE_HANDLING_F32", 0x5649534556485346ull},
    {"VISE::_RESET_VEHICLE_HANDLING_FIELD", 0x5649534556485246ull},
    {"VISE::_RESET_VEHICLE_HANDLING", 0x5649534556485241ull},
    {"VISE::_GET_VEHICLE_HANDLING_FIELD_COUNT", 0x5649534556484643ull},
    {"VISE::_GET_VEHICLE_HANDLING_FIELD_AT", 0x5649534556484641ull},
    {"VISE::_GET_VEHICLE_HANDLING_FIELD_NAME_AT", 0x564953455648464Eull},
    {"VISE::_GET_VEHICLE_MOD_KIT_HASH", 0x56495345564D4B48ull},
    {"VISE::_GET_VEHICLE_MOD_KIT_GROUP_COUNT", 0x56495345564D4743ull},
    {"VISE::_GET_VEHICLE_MOD_KIT_ITEM_COUNT", 0x56495345564D4943ull},
    {"VISE::_GET_VEHICLE_MOD_KIT_ITEM_HASH", 0x56495345564D4948ull},
    {"VISE::_SET_VEHICLE_PLATE_TEXT", 0x5649534556504C53ull},
    {"VISE::_GET_VEHICLE_PLATE_TEXT", 0x5649534556504C47ull},
    {"VISE::_GET_PAINT_COUNT", 0x5649534556504E43ull},
    {"VISE::_GET_PAINT_INFO_AT", 0x5649534556504E41ull},
    {"VISE::_GET_PAINT_RGB", 0x5649534556504E52ull},
    {"VISE::_GET_VEHICLE_PRESET_COUNT", 0x5649534556505243ull},
    {"VISE::_GET_VEHICLE_PRESET_AT", 0x5649534556505241ull},
    {"VISE::_GET_VEHICLE_LIGHT_GROUP_COUNT", 0x56495345564C4743ull},
    {"VISE::_GET_VEHICLE_LIGHT_GROUP_AT", 0x56495345564C4741ull},
    {"VISE::_POOL_GET_CAPACITY", 0x56495345504C4350ull},
    {"VISE::_POOL_GET_COUNT", 0x56495345504C4354ull},
    {"VISE::_POOL_SNAPSHOT", 0x56495345504C534Eull},
    {"VISE::_POOL_SNAPSHOT_AT", 0x56495345504C5341ull},
    {"VISE::_POOL_FIND_NEAREST", 0x56495345504C464Eull},
    {"VISE::_POOL_COUNT_IN_RADIUS", 0x56495345504C4352ull},
    {"VISE::_WEATHER_TYPE_COUNT", 0x5649534557544354ull},
    {"VISE::_WEATHER_TYPE_AT", 0x5649534557544154ull},
    {"VISE::_WEATHER_GET_SNOW_OVERRIDE", 0x5649534557534E47ull},
    {"VISE::_WEATHER_SET_SNOW_OVERRIDE", 0x5649534557534E53ull},
    {"VISE::_WEATHER_CLEAR_SNOW_OVERRIDE", 0x5649534557534E43ull},
    {"VISE::_WEATHER_GET_WETNESS", 0x5649534557575447ull},
    {"VISE::_WEATHER_SET_WETNESS_OVERRIDE", 0x5649534557575453ull},
    {"VISE::_WEATHER_CLEAR_WETNESS_OVERRIDE", 0x5649534557575443ull},
    {"VISE::_WIND_SET_DIRECTION_OVERRIDE", 0x56495345574E4453ull},
    {"VISE::_WIND_CLEAR_DIRECTION_OVERRIDE", 0x56495345574E4443ull},
    {"VISE::_CLOCK_GET_MS_PER_MINUTE", 0x56495345434C4D47ull},
    {"VISE::_CLOCK_SET_MS_PER_MINUTE", 0x56495345434C4D53ull},
    {"VISE::_LAW_GET_PED_STATE", 0x564953454C415753ull},
    {"VISE::_LAW_GET_PED_FLAGS", 0x564953454C415746ull},
    {"VISE::_LAW_SET_PED_FLAG", 0x564953454C415742ull},
    {"VISE::_LAW_GET_MAX_WANTED", 0x564953454C41574Dull},
    {"VISE::_LAW_GET_THREAT_STATE", 0x564953454C415754ull},
    {"VISE::_LAW_GET_PED_INCIDENT_ID", 0x564953454C415749ull},
    {"VISE::_DOOR_GET_COUNT", 0x5649534544524354ull},
    {"VISE::_DOOR_SNAPSHOT", 0x564953454452534Eull},
    {"VISE::_DOOR_SNAPSHOT_AT", 0x5649534544525341ull},
    {"VISE::_DOOR_GET_INFO", 0x564953454452494Eull},
    {"VISE::_DOOR_GET_POS", 0x5649534544525053ull},
    {"VISE::_DOOR_FIND_NEAREST", 0x564953454452464Eull},
    {"VISE::_GIVE_ITEM_TO_PED", 0x5649534547495631ull},
    {"VISE::_SHOW_OBJECTIVE", 0x564953454F424A31ull},
    {"VISE::_CLEAR_OBJECTIVE", 0x564953454F424A30ull},
    {"VISE::_START_GPS_ROUTE", 0x5649534547505331ull},
    {"VISE::_START_GPS_ROUTE_TO_BLIP", 0x5649534547505332ull},
    {"VISE::_SET_ENTITY_CAN_BREAK", 0x5649534546524731ull},
    {"VISE::_ADD_CASH", 0x5649534543415331ull},
    {"VISE::_GET_BANK_BALANCE", 0x5649534542414E4Bull},
    {"VISE::_LX_BANK", 0x4C5842414E4B3031ull},
    {"VISE::_BANK_CREDIT", 0x56495345424B4352ull},
    {"VISE::_BANK_ROOM", 0x56495345424B524Dull},
    {"VISE::_BANK_DEBIT", 0x56495345424B4442ull},
    {"VISE::_ITEM_COST_SET", 0x5649534549435354ull},
    {"VISE::_ITEM_COST_CLEAR", 0x564953454943434Cull},
    {"VISE::_SET_TIMECYCLE_VAR_OVERRIDE", 0x5649534554435631ull},
    {"VISE::_CLEAR_TIMECYCLE_VAR_OVERRIDE", 0x5649534554435630ull},
    {"VISE::_GET_TIMECYCLE_VAR", 0x5649534554435647ull},
    {"VISE::_FLOW_RUN", 0x5649534553544F01ull},
    {"VISE::_IS_MISSION_ACTIVE", 0x5649534553544F02ull},
    {"VISE::_FLOW_STATUS", 0x5649534553544F03ull},
    {"VISE::_STORY_SAVE_WRITE_COUNT", 0x5649534553544F04ull},
    {"VISE::_FLOW_IS_RUNNING", 0x5649534553544F05ull},
    {"VISE::_FLOW_ACTIVE_COUNT", 0x5649534553544F06ull},
    {"VISE::_FLOW_ACTIVE_NODE", 0x5649534553544F07ull},
    {"VISE::_FLOW_REFRESH", 0x5649534553544F08ull},
    {"VISE::_FLOW_PASS_NODE", 0x5649534553544F09ull},
    {"VISE::_FLOW_CONTROLLER_INFO", 0x5649534553544F0Aull},
    {"VISE::_FLOW_FINISHED_COUNT", 0x5649534553544F0Bull},
    {"VISE::_FLOW_FINISHED_NODE", 0x5649534553544F0Cull},
    {"VISE::_FLOW_POST_NODE", 0x5649534553544F0Dull},
    {"VISE::_SHOW_SUBTITLE", 0x5649534553554231ull},
    {"VISE::_CLEAR_SUBTITLE", 0x5649534553554230ull},
    {"VISE::_VEHICLE_KIT_ADD", 0x56495345564B4144ull},
    {"VISE::_WARDROBE_ITEM_COUNT", 0x5649534557524443ull},
    {"VISE::_WARDROBE_GET_ITEM", 0x5649534557524447ull},
    {"VISE::_WARDROBE_HAS_ITEM", 0x5649534557524448ull},
    {"VISE::_WARDROBE_ADD_ITEM", 0x5649534557524441ull},
    {"VISE::_ITEM_INFO_FIND", 0x564953454954464Eull},
    {"VISE::_ITEM_INFO_COUNT", 0x5649534549544354ull},
    {"VISE::_ITEM_INFO_HASH_AT", 0x5649534549544841ull},
    {"VISE::_GAME_IMAGE_BASE", 0x5649534547424153ull},
    {"VISE::_ITEM_INFO_ADD", 0x5649534549494144ull},
    {"VISE::_WARDROBE_GRANT", 0x5649534557475254ull},
    {"VISE::_WARDROBE_GRANT_V", 0x5649534557475256ull},
    {"VISE::_ITEM_INFO_PRELOAD", 0x5649534549505245ull},
    {"VISE::_WARDROBE_SLOT_OF", 0x5649534557534C54ull},
    {"VISE::_ITEM_SET_ADD_LIKE", 0x564953455341444Cull},
    {"VISE::_ITEM_SET_ADD_SECTION", 0x5649534553414453ull},
    {"VISE::_TEXT_SET", 0x5649534554585354ull},
    {"VISE::_ITEM_SET_NAME", 0x56495345494E414Dull},
    {"VISE::_STORE_ITEM_ADD", 0x5649534553544941ull},
    {"VISE::_ITEM_SET_ADD_TO_NODE", 0x564953455341544Eull},
    {"VISE::_STORE_ITEM_INFO", 0x5649534553544946ull},
    {"VISE::_STORE_OPEN_SECTION", 0x564953454F50534Eull},
    {"VISE::_STORE_KIT_LOADED", 0x56495345534B4954ull},
    {"VISE::_STORE_RACKS_WATCH", 0x56495345524B5754ull},
    {"VISE::_STORE_COUNTER_OPEN", 0x56495345434E5452ull},
    {"VISE::_PHONE_NOTIFY", 0x5649534550484E31ull},
    {"VISE::_SMS_SEND", 0x56495345534D5331ull},
    {"VISE::_SMS_SET_REPLIES", 0x56495345534D5332ull},
    {"VISE::_SMS_POLL_REPLY", 0x56495345534D5333ull},
    {"VISE::_SMS_CLEAR_THREAD", 0x56495345534D5330ull},
    {"VISE::_PHONE_INCOMING_CALL", 0x5649534550484331ull},
    {"VISE::_PHONE_CALL_STATE", 0x5649534550484332ull},
    {"VISE::_PHONE_END_CALL", 0x5649534550484330ull},
    {"VISE::_PHONE_PLAY_SOUND", 0x5649534550485331ull},
    {"VISE::_SOCIAL_REGISTER_PROFILE", 0x56495345534F4331ull},
    {"VISE::_SOCIAL_ADD_POST", 0x56495345534F4332ull},
    {"VISE::_SOCIAL_ADD_COMMENT", 0x56495345534F4333ull},
    {"VISE::_SOCIAL_SET_LIKE", 0x56495345534F4334ull},
    {"VISE::_SOCIAL_POLL_EVENT", 0x56495345534F4335ull},
    {"VISE::_SOCIAL_CLEAR", 0x56495345534F4336ull},
    {"VISE::_SOCIAL_SNAPSHOT", 0x56495345534F4337ull},
    {"VISE::_SOCIAL_REMOVE", 0x56495345534F4338ull},
    {"VISE::_SOCIAL_SET_IMAGE", 0x56495345534F4339ull},
    {"VISE::_SOCIAL_SET_INTERACT", 0x56495345534F4341ull},
    {"VISE::_ITEM_OWN_KIT", 0x56495345494B4954ull},
    {"VISE::_STORE_ITEM_SHOW", 0x5649534553545348ull},
    {"VISE::_GAME_MEMORY", 0x564953454D454D47ull},
    {"VISE::_SET_VEHICLE_BOOT_STORAGE", 0x56495345424F4F54ull},
    {"VISE::_SET_VEHICLE_STOCK_ENGINE_MUTED", 0x56495345454D5554ull},
    {"VISE::_SET_VEHICLE_ENGINE_SOUND_ALIAS", 0x5649534545414C53ull},
};
uint64_t parse_json_u64(const mod_package::detail::JsonValue* val, uint64_t fallback = 0u)
{
    if (!val || val->type != mod_package::detail::JsonValue::Type::number)
        return fallback;
    uint64_t out = 0u;
    const auto* begin = val->text.data();
    const auto* end = begin + val->text.size();
    const auto res = std::from_chars(begin, end, out, 10);
    if (res.ec != std::errc{} || res.ptr != end)
        return fallback;
    return out;
}

size_t parse_json_size(const mod_package::detail::JsonValue* val, size_t fallback = 0u)
{
    return static_cast<size_t>(parse_json_u64(val, static_cast<uint64_t>(fallback)));
}

bool parse_json_bool(const mod_package::detail::JsonValue* val, bool fallback = false)
{
    if (!val || val->type != mod_package::detail::JsonValue::Type::boolean)
        return fallback;
    return val->boolean;
}

std::string parse_json_str(const mod_package::detail::JsonValue* val, std::string_view fallback = {})
{
    if (!val || val->type != mod_package::detail::JsonValue::Type::string)
        return std::string(fallback);
    return val->text;
}

std::vector<std::string> split_ws_simple(std::string_view text)
{
    std::vector<std::string> out;
    size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && (text[i] == ' ' || text[i] == '\t'))
            ++i;
        if (i >= text.size())
            break;
        const size_t start = i;
        while (i < text.size() && text[i] != ' ' && text[i] != '\t')
            ++i;
        out.emplace_back(text.substr(start, i - start));
    }
    return out;
}

} // namespace

bool is_valid_vfs_preset_id(std::string_view id) noexcept
{
    if (id.empty() || id.size() > 64u)
        return false;
    const unsigned char first = static_cast<unsigned char>(id.front());
    if (!((first >= 'a' && first <= 'z') || (first >= '0' && first <= '9')))
        return false;
    for (const char ch : id) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
            return false;
    }
    return true;
}

std::string build_vfs_query_json(std::string_view view, bool reply_console, std::string_view request_id)
{
    const std::string_view eff_view = view.empty() ? "status"sv : view;
    std::string out = "{\"view\":\"" + json_escape(eff_view) +
                      "\",\"reply_console\":" + (reply_console ? "true" : "false");
    if (!request_id.empty())
        out += ",\"request_id\":\"" + json_escape(request_id) + "\"";
    out += "}";
    return out;
}

std::string build_vfs_rescan_json(bool reply_console, std::string_view request_id)
{
    std::string out = std::string("{\"reply_console\":") + (reply_console ? "true" : "false");
    if (!request_id.empty())
        out += ",\"request_id\":\"" + json_escape(request_id) + "\"";
    out += "}";
    return out;
}

std::string build_vfs_preset_set_json(std::string_view id, bool enabled, bool rescan,
                                      bool reply_console, std::string_view request_id)
{
    std::string out = "{\"id\":\"" + json_escape(id) +
                      "\",\"enabled\":" + (enabled ? "true" : "false") +
                      ",\"rescan\":" + (rescan ? "true" : "false") +
                      ",\"reply_console\":" + (reply_console ? "true" : "false");
    if (!request_id.empty())
        out += ",\"request_id\":\"" + json_escape(request_id) + "\"";
    out += "}";
    return out;
}

std::optional<VfsQueryPayload> parse_vfs_query_json(std::string_view json)
{
    VfsQueryPayload out{};
    const auto trimmed = trim(json);
    if (trimmed.empty())
        return out;
    mod_package::detail::JsonValue root;
    mod_package::detail::JsonReader reader(trimmed);
    if (!reader.parse(root) || root.type != mod_package::detail::JsonValue::Type::object)
        return std::nullopt;
    using Type = mod_package::detail::JsonValue::Type;
    if (const auto* view = mod_package::detail::member(root, "view")) {
        if (view->type != Type::string || view->text.empty())
            return std::nullopt;
        out.view = view->text;
    }
    if (const auto* rc = mod_package::detail::member(root, "reply_console")) {
        if (rc->type != Type::boolean)
            return std::nullopt;
        out.reply_console = rc->boolean;
    } else if (const auto* src = mod_package::detail::member(root, "source");
               src && src->type == Type::string && src->text == "console") {
        out.reply_console = true;
    }
    if (const auto* req = mod_package::detail::member(root, "request_id")) {
        if (req->type != Type::string && req->type != Type::number)
            return std::nullopt;
        out.request_id = req->text;
    }
    return out;
}

std::optional<VfsPresetSetPayload> parse_vfs_preset_set_json(std::string_view json)
{
    mod_package::detail::JsonValue root;
    mod_package::detail::JsonReader reader(json);
    if (!reader.parse(root) || root.type != mod_package::detail::JsonValue::Type::object)
        return std::nullopt;
    using Type = mod_package::detail::JsonValue::Type;
    const auto* id = mod_package::detail::member(root, "id");
    const auto* enabled = mod_package::detail::member(root, "enabled");
    if (!id || id->type != Type::string || !is_valid_vfs_preset_id(id->text))
        return std::nullopt;
    if (!enabled || enabled->type != Type::boolean)
        return std::nullopt;

    VfsPresetSetPayload out{};
    out.id = id->text;
    out.enabled = enabled->boolean;
    if (const auto* rescan = mod_package::detail::member(root, "rescan")) {
        if (rescan->type != Type::boolean)
            return std::nullopt;
        out.rescan = rescan->boolean;
    }
    if (const auto* rc = mod_package::detail::member(root, "reply_console")) {
        if (rc->type != Type::boolean)
            return std::nullopt;
        out.reply_console = rc->boolean;
    } else if (const auto* src = mod_package::detail::member(root, "source");
               src && src->type == Type::string && src->text == "console") {
        out.reply_console = true;
    }
    if (const auto* req = mod_package::detail::member(root, "request_id")) {
        if (req->type != Type::string && req->type != Type::number)
            return std::nullopt;
        out.request_id = req->text;
    }
    return out;
}

std::optional<VfsStateSnapshot> parse_vfs_state_json(std::string_view json)
{
    mod_package::detail::JsonValue root;
    mod_package::detail::JsonReader reader(json);
    if (!reader.parse(root) || root.type != mod_package::detail::JsonValue::Type::object)
        return std::nullopt;

    using Type = mod_package::detail::JsonValue::Type;
    const auto* schema = mod_package::detail::member(root, "schema");
    if (!schema || schema->type != Type::string || schema->text != "vise.vfs.state.v1")
        return std::nullopt;

    VfsStateSnapshot out{};
    out.schema = schema->text;
    out.ok = parse_json_bool(mod_package::detail::member(root, "ok"), false);
    out.reason = parse_json_str(mod_package::detail::member(root, "reason"), "query");
    if (const auto* req = mod_package::detail::member(root, "request_id");
        req && (req->type == Type::string || req->type == Type::number)) {
        out.request_id = req->text;
    }
    out.error = parse_json_str(mod_package::detail::member(root, "error"));
    out.generation = parse_json_u64(mod_package::detail::member(root, "generation"), 0u);
    out.rescan_pending = parse_json_bool(mod_package::detail::member(root, "rescan_pending"), false);

    if (const auto* l1 = mod_package::detail::member(root, "layer1"); l1 && l1->type == Type::object) {
        out.l1_hook = parse_json_str(mod_package::detail::member(*l1, "hook"), "deferred");
        out.l1_enabled = parse_json_bool(mod_package::detail::member(*l1, "enabled"), false);
        out.l1_files = parse_json_size(mod_package::detail::member(*l1, "files"), 0u);
        out.l1_mounts_count = parse_json_size(mod_package::detail::member(*l1, "mounts_count"), 0u);
        out.l1_lookups = parse_json_u64(mod_package::detail::member(*l1, "lookups"), 0u);
        out.l1_hits = parse_json_u64(mod_package::detail::member(*l1, "hits"), 0u);
        out.l1_rewrites = parse_json_u64(mod_package::detail::member(*l1, "rewrites"), 0u);
        out.l1_case_collisions = parse_json_size(mod_package::detail::member(*l1, "case_collisions"), 0u);
        if (const auto* mounts = mod_package::detail::member(*l1, "mounts");
            mounts && mounts->type == Type::array) {
            for (const auto& item : mounts->array) {
                if (item.type == Type::string)
                    out.l1_mounts.push_back(item.text);
            }
        }
    }

    if (const auto* l2 = mod_package::detail::member(root, "layer2"); l2 && l2->type == Type::object) {
        out.l2_hook = parse_json_str(mod_package::detail::member(*l2, "hook"), "deferred");
        out.l2_enabled = parse_json_bool(mod_package::detail::member(*l2, "enabled"), false);
        out.l2_files = parse_json_size(mod_package::detail::member(*l2, "files"), 0u);
        out.l2_bound = parse_json_size(mod_package::detail::member(*l2, "bound"), 0u);
        out.l2_pending = parse_json_size(mod_package::detail::member(*l2, "pending"), 0u);
        out.l2_failed = parse_json_size(mod_package::detail::member(*l2, "failed"), 0u);
        out.l2_mount_intercepts = parse_json_u64(mod_package::detail::member(*l2, "mount_intercepts"), 0u);
        out.l2_addons = parse_json_u64(mod_package::detail::member(*l2, "addons"), 0u);
        out.l2_late_replacements = parse_json_u64(mod_package::detail::member(*l2, "late_replacements"), 0u);
        out.l2_stem_collisions = parse_json_size(mod_package::detail::member(*l2, "stem_collisions"), 0u);
    }

    if (const auto* patches = mod_package::detail::member(root, "patches");
        patches && patches->type == Type::object) {
        out.patches_enabled = parse_json_bool(mod_package::detail::member(*patches, "enabled"), false);
        out.patches_generation = parse_json_u64(mod_package::detail::member(*patches, "generation"), 0u);
        out.patches_seen = parse_json_size(mod_package::detail::member(*patches, "files_seen"), 0u);
        out.patches_ok = parse_json_size(mod_package::detail::member(*patches, "files_ok"), 0u);
        out.patch_targets = parse_json_size(mod_package::detail::member(*patches, "targets"), 0u);
        out.patch_warnings = parse_json_size(mod_package::detail::member(*patches, "warnings"), 0u);
        out.patch_errors = parse_json_size(mod_package::detail::member(*patches, "errors"), 0u);
        out.patch_skipped = parse_json_size(mod_package::detail::member(*patches, "skipped"), 0u);
        out.patch_applied_targets = parse_json_size(mod_package::detail::member(*patches, "applied_targets"), 0u);
        out.patch_binary_skips = parse_json_size(mod_package::detail::member(*patches, "binary_skips"), 0u);
        out.patch_runtime_failures = parse_json_size(mod_package::detail::member(*patches, "runtime_failures"), 0u);
        out.patch_conflict_count = parse_json_size(mod_package::detail::member(*patches, "conflict_count"), 0u);
        if (const auto* conflicts = mod_package::detail::member(*patches, "conflicts");
            conflicts && conflicts->type == Type::array) {
            for (const auto& entry : conflicts->array) {
                if (entry.type != Type::object)
                    continue;
                VfsConflictSummary c{};
                c.target = parse_json_str(mod_package::detail::member(entry, "target"));
                c.mod_a = parse_json_str(mod_package::detail::member(entry, "mod_a"));
                c.mod_b = parse_json_str(mod_package::detail::member(entry, "mod_b"));
                c.field = parse_json_str(mod_package::detail::member(entry, "field"));
                c.path = parse_json_str(mod_package::detail::member(entry, "path"));
                c.detail = parse_json_str(mod_package::detail::member(entry, "detail"));
                out.conflicts.push_back(std::move(c));
            }
            if (out.patch_conflict_count == 0u && !out.conflicts.empty())
                out.patch_conflict_count = out.conflicts.size();
        }
        if (const auto* msgs = mod_package::detail::member(*patches, "messages");
            msgs && msgs->type == Type::array) {
            for (const auto& m : msgs->array) {
                if (m.type == Type::string)
                    out.patch_messages.push_back(m.text);
            }
        }
    }

    if (const auto* presets = mod_package::detail::member(root, "presets");
        presets && presets->type == Type::array) {
        for (const auto& entry : presets->array) {
            if (entry.type != Type::object)
                continue;
            const std::string pid = parse_json_str(mod_package::detail::member(entry, "id"));
            if (pid.empty())
                continue;
            VfsPresetSummary p{};
            p.id = pid;
            p.title = parse_json_str(mod_package::detail::member(entry, "title"));
            p.description = parse_json_str(mod_package::detail::member(entry, "description"));
            p.group = parse_json_str(mod_package::detail::member(entry, "group"));
            p.enabled = parse_json_bool(mod_package::detail::member(entry, "enabled"), false);
            p.default_enabled = parse_json_bool(mod_package::detail::member(entry, "default_enabled"), true);
            p.mod_relative = parse_json_str(mod_package::detail::member(entry, "mod_relative"));
            p.patch_count = parse_json_size(mod_package::detail::member(entry, "patch_count"), 0u);
            if (const auto* pfiles = mod_package::detail::member(entry, "patches");
                pfiles && pfiles->type == Type::array) {
                for (const auto& pf : pfiles->array) {
                    if (pf.type == Type::string)
                        p.patches.push_back(pf.text);
                }
                if (p.patch_count == 0u)
                    p.patch_count = p.patches.size();
            }
            if (p.enabled)
                ++out.presets_enabled;
            out.presets.push_back(std::move(p));
        }
    }

    out.total_conflicts = out.patch_conflict_count + out.l1_case_collisions + out.l2_stem_collisions;
    if (const auto* counts = mod_package::detail::member(root, "counts");
        counts && counts->type == Type::object) {
        if (const auto* c = mod_package::detail::member(*counts, "conflicts"))
            out.total_conflicts = parse_json_size(c, out.total_conflicts);
        if (const auto* pe = mod_package::detail::member(*counts, "presets_enabled"))
            out.presets_enabled = parse_json_size(pe, out.presets_enabled);
    }
    return out;
}

std::vector<std::string> format_vfs_state_lines(const VfsStateSnapshot& state, std::string_view view)
{
    std::vector<std::string> lines;
    if (!state.ok) {
        lines.push_back("! [vfs] " + (state.error.empty() ? std::string("operation failed") : state.error));
        return lines;
    }
    const auto v = lower(trim(view));
    if (v == "presets") {
        lines.push_back("= [vfs] presets (" + std::to_string(state.presets_enabled) + "/" +
                        std::to_string(state.presets.size()) + " enabled):");
        if (state.presets.empty()) {
            lines.push_back("  (no XML tuning presets discovered)");
            return lines;
        }
        for (const auto& p : state.presets) {
            std::string row = p.enabled ? "  [ON ] " : "  [OFF] ";
            row += p.id;
            if (!p.title.empty())
                row += "  \"" + p.title + "\"";
            if (!p.group.empty())
                row += "  group=" + p.group;
            row += "  (" + std::to_string(p.patch_count) + " patch(es))";
            lines.push_back(std::move(row));
        }
        return lines;
    }

    lines.push_back("= [vfs] L1: " + (state.l1_hook.empty() ? std::string("deferred") : state.l1_hook) +
                    " (" + (state.l1_enabled ? "on" : "off") + ")" +
                    " files=" + std::to_string(state.l1_files) +
                    " mounts=" + std::to_string(state.l1_mounts_count) +
                    " hits=" + std::to_string(state.l1_hits) + "/" + std::to_string(state.l1_lookups) +
                    " | L2: " + (state.l2_hook.empty() ? std::string("deferred") : state.l2_hook) +
                    " (" + (state.l2_enabled ? "on" : "off") + ")" +
                    " files=" + std::to_string(state.l2_files) +
                    " bound=" + std::to_string(state.l2_bound) +
                    " failed=" + std::to_string(state.l2_failed));
    lines.push_back("= [vfs] patches: " + std::string(state.patches_enabled ? "on" : "off") +
                    " files=" + std::to_string(state.patches_ok) + "/" + std::to_string(state.patches_seen) +
                    " targets=" + std::to_string(state.patch_targets) +
                    " applied=" + std::to_string(state.patch_applied_targets) +
                    " presets=" + std::to_string(state.presets_enabled) + "/" +
                    std::to_string(state.presets.size()) +
                    " conflicts=" + std::to_string(state.patch_conflict_count) +
                    " warn=" + std::to_string(state.patch_warnings) +
                    " err=" + std::to_string(state.patch_errors));
    for (const auto& c : state.conflicts) {
        lines.push_back("  conflict: " + c.mod_a + " vs " + c.mod_b + " on " + c.target +
                        " (" + c.path + " " + c.field + ")");
    }
    return lines;
}

std::string FilterState::describe() const
{
    if (!active())
        return "off";
    std::string out;
    auto add = [&](std::string part) {
        if (!out.empty())
            out += ", ";
        out += std::move(part);
    };
    if (min_level)
        add(std::string("level") + (exact_level ? "==" : ">=") + std::string(level_name(*min_level)));
    if (!tag.empty())
        add(std::string("tag") + (invert_tag ? "!=" : "=") + tag);
    if (logs_only)
        add("logs-only");
    return out;
}

std::string SearchState::describe() const
{
    if (!active())
        return "off";
    std::string out = "\"" + query + "\"";
    if (case_sensitive)
        out += " [case]";
    if (filter_mode)
        out += " [filter]";
    return out;
}

Catalog::Catalog()
{
    seed_vise_builtins();
}

void Catalog::seed_vise_builtins()
{
    for (const auto& builtin : kViseBuiltins) {
        const auto key = upper(builtin.name);
        const auto [it, inserted] = entries_.emplace(key, Native{builtin.hash, {}});
        if (!inserted)
            it->second.hash = builtin.hash;
        const auto suffix = key.substr(key.rfind(':') + 1);
        auto& alias = aliases_[suffix];
        if (std::find(alias.begin(), alias.end(), key) == alias.end())
            alias.push_back(key);
    }
}

bool Catalog::load(const fs::path& profile)
{
    const auto dir = profile.parent_path();
    std::vector<fs::path> paths{dir / ("natives." + profile.filename().string()), profile};
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        const auto& file = entry.path();
        if (file.extension() == ".json" && file.filename() != "natives.example.json")
            paths.push_back(file);
    }
    std::sort(paths.begin() + 2, paths.end());
    for (const auto& path : paths) {
        if (fs::file_size(path, ec) > 16u * 1024u * 1024u || ec)
            continue;
        std::ifstream in(path, std::ios::binary);
        const std::string json(std::istreambuf_iterator<char>{in}, {});
        auto map = core::parse_native_map_json(json);
        if (!map)
            continue;
        auto signatures = hints(json);
        Catalog next;
        std::size_t loaded = 0;
        for (const auto& entry : map.entries) {
            if (!entry.hash || entry.name.empty())
                continue;
            const auto name = upper(entry.name);
            auto it = signatures.find(name);
            const std::string hint = it == signatures.end() ? "" : it->second;
            const auto [placed, inserted] = next.entries_.emplace(name, Native{entry.hash, hint});
            if (inserted)
                next.aliases_[name.substr(name.rfind(':') + 1)].push_back(name);
            else if (placed->second.hint.empty() && !hint.empty())
                placed->second.hint = hint;
            ++loaded;
        }
        if (loaded != 0) {
            *this = std::move(next);
            return true;
        }
    }
    return false;
}

bool Catalog::contains(std::string_view qualified) const
{
    return entries_.contains(upper(qualified));
}

Native Catalog::resolve(std::string_view name) const
{
    const auto key = upper(name);
    if (key.starts_with("0X") && key.size() == 18)
        return {integer(key), {}};
    if (auto it = entries_.find(key); it != entries_.end())
        return it->second;
    if (auto it = aliases_.find(key); it != aliases_.end()) {
        if (it->second.size() == 1)
            return entries_.at(it->second.front());
        std::string message = "ambiguous:";
        for (const auto& match : it->second)
            message += " " + match;
        throw Error(message);
    }
    throw Error("unknown native: " + key);
}

std::vector<std::string> Catalog::complete(std::string_view prefix) const
{
    const auto key = upper(prefix);
    std::vector<std::string> first, rest;
    for (const auto& entry : entries_) {
        const auto& name = entry.first;
        if (name.starts_with(key) || std::string_view(name).substr(name.rfind(':') + 1).starts_with(key))
            first.push_back(name);
        else if (name.find(key) != name.npos)
            rest.push_back(name);
    }
    first.insert(first.end(), rest.begin(), rest.end());
    return first;
}

void Completion::update(const Catalog& catalog, std::string_view text)
{
    next = 0;
    token_start = 0;
    cycled = false;
    matches.clear();
    if (!text.empty() && text.find(' ') == text.npos)
        matches = catalog.complete(text);
}

void Completion::update(const Engine& engine, std::string_view text)
{
    next = 0;
    token_start = 0;
    cycled = false;
    matches = engine.complete(text, &token_start);
}

void Completion::cycle(std::string& input, int direction)
{
    if (matches.empty())
        return;
    const size_t n = matches.size();
    size_t idx = 0;
    if (direction < 0) {
        if (!cycled)
            idx = n - 1u;
        else
            idx = (next + n - (2u % n)) % n;
    } else {
        idx = next % n;
    }
    const size_t prefix_len = std::min(token_start, input.size());
    input.replace(prefix_len, input.size() - prefix_len, matches[idx]);
    next = (idx + 1u) % n;
    cycled = true;
}

Engine::Engine(Invoke invoke, Reader read, Module module, size_t limit)
    : invoke_(std::move(invoke)), read_(std::move(read)), module_(std::move(module)),
      limit_(std::clamp<size_t>(limit, 1, 4096))
{
}

bool Engine::open_log(const fs::path& file)
{
    log_.open(file, std::ios::app);
    return log_.is_open();
}

void Engine::set_history_limit(size_t limit)
{
    std::lock_guard lock(mutex_);
    history_limit_ = std::clamp<size_t>(limit, 1, 1024);
    while (history_.size() > history_limit_)
        history_.pop_front();
    index_ = std::min(index_, history_.size());
}

size_t Engine::history_limit() const
{
    std::lock_guard lock(mutex_);
    return history_limit_;
}

bool Engine::load_history(const fs::path& file)
{
    std::error_code ec;
    const auto sz = fs::file_size(file, ec);
    if (ec || sz > kMaxHistoryFileBytes)
        return false;
    std::ifstream in(file, std::ios::binary);
    if (!in.is_open())
        return false;
    std::deque<std::string> loaded;
    const size_t cap = history_limit();
    for (std::string raw; std::getline(in, raw);) {
        auto clean = sanitize_history_line(raw);
        if (clean.empty())
            continue;
        if (!loaded.empty() && loaded.back() == clean)
            continue;
        loaded.push_back(std::move(clean));
        if (loaded.size() > cap)
            loaded.pop_front();
    }
    std::lock_guard lock(mutex_);
    history_ = std::move(loaded);
    index_ = history_.size();
    draft_.clear();
    history_dirty_ = false;
    return true;
}

bool Engine::save_history_locked(const fs::path& file) const
{
    if (file.empty())
        return false;
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out.is_open())
        return false;
    for (const auto& entry : history_)
        out << entry << '\n';
    out.flush();
    if (!out.good())
        return false;
    history_dirty_ = false;
    return true;
}

bool Engine::save_history(const fs::path& file) const
{
    std::lock_guard lock(mutex_);
    return save_history_locked(file);
}

bool Engine::bind_history_file(const fs::path& file)
{
    {
        std::lock_guard lock(mutex_);
        history_path_ = file;
    }
    std::error_code ec;
    if (fs::exists(file, ec) && !ec)
        return load_history(file);
    return true;
}

void Engine::flush_history() const
{
    std::lock_guard lock(mutex_);
    if (history_dirty_ && !history_path_.empty())
        (void)save_history_locked(history_path_);
}

void Engine::clear_history()
{
    std::lock_guard lock(mutex_);
    history_.clear();
    index_ = 0;
    draft_.clear();
    history_dirty_ = true;
    if (!history_path_.empty())
        (void)save_history_locked(history_path_);
}

std::vector<std::string> Engine::history_entries() const
{
    std::lock_guard lock(mutex_);
    return {history_.begin(), history_.end()};
}

std::vector<std::string> Engine::search_history(std::string_view query) const
{
    std::lock_guard lock(mutex_);
    std::vector<std::string> out;
    for (const auto& entry : history_) {
        if (contains_substr(entry, query, false))
            out.push_back(entry);
    }
    return out;
}

bool Engine::register_alias(std::string name, std::string expansion, std::string* error)
{
    auto fail = [&](std::string msg) {
        if (error)
            *error = std::move(msg);
        return false;
    };
    const auto trimmed_name = trim(name);
    const auto trimmed_body = trim(expansion);
    if (trimmed_name.empty() || trimmed_name.size() > kMaxAliasNameLen)
        return fail("alias name must be 1..32 characters");
    constexpr auto lead_chars = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_"sv;
    constexpr auto body_chars = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789.-"sv;
    if (lead_chars.find(trimmed_name.front()) == std::string_view::npos ||
        trimmed_name.find_first_not_of(body_chars) != std::string_view::npos) {
        return fail("invalid alias name: " + std::string(trimmed_name));
    }
    const auto key = lower(trimmed_name);
    if (key == "alias" || key == "unalias")
        return fail("cannot shadow built-in command: " + key);
    if (trimmed_body.empty() || trimmed_body.size() > kMaxAliasBodyLen)
        return fail("alias command must be 1..512 characters");
    std::lock_guard lock(mutex_);
    aliases_[key] = std::string(trimmed_body);
    return true;
}

bool Engine::unregister_alias(std::string_view name)
{
    std::lock_guard lock(mutex_);
    return aliases_.erase(lower(trim(name))) > 0;
}

std::map<std::string, std::string> Engine::aliases() const
{
    std::lock_guard lock(mutex_);
    return aliases_;
}

std::vector<std::string> Engine::complete(std::string_view text, size_t* out_token_start) const
{
    if (out_token_start)
        *out_token_start = 0;
    const auto lead = text.find_first_not_of(" \t");
    if (lead == std::string_view::npos) {
        if (out_token_start)
            *out_token_start = text.size();
        return {};
    }

    const auto first_space = text.find_first_of(" \t", lead);
    std::vector<std::string> out;
    std::set<std::string> seen;

    std::map<std::string, std::string> alias_copy;
    std::vector<std::string> var_names;
    std::vector<std::string> tags;
    std::vector<std::string> cached_vfs_presets;
    {
        std::lock_guard lock(mutex_);
        alias_copy = aliases_;
        cached_vfs_presets = vfs_presets_;
        std::set<std::string> tag_set;
        for (const auto& entry : output_) {
            if (!entry.tag.empty())
                tag_set.insert(entry.tag);
        }
        tags.assign(tag_set.begin(), tag_set.end());
    }
    for (const auto& [k, _] : vars_)
        var_names.push_back(k);

    if (first_space == std::string_view::npos) {
        // Completing the first token (command, alias, variable, or native).
        if (out_token_start)
            *out_token_start = lead;
        const auto prefix = text.substr(lead);

        std::vector<std::string> cmd_and_alias;
        for (auto cmd : kBuiltinCommands)
            cmd_and_alias.emplace_back(cmd);
        for (const auto& [name, _] : alias_copy)
            cmd_and_alias.push_back(name);

        // Priority 1: commands & aliases matching prefix.
        std::vector<std::string> prefix_cmds, sub_cmds;
        for (const auto& item : cmd_and_alias) {
            if (starts_with_icase(item, prefix))
                prefix_cmds.push_back(item);
            else if (contains_substr(item, prefix, false))
                sub_cmds.push_back(item);
        }
        auto cmp = [](const std::string& a, const std::string& b) { return lower(a) < lower(b); };
        std::sort(prefix_cmds.begin(), prefix_cmds.end(), cmp);
        std::sort(sub_cmds.begin(), sub_cmds.end(), cmp);
        for (auto& s : prefix_cmds)
            push_unique_icase(out, seen, std::move(s));

        // Priority 2: built-in special vars + user vars matching prefix.
        std::vector<std::string> expr_vars = {"me", "veh", "pos", "$last"};
        expr_vars.insert(expr_vars.end(), var_names.begin(), var_names.end());
        for (const auto& v : expr_vars) {
            if (starts_with_icase(v, prefix))
                push_unique_icase(out, seen, v);
        }

        // Priority 3: native catalog matches.
        for (auto& nat : catalog.complete(prefix))
            push_unique_icase(out, seen, std::move(nat));

        // Priority 4: substring matches on commands & aliases.
        for (auto& s : sub_cmds)
            push_unique_icase(out, seen, std::move(s));
        return out;
    }

    // Completing an argument, subcommand, or flag after the first word.
    const auto last_ws = text.find_last_of(" \t");
    const size_t arg_start = last_ws + 1u;
    if (out_token_start)
        *out_token_start = arg_start;
    const auto arg_prefix = text.substr(arg_start);

    std::string cmd = lower(text.substr(lead, first_space - lead));
    std::string expanded_prefix_str;
    if (auto it = alias_copy.find(cmd); it != alias_copy.end()) {
        const auto exp = trim(it->second);
        const auto expanded_word = leading_word(exp);
        if (!expanded_word.empty()) {
            cmd = lower(expanded_word);
            expanded_prefix_str = std::string(exp);
            const auto after_alias = text.substr(first_space, arg_start - first_space);
            expanded_prefix_str.append(after_alias);
        }
    }

    std::vector<std::string> pool;
    if (cmd == "help") {
        for (auto c : kBuiltinCommands)
            pool.emplace_back(c);
    } else if (cmd == "log") {
        pool = {"on", "off", "status"};
    } else if (cmd == "filter") {
        pool = {"all", "clear", "off", "reset", "trace", "debug", "info", "warn", "error",
                "--exact", "--invert", "--logs", "level:", "tag:"};
        for (const auto& t : tags)
            pool.push_back(t);
    } else if (cmd == "search") {
        pool = {"clear", "off", "--case", "--filter", "--limit"};
    } else if (cmd == "history") {
        pool = {"clear", "search", "--limit"};
    } else if (cmd == "alias" || cmd == "unalias") {
        for (const auto& [name, _] : alias_copy)
            pool.push_back(name);
    } else if (cmd == "packages") {
        pool = {"--all", "--active", "--disabled", "--invalid", "--plugins", "--verbose"};
    } else if (cmd == "plugins") {
        pool = {"--all", "--reloadable", "--verbose"};
    } else if (cmd == "perf") {
        pool = {"--reset", "--hitches", "--all"};
    } else if (cmd == "reload") {
        pool = {"luau", "scripts", "plugins", "all"};
        if (diag_.complete_plugins) {
            for (auto& p : diag_.complete_plugins())
                pool.push_back(std::move(p));
        }
    } else if (cmd == "scripts") {
        pool = {"--all", "--errors", "--verbose"};
    } else if (cmd == "eval" || cmd == "lua") {
        pool = {"--timeout", "return", "print(", "vise.log", "vise.events", "vise.services",
                "vise.state", "vise.game", "vise.ui", "vise.storage", "vise.natives"};
    } else if (cmd == "emit") {
        pool = {"vise.console.print", "vise.console.eval", "vise.console.register_alias",
                "vise.language", "vise.vfs.query", "vise.vfs.rescan",
                "vise.vfs.preset.set", "vise.vfs.state"};
    } else if (cmd == "vfs") {
        const std::string_view before_arg = expanded_prefix_str.empty()
            ? text.substr(lead, arg_start - lead)
            : std::string_view(expanded_prefix_str);
        const auto prev_tokens = split_ws_simple(before_arg);
        if (prev_tokens.size() <= 1u) {
            pool = {"status", "rescan", "presets", "preset"};
        } else if (lower(prev_tokens[1]) == "preset") {
            if (prev_tokens.size() == 2u) {
                pool = cached_vfs_presets;
                if (diag_.complete_vfs_presets) {
                    for (auto& p : diag_.complete_vfs_presets())
                        pool.push_back(std::move(p));
                }
            } else if (prev_tokens.size() == 3u) {
                pool = {"on", "off"};
            }
        }
    } else if (cmd == "find") {
        if (!arg_prefix.empty()) {
            for (auto& nat : catalog.complete(arg_prefix))
                push_unique_icase(out, seen, std::move(nat));
            return out;
        }
    } else if (cmd == "peek") {
        pool = {"module+"};
        pool.insert(pool.end(), var_names.begin(), var_names.end());
    } else {
        pool = {"me", "veh", "pos", "$last", "true", "false",
                "out:int", "out:float", "out:vec3", "vec3(", "joaat(\"", "mm3(\""};
        pool.insert(pool.end(), var_names.begin(), var_names.end());
    }

    rank_candidates(pool, arg_prefix, out, seen);
    return out;
}

void Engine::submit(std::string line)
{
    if (trim(line).empty())
        return;
    std::lock_guard lock(mutex_);
    queue_.push_back(line);
    if (history_.empty() || history_.back() != line) {
        history_.push_back(std::move(line));
        if (history_.size() > history_limit_)
            history_.pop_front();
        history_dirty_ = true;
        if (!history_path_.empty())
            (void)save_history_locked(history_path_);
    }
    index_ = history_.size();
    draft_.clear();
    offset_ = 0;
}

void Engine::drain()
{
    std::deque<std::string> pending;
    {
        std::lock_guard lock(mutex_);
        pending.swap(queue_);
    }
    for (const auto& line : pending) {
        me_.reset();
        print("> " + line);
        try {
            execute(line, 0);
        } catch (const std::exception& e) {
            print(std::string("! ") + e.what());
        }
    }
    if (!pending.empty() && log_.is_open())
        log_.flush();
}

void Engine::print(const std::string& text)
{
    if (log_.is_open())
        log_ << text << '\n';
    append(OutputEntry{text, false, VISE_LOG_INFO, {}});
}

void Engine::print_lines(const std::vector<std::string>& lines)
{
    for (const auto& l : lines)
        print(l);
}

void Engine::post_line(std::string text)
{
    append(OutputEntry{std::move(text), false, VISE_LOG_INFO, {}});
}

void Engine::clear_output()
{
    std::lock_guard lock(mutex_);
    output_.clear();
    offset_ = 0;
}

void Engine::append(OutputEntry entry)
{
    std::lock_guard lock(mutex_);
    const bool matched = matches_entry_locked(entry);
    output_.push_back(std::move(entry));
    if (output_.size() > limit_)
        output_.pop_front();
    const size_t total_filtered = filtered_count_locked();
    if (total_filtered == 0) {
        offset_ = 0;
    } else if (offset_ && matched) {
        offset_ = std::min(offset_ + 1u, total_filtered - 1u);
    } else {
        offset_ = std::min(offset_, total_filtered - 1u);
    }
}

std::string Engine::extract_tag(std::string_view message)
{
    const auto trimmed = trim(message);
    if (trimmed.empty())
        return {};
    if (trimmed.front() == '[') {
        const auto close = trimmed.find(']', 1);
        if (close != std::string_view::npos && close > 1 && close <= 33) {
            const auto candidate = trimmed.substr(1, close - 1);
            if (candidate.find(' ') == std::string_view::npos)
                return lower(candidate);
        }
    }
    const auto colon = trimmed.find(':');
    if (colon != std::string_view::npos && colon > 0 && colon <= 32) {
        const auto candidate = trimmed.substr(0, colon);
        constexpr auto allowed = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-"sv;
        if (candidate.find_first_not_of(allowed) == std::string_view::npos)
            return lower(candidate);
    }
    return {};
}

void Engine::log(vise_log_level_t level, std::string_view message)
{
    if (!show_log_)
        return;
    static constexpr std::string_view labels[] = {"[TRACE] ", "[DEBUG] ", "[INFO] ", "[WARN] ", "[ERROR] "};
    const auto index = static_cast<size_t>(level);
    std::string text(index < std::size(labels) ? labels[index] : "[LOG] "sv);
    text.reserve(text.size() + message.size());
    for (const char c : message)
        text += c == '\t' ? ' ' : (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) ? '?' : c;
    std::string tag = extract_tag(message);
    append(OutputEntry{std::move(text), true, level, std::move(tag)});
}

bool Engine::matches_entry_locked(const OutputEntry& entry) const
{
    if (filter_.active()) {
        if (entry.is_log) {
            if (filter_.min_level) {
                if (filter_.exact_level) {
                    if (entry.level != *filter_.min_level)
                        return false;
                } else {
                    if (static_cast<int>(entry.level) < static_cast<int>(*filter_.min_level))
                        return false;
                }
            }
            if (!filter_.tag.empty()) {
                const bool hit = contains_substr(entry.tag, filter_.tag, false) ||
                                 contains_substr(entry.text, filter_.tag, false);
                if (filter_.invert_tag ? hit : !hit)
                    return false;
            }
        } else {
            if (filter_.logs_only)
                return false;
        }
    }
    if (search_.active() && search_.filter_mode) {
        if (!contains_substr(entry.text, search_.query, search_.case_sensitive))
            return false;
    }
    return true;
}

size_t Engine::filtered_count_locked() const
{
    if (!filter_.active() && !(search_.active() && search_.filter_mode))
        return output_.size();
    size_t count = 0;
    for (const auto& entry : output_) {
        if (matches_entry_locked(entry))
            ++count;
    }
    return count;
}

void Engine::set_filter(FilterState filter)
{
    filter.tag = lower(trim(filter.tag));
    std::lock_guard lock(mutex_);
    filter_ = std::move(filter);
    offset_ = 0;
}

void Engine::clear_filter()
{
    std::lock_guard lock(mutex_);
    filter_ = FilterState{};
    offset_ = 0;
}

FilterState Engine::filter() const
{
    std::lock_guard lock(mutex_);
    return filter_;
}

std::vector<std::string> Engine::known_tags() const
{
    std::lock_guard lock(mutex_);
    std::set<std::string> tags;
    for (const auto& entry : output_) {
        if (!entry.tag.empty())
            tags.insert(entry.tag);
    }
    return {tags.begin(), tags.end()};
}

size_t Engine::total_output_lines() const
{
    std::lock_guard lock(mutex_);
    return output_.size();
}

size_t Engine::filtered_output_lines() const
{
    std::lock_guard lock(mutex_);
    return filtered_count_locked();
}

std::vector<OutputMatch> Engine::find_in_output(std::string_view query, bool case_sensitive) const
{
    std::lock_guard lock(mutex_);
    std::vector<OutputMatch> out;
    if (query.empty())
        return out;
    for (size_t i = 0; i < output_.size(); ++i) {
        if (contains_substr(output_[i].text, query, case_sensitive))
            out.push_back(OutputMatch{i + 1u, output_[i].text});
    }
    return out;
}

void Engine::set_search(SearchState search)
{
    std::lock_guard lock(mutex_);
    search_ = std::move(search);
    offset_ = 0;
}

void Engine::clear_search()
{
    std::lock_guard lock(mutex_);
    search_ = SearchState{};
    offset_ = 0;
}

SearchState Engine::search() const
{
    std::lock_guard lock(mutex_);
    return search_;
}

bool Engine::matches_search(std::string_view line) const
{
    std::lock_guard lock(mutex_);
    if (!search_.active())
        return false;
    return contains_substr(line, search_.query, search_.case_sensitive);
}

void Engine::set_diagnostics(Diagnostics diag)
{
    diag_ = std::move(diag);
}

bool Engine::ingest_vfs_state_json(std::string_view payload_json)
{
    auto parsed = parse_vfs_state_json(payload_json);
    if (!parsed)
        return false;
    std::vector<std::string> ids;
    ids.reserve(parsed->presets.size());
    for (const auto& preset : parsed->presets)
        ids.push_back(preset.id);
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    std::lock_guard lock(mutex_);
    vfs_presets_ = std::move(ids);
    last_vfs_state_ = std::move(*parsed);
    return true;
}

std::vector<std::string> Engine::known_vfs_presets() const
{
    std::vector<std::string> out;
    {
        std::lock_guard lock(mutex_);
        out = vfs_presets_;
    }
    if (diag_.complete_vfs_presets) {
        auto extra = diag_.complete_vfs_presets();
        out.insert(out.end(), std::make_move_iterator(extra.begin()), std::make_move_iterator(extra.end()));
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

std::optional<VfsStateSnapshot> Engine::last_vfs_state() const
{
    std::lock_guard lock(mutex_);
    return last_vfs_state_;
}

std::vector<std::string> Engine::recent_hitch_logs(size_t max_count) const
{
    std::lock_guard lock(mutex_);
    std::vector<std::string> out;
    for (auto it = output_.rbegin(); it != output_.rend() && out.size() < max_count; ++it) {
        if (it->is_log && contains_substr(it->text, "perf hitch:", false))
            out.push_back(it->text);
    }
    std::reverse(out.begin(), out.end());
    return out;
}

std::string Engine::navigate(int direction, const std::string& current)
{
    std::lock_guard lock(mutex_);
    if (index_ == history_.size())
        draft_ = current;
    if (direction < 0 && index_)
        --index_;
    else if (direction > 0 && index_ < history_.size())
        ++index_;
    return index_ == history_.size() ? draft_ : history_[index_];
}

void Engine::scroll(int lines)
{
    std::lock_guard lock(mutex_);
    const size_t count = filtered_count_locked();
    const int maxOffset = std::max(0, static_cast<int>(count) - 1);
    offset_ = static_cast<size_t>(std::clamp(static_cast<int64_t>(offset_) + lines,
                                            int64_t{0}, int64_t{maxOffset}));
}

void Engine::scroll_to_top()
{
    std::lock_guard lock(mutex_);
    const size_t count = filtered_count_locked();
    offset_ = count > 0 ? count - 1u : 0u;
}

void Engine::scroll_to_bottom()
{
    std::lock_guard lock(mutex_);
    offset_ = 0;
}

std::vector<std::string> Engine::visible(size_t rows) const
{
    std::lock_guard lock(mutex_);
    if (!filter_.active() && !(search_.active() && search_.filter_mode)) {
        const size_t count = output_.size();
        const size_t off = std::min(offset_, count > 0 ? count - 1u : 0u);
        const size_t end_idx = count - off;
        const size_t take = std::min(rows, end_idx);
        std::vector<std::string> result_lines;
        result_lines.reserve(take);
        for (size_t i = end_idx - take; i < end_idx; ++i)
            result_lines.push_back(output_[i].text);
        return result_lines;
    }

    std::vector<std::string> matched;
    matched.reserve(output_.size());
    for (const auto& entry : output_) {
        if (matches_entry_locked(entry))
            matched.push_back(entry.text);
    }
    if (matched.empty())
        return {};
    const size_t off = std::min(offset_, matched.size() - 1u);
    const auto end = matched.end() - static_cast<ptrdiff_t>(off);
    return {end - static_cast<ptrdiff_t>(std::min(rows, matched.size() - off)), end};
}

std::string Engine::display(const Value& value)
{
    if (auto p = std::get_if<uint64_t>(&value))
        return result(*p);
    if (auto p = std::get_if<float>(&value))
        return std::to_string(*p);
    if (auto p = std::get_if<std::string>(&value))
        return "\"" + *p + "\"";
    if (auto p = std::get_if<NativeHandle>(&value))
        return hex(p->lo) + " " + hex(p->hi);
    const auto v = std::get<Vec3>(value);
    std::ostringstream s;
    s << "vec3(" << v.x << ", " << v.y << ", " << v.z << ')';
    return s.str();
}

NativeCall Engine::call(const std::string& name, NativeCall args, bool implicit)
{
    const auto native = catalog.resolve(name);
    const auto status = invoke_(native.hash, args);
    if (status != VISE_OK)
        throw Error(name + ": " + vise_status_name(status));
    if (implicit) {
        if (log_.is_open())
            log_ << name << " => " << result(args.return_u64()) << '\n';
        if (!args.ctx.return_count)
            throw Error(name + ": missing result");
    } else {
        last_ = args.return_u64();
        print("= " + result(last_));
    }
    return args;
}

Engine::Value Engine::expression(const std::string& token)
{
    const auto key = upper(token);
    const std::string_view text(token);
    if (key == "$LAST" || key == "$_")
        return last_;
    if (key == "TRUE" || key == "FALSE")
        return uint64_t(key == "TRUE");
    if (key == "ME" || key == "VEH" || key == "POS") {
        auto handle = [](const NativeCall& c) -> Value {
            if (c.ctx.return_count == 1)
                return c.return_u64();
            return c.return_handle();
        };
        if (!me_)
            me_ = handle(call("PLAYER::PLAYER_PED_ID", {}, true));
        if (key == "ME")
            return *me_;
        NativeCall args;
        if (auto h = std::get_if<NativeHandle>(&*me_))
            args.push_handle(*h);
        else
            args.push_u64(std::get<uint64_t>(*me_));
        if (key == "VEH") {
            args.push_bool(false);
            constexpr auto name = "PED::GET_VEHICLE_PED_IS_IN";
            return handle(call(catalog.contains(name) ? name : "PED::GET_VEHICLE_PED_IS_USING",
                               args, true));
        }
        if (args.ctx.arg_count == 2)
            args.push_bool(true); // SDK coords(alive) for the two-cell Scarlett handle.
        auto coords = call("ENTITY::GET_ENTITY_COORDS", args, true);
        if (coords.ctx.return_count == 3)
            return Vec3{coords.return_f32(0), coords.return_f32(1), coords.return_f32(2)};
        if (coords.ctx.return_count < 2)
            throw Error("missing vector result");
        return coords.return_vec3();
    }
    if (auto it = vars_.find(token); it != vars_.end())
        return it->second;
    if (text.starts_with('"'))
        return unquote(text);
    if (text.ends_with(')')) {
        auto body = trim(text.substr(0, text.size() - 1).substr(text.find('(') + 1));
        if (key.starts_with("JOAAT("))
            return uint64_t(game::joaat32(unquote(body)));
        if (key.starts_with("MM3("))
            return game::model_hash64(unquote(body));
        if (key.starts_with("VEC3(")) {
            const auto x = body.find(',');
            const auto y = body.find(',', x + 1);
            if (x == body.npos || y == body.npos)
                throw Error("expected vec3(x, y, z)");
            return Vec3{number<float>(trim(body.substr(0, x))),
                        number<float>(trim(body.substr(x + 1, y - x - 1))),
                        number<float>(trim(body.substr(y + 1)))};
        }
    }
    if (key.starts_with("0X"))
        return integer(text);
    if (text.find_first_of(".eE") != text.npos)
        return number<float>(text);
    if (text.starts_with('-'))
        return static_cast<uint64_t>(number<int64_t>(text));
    return integer(text);
}

void Engine::peek(const std::vector<std::string>& words)
{
    if (words.size() < 2 || words.size() > 3)
        throw Error("peek address|module+rva [bytes]");
    auto addr = std::string_view(words[1]);
    uint64_t base = 0;
    if (auto plus = addr.find('+'); plus != addr.npos) {
        if (!module_ || !(base = module_(words[1].substr(0, plus))))
            throw Error("unknown module");
        addr.remove_prefix(plus + 1);
    }
    const auto rva = integer(addr);
    const auto count = words.size() == 3 ? std::clamp<uint64_t>(integer(words[2]), 1, 256) : 64;
    if (rva > UINT64_MAX - base || count - 1 > UINT64_MAX - (base + rva))
        throw Error("address overflow");
    const auto start = base + rva;
    std::array<uint8_t, 256> data{};
    if (!start || !read_ || !read_(start, std::span(data).first(static_cast<size_t>(count))))
        throw Error("unreadable range");
    for (size_t i = 0; i < count; i += 16) {
        std::string row = hex(start + i) + "  ", ascii;
        for (size_t j = i; j < i + 16; ++j) {
            if (j >= count) {
                row += "   ";
                continue;
            }
            const auto c = data[j];
            row += hex(c, 2).substr(2) + " ";
            ascii += c >= 32 && c < 127 ? static_cast<char>(c) : '.';
        }
        print(row + " |" + ascii + "|");
    }
}

void Engine::execute_filter(const std::vector<std::string>& words)
{
    if (words.size() == 1) {
        const auto cur = filter();
        print("= filter: " + cur.describe() + " (" + std::to_string(filtered_output_lines()) +
              "/" + std::to_string(total_output_lines()) + " lines)");
        return;
    }
    const auto first = upper(words[1]);
    if (words.size() == 2 && (first == "OFF" || first == "CLEAR" || first == "RESET" || first == "ALL")) {
        clear_filter();
        print("= filter: off (" + std::to_string(total_output_lines()) + " lines)");
        return;
    }

    FilterState next{};
    for (size_t i = 1; i < words.size(); ++i) {
        const auto& raw = words[i];
        const auto k = lower(raw);
        if (k == "--exact") {
            next.exact_level = true;
        } else if (k == "--invert" || k == "-v") {
            next.invert_tag = true;
        } else if (k == "--logs") {
            next.logs_only = true;
        } else if (k.starts_with("level:")) {
            const auto parsed = parse_log_level(raw.substr(6));
            if (!parsed)
                throw Error("unknown log level: " + raw.substr(6));
            next.min_level = *parsed;
        } else if (k.starts_with("tag:")) {
            const auto tag = lower(trim(raw.substr(4)));
            if (tag.empty())
                throw Error("filter tag:<name>");
            next.tag = tag;
        } else if (k.starts_with('-')) {
            throw Error("filter [off|trace|debug|info|warn|error|<tag>|--exact|--invert|--logs]");
        } else if (const auto parsed = parse_log_level(raw)) {
            next.min_level = *parsed;
        } else {
            next.tag = raw.starts_with('"') ? lower(unquote(raw)) : k;
        }
    }
    set_filter(next);
    print("= filter: " + next.describe() + " (" + std::to_string(filtered_output_lines()) +
          "/" + std::to_string(total_output_lines()) + " lines)");
}

void Engine::execute_search(std::string_view rest)
{
    if (rest.empty()) {
        const auto cur = search();
        if (!cur.active())
            print("= search: off  (usage: search [--case] [--filter] [--limit N] <query>)");
        else
            print("= search: " + cur.describe());
        return;
    }
    const auto upper_rest = upper(rest);
    if (upper_rest == "OFF" || upper_rest == "CLEAR") {
        clear_search();
        print("= search: off");
        return;
    }

    bool case_sensitive = false;
    bool filter_mode = false;
    size_t max_results = 20;

    std::string_view cursor = rest;
    while (!cursor.empty()) {
        cursor = trim(cursor);
        if (!cursor.starts_with('-'))
            break;
        const auto ws = cursor.find_first_of(" \t");
        const auto flag = lower(ws == std::string_view::npos ? cursor : cursor.substr(0, ws));
        cursor = ws == std::string_view::npos ? ""sv : trim(cursor.substr(ws));
        if (flag == "--case" || flag == "-c") {
            case_sensitive = true;
        } else if (flag == "--filter" || flag == "-f") {
            filter_mode = true;
        } else if (flag == "--limit" || flag == "-n") {
            const auto nws = cursor.find_first_of(" \t");
            const auto num = nws == std::string_view::npos ? cursor : cursor.substr(0, nws);
            max_results = std::clamp<size_t>(static_cast<size_t>(integer(num)), 1, 100);
            cursor = nws == std::string_view::npos ? ""sv : trim(cursor.substr(nws));
        } else {
            throw Error("search [--case] [--filter] [--limit N] <query>");
        }
    }

    if (cursor.empty())
        throw Error("search [--case] [--filter] [--limit N] <query>");
    std::string query = (cursor.size() >= 2 && cursor.front() == '"' && cursor.back() == '"')
                            ? unquote(cursor)
                            : std::string(cursor);
    if (query.empty())
        throw Error("search query cannot be empty");

    if (filter_mode) {
        set_search(SearchState{query, case_sensitive, true});
        print("= search filter: " + search().describe() + " (" +
              std::to_string(filtered_output_lines()) + " visible)");
        return;
    }

    auto hits = find_in_output(query, case_sensitive);
    // Exclude the echo of the current `> search ...` command itself at the tail.
    if (!hits.empty() && hits.back().text.starts_with("> "))
        hits.pop_back();

    set_search(SearchState{query, case_sensitive, false});
    print("= search \"" + query + "\": " + std::to_string(hits.size()) + " match(es)");
    const size_t start = hits.size() > max_results ? hits.size() - max_results : 0u;
    for (size_t i = start; i < hits.size(); ++i)
        print("  [#" + std::to_string(hits[i].index) + "] " + hits[i].text);
    if (start > 0)
        print("  ... (" + std::to_string(start) + " earlier match(es) omitted; use --limit N or --filter)");
}

void Engine::execute_history(const std::vector<std::string>& words, std::string_view rest)
{
    if (words.size() == 1) {
        const auto copy = history_entries();
        if (copy.empty()) {
            print("= history: empty");
            return;
        }
        for (size_t i = 0; i < copy.size(); ++i)
            print("  " + std::to_string(i + 1u) + ": " + copy[i]);
        return;
    }
    const auto sub = upper(words[1]);
    if (sub == "CLEAR") {
        clear_history();
        print("= history cleared");
        return;
    }
    if (sub == "--LIMIT") {
        if (words.size() != 3)
            throw Error("history --limit <1..1024>");
        set_history_limit(static_cast<size_t>(integer(words[2])));
        print("= history limit: " + std::to_string(history_limit()));
        return;
    }
    std::string query;
    if (sub == "SEARCH") {
        const auto after = trim(rest.substr(words[1].size()));
        if (after.empty())
            throw Error("history search <query>");
        query = after.starts_with('"') ? unquote(after) : std::string(after);
    } else {
        query = rest.starts_with('"') ? unquote(rest) : std::string(rest);
    }
    auto hits = search_history(query);
    if (!hits.empty() && starts_with_icase(trim(hits.back()), "history"))
        hits.pop_back();
    print("= history search \"" + query + "\": " + std::to_string(hits.size()) + " match(es)");
    for (const auto& h : hits)
        print("  " + h);
}

void Engine::execute_alias(std::string_view rest)
{
    if (rest.empty()) {
        const auto map = aliases();
        if (map.empty()) {
            print("= aliases: none  (usage: alias <name> = <command>)");
            return;
        }
        print("= aliases (" + std::to_string(map.size()) + "):");
        for (const auto& [name, body] : map)
            print("  " + name + " = " + body);
        return;
    }
    const auto name = leading_word(rest);
    auto tail = trim(rest.substr(name.size()));
    if (!tail.empty() && tail.front() == '=')
        tail = trim(tail.substr(1));
    if (tail.empty()) {
        const auto map = aliases();
        if (auto it = map.find(lower(name)); it != map.end()) {
            print("= " + it->first + " = " + it->second);
            return;
        }
        throw Error("alias <name> = <command>");
    }
    std::string err;
    if (!register_alias(std::string(name), std::string(tail), &err))
        throw Error(err);
    print("= alias " + lower(name) + " = " + std::string(tail));
}

void Engine::execute_eval(std::string_view rest)
{
    uint32_t timeout_ms = 2000u;
    std::string_view cursor = trim(rest);
    if (cursor.starts_with("--timeout") || cursor.starts_with("-t")) {
        const auto ws = cursor.find_first_of(" \t");
        const auto flag = ws == std::string_view::npos ? cursor : cursor.substr(0, ws);
        if (flag == "--timeout" || flag == "-t") {
            cursor = ws == std::string_view::npos ? ""sv : trim(cursor.substr(ws));
            const auto nws = cursor.find_first_of(" \t");
            const auto num = nws == std::string_view::npos ? cursor : cursor.substr(0, nws);
            timeout_ms = static_cast<uint32_t>(std::clamp<uint64_t>(integer(num), 50u, 10000u));
            cursor = nws == std::string_view::npos ? ""sv : trim(cursor.substr(nws));
        }
    }
    if (cursor.empty())
        throw Error("eval [--timeout ms] <luau code>");
    if (!diag_.eval_luau)
        throw Error("Luau eval bridge unavailable");
    print_lines(diag_.eval_luau(cursor, timeout_ms));
}

void Engine::execute_emit(std::string_view rest)
{
    const auto trimmed = trim(rest);
    if (trimmed.empty())
        throw Error("emit <event_name> [json_payload]");
    const auto ws = trimmed.find_first_of(" \t");
    const auto name = ws == std::string_view::npos ? trimmed : trimmed.substr(0, ws);
    const auto payload = ws == std::string_view::npos ? ""sv : trim(trimmed.substr(ws));
    if (!diag_.emit_event)
        throw Error("host event bus unavailable");
    const auto status = diag_.emit_event(name, payload);
    if (status != VISE_OK)
        throw Error("emit " + std::string(name) + ": " + vise_status_name(status));
    print("= emitted " + std::string(name) +
          (payload.empty() ? "" : (" (" + std::to_string(payload.size()) + " bytes)")));
}

void Engine::execute_vfs(const std::vector<std::string>& words)
{
    if (!diag_.emit_event)
        throw Error("host event bus unavailable");

    auto emit_or_throw = [&](std::string_view event_name, const std::string& payload) {
        const auto status = diag_.emit_event(event_name, payload);
        if (status != VISE_OK)
            throw Error("vfs " + std::string(event_name) + ": " + vise_status_name(status));
    };

    const std::string sub = words.size() >= 2u ? lower(words[1]) : std::string("status");
    if (sub == "status") {
        if (words.size() > 2u)
            throw Error("vfs status");
        emit_or_throw("vise.vfs.query", build_vfs_query_json("status", true));
        print("= vfs: queried status (emitted vise.vfs.query)");
        return;
    }
    if (sub == "rescan") {
        if (words.size() > 2u)
            throw Error("vfs rescan");
        emit_or_throw("vise.vfs.rescan", build_vfs_rescan_json(true));
        print("= vfs: requested rescan (emitted vise.vfs.rescan)");
        return;
    }
    if (sub == "presets") {
        if (words.size() > 2u)
            throw Error("vfs presets");
        emit_or_throw("vise.vfs.query", build_vfs_query_json("presets", true));
        print("= vfs: queried presets (emitted vise.vfs.query)");
        return;
    }
    if (sub == "preset") {
        if (words.size() != 4u)
            throw Error("vfs preset <id> on|off");
        const std::string id = lower(words[2]);
        if (!is_valid_vfs_preset_id(id))
            throw Error("invalid preset id: " + words[2]);
        const std::string flag = lower(words[3]);
        bool enabled = false;
        if (flag == "on" || flag == "true" || flag == "1")
            enabled = true;
        else if (flag == "off" || flag == "false" || flag == "0")
            enabled = false;
        else
            throw Error("vfs preset <id> on|off");
        emit_or_throw("vise.vfs.preset.set", build_vfs_preset_set_json(id, enabled, true, true));
        print("= vfs: preset " + id + " -> " + (enabled ? "on" : "off") + " (emitted vise.vfs.preset.set)");
        return;
    }
    throw Error("vfs [status|rescan|presets|preset <id> on|off]");
}

void Engine::execute_help(std::string_view topic)
{
    const auto k = upper(trim(topic));
    if (k == "VFS") {
        print("vfs status                   query live Layer 1/2 overrides, XML patches, and conflicts");
        print("vfs rescan                   hot-rescan mods/, mods/stream/, packages, and XML patches");
        print("vfs presets                  list discovered XML tuning presets and active state");
        print("vfs preset <id> on|off       enable or disable an XML tuning preset and rescan");
        return;
    }
    if (k == "FILTER") {
        print("filter [off|clear|reset|all]");
        print("filter [trace|debug|info|warn|error] [<tag>] [--exact] [--invert] [--logs]");
        print("  e.g. filter error   |   filter warn luau   |   filter --invert dx12");
        return;
    }
    if (k == "SEARCH") {
        print("search [--case|-c] [--filter|-f] [--limit N] <query>   |   search off");
        return;
    }
    if (k == "ALIAS" || k == "UNALIAS") {
        print("alias [<name> = <command>]   list or define command aliases");
        print("unalias <name>               remove an alias");
        return;
    }
    if (k == "EVAL" || k == "LUA") {
        print("eval [--timeout ms] <luau code>   evaluate Luau via vise-luau.asi or event bus");
        return;
    }
    if (k == "PACKAGES" || k == "PLUGINS" || k == "PERF" || k == "RELOAD" || k == "SCRIPTS" || k == "STATUS") {
        print("packages [--all|--active|--disabled|--invalid|--plugins|--verbose]");
        print("plugins  [--all|--reloadable|--verbose]");
        print("perf     [--reset|--hitches|--all]");
        print("reload   [luau|scripts|plugins|all|<plugin>]");
        print("scripts  [--all|--errors|--verbose]");
        print("status   host ABI, build, capabilities, and console state");
        return;
    }
    print("NAME | NS::NAME | 0x<16 hex>  [me veh pos $last number true \"text\" vec3(x,y,z)]");
    print("joaat(\"text\")  mm3(\"text\")  out:int  out:float  out:vec3");
    print("find query   hash text   peek address|module+rva [bytes]   set name = expr   vars   clear");
    print("log [on|off]   show or hide vise.log lines");
    print("filter [info|warn|error|<tag>|off]   search [--filter] <query>   history [clear|search <q>]");
    print("alias [name = cmd]   unalias <name>   emit <event> [json]   status");
    print("packages   plugins   perf   reload [luau|plugins|all|<name>]   scripts   eval|lua <code>");
    print("vfs [status|rescan|presets|preset <id> on|off]");
}

void Engine::execute(const std::string& line, size_t alias_depth)
{
    const auto trimmed = trim(line);
    if (trimmed.empty())
        return;
    const auto first = leading_word(trimmed);
    const auto first_upper = upper(first);

    // Expand registered user aliases (except when invoking alias/unalias directly).
    if (first_upper != "ALIAS" && first_upper != "UNALIAS") {
        std::optional<std::string> expansion;
        {
            std::lock_guard lock(mutex_);
            if (auto it = aliases_.find(lower(first)); it != aliases_.end())
                expansion = it->second;
        }
        if (expansion) {
            if (alias_depth >= kMaxAliasDepth)
                throw Error("alias expansion depth exceeded");
            const auto tail = trim(trimmed.substr(first.size()));
            std::string expanded = *expansion;
            if (!tail.empty()) {
                expanded.push_back(' ');
                expanded.append(tail);
            }
            execute(expanded, alias_depth + 1u);
            return;
        }
    }

    const auto raw_rest = trim(trimmed.substr(first.size()));

    // Raw-argument commands parsed before expression tokenization so Luau code, JSON,
    // search queries, and alias bodies may freely contain nested parens or quotes.
    if (first_upper == "EVAL" || first_upper == "LUA") {
        execute_eval(raw_rest);
        return;
    }
    if (first_upper == "ALIAS") {
        execute_alias(raw_rest);
        return;
    }
    if (first_upper == "SEARCH") {
        execute_search(raw_rest);
        return;
    }
    if (first_upper == "EMIT") {
        execute_emit(raw_rest);
        return;
    }

    const auto words = tokens(trimmed);
    if (words.empty())
        return;
    const auto cmd = upper(words[0]);
    const auto rest = trim(trimmed.substr(words[0].size()));

    if (cmd == "HELP") {
        execute_help(rest);
    } else if (cmd == "LOG") {
        const auto mode = upper(rest);
        if (mode == "ON" || mode == "OFF")
            show_log(mode == "ON");
        else if (!mode.empty() && mode != "STATUS")
            throw Error("log [on|off]");
        print(std::string("= vise.log lines ") + (showing_log() ? "shown" : "hidden"));
    } else if (cmd == "CLEAR") {
        clear_output();
    } else if (cmd == "FILTER") {
        execute_filter(words);
    } else if (cmd == "HISTORY") {
        execute_history(words, rest);
    } else if (cmd == "UNALIAS") {
        if (words.size() != 2)
            throw Error("unalias <name>");
        if (!unregister_alias(words[1]))
            throw Error("unknown alias: " + words[1]);
        print("= removed alias " + lower(words[1]));
    } else if (cmd == "PACKAGES") {
        if (!diag_.packages)
            throw Error("packages inspection unavailable");
        print_lines(diag_.packages(rest));
    } else if (cmd == "PLUGINS") {
        if (!diag_.plugins)
            throw Error("plugins inspection unavailable");
        print_lines(diag_.plugins(rest));
    } else if (cmd == "PERF") {
        if (!diag_.perf)
            throw Error("perf diagnostics unavailable");
        print_lines(diag_.perf(rest));
    } else if (cmd == "RELOAD") {
        if (!diag_.reload)
            throw Error("reload unavailable");
        print_lines(diag_.reload(rest));
    } else if (cmd == "SCRIPTS") {
        if (!diag_.scripts)
            throw Error("Luau scripts listing unavailable");
        print_lines(diag_.scripts(rest));
    } else if (cmd == "VFS") {
        execute_vfs(words);
    } else if (cmd == "STATUS") {
        if (diag_.status)
            print_lines(diag_.status());
        print("= console: natives=" + std::to_string(catalog.size()) +
              " output=" + std::to_string(filtered_output_lines()) + "/" +
              std::to_string(total_output_lines()) +
              " history=" + std::to_string(history_entries().size()) + "/" +
              std::to_string(history_limit()) +
              " aliases=" + std::to_string(aliases().size()) +
              " filter=" + filter().describe() +
              " search=" + search().describe());
    } else if (cmd == "FIND") {
        if (rest.empty())
            throw Error("find pattern");
        auto matches = catalog.complete(rest);
        for (const auto& name : matches) {
            const auto native = catalog.resolve(name);
            print(name + " (" + hex(native.hash) + ")" + (native.hint.empty() ? "" : " " + native.hint));
        }
        print(std::to_string(matches.size()) + " matches");
    } else if (cmd == "HASH") {
        const auto text = rest.starts_with('"') ? unquote(rest) : std::string(rest);
        print("joaat=" + hex(game::joaat32(text), 8) + "  mm3_64=" + hex(game::model_hash64(text)));
    } else if (cmd == "PEEK") {
        peek(words);
    } else if (cmd == "SET") {
        constexpr auto letters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_"sv;
        if (words.size() != 4 || words[2] != "=" || letters.find(words[1][0]) == letters.npos ||
            words[1].find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789") != std::string::npos)
            throw Error("set name = expression");
        auto name = upper(words[1]);
        if (name == "ME" || name == "VEH" || name == "POS" || name == "TRUE" || name == "FALSE")
            throw Error("reserved variable");
        vars_[words[1]] = expression(words[3]);
        print(words[1] + " = " + display(vars_.at(words[1])));
    } else if (cmd == "VARS") {
        print("$last = " + result(last_));
        for (const auto& [name, value] : vars_)
            print(name + " = " + display(value));
    } else if (cmd == "ME" || cmd == "VEH" || cmd == "POS" || cmd == "$LAST" || cmd == "$_" ||
               vars_.contains(words[0])) {
        print(display(expression(words[0])));
    } else {
        // Keep all pointed-to storage stable until the synchronous host call returns.
        struct alignas(16) OutputBuf {
            std::array<std::byte, 16> bytes{};
        };
        std::array<OutputBuf, VISE_NATIVE_MAX_ARGS> output_bufs{};
        std::array<std::string, VISE_NATIVE_MAX_ARGS> output_types{};
        size_t used = 0;
        std::deque<std::string> strings;
        NativeCall args;
        auto push = [&](uint64_t slot) {
            if (!args.push_u64(slot))
                throw Error("too many argument slots");
        };
        auto pushFloat = [&](float f) { push(std::bit_cast<uint32_t>(f)); };
        for (size_t i = 1; i < words.size(); ++i) {
            const auto& word = words[i];
            if (word == "out:int" || word == "out:float" || word == "out:vec3") {
                if (used == output_bufs.size())
                    throw Error("too many outputs");
                output_types[used] = word;
                push(reinterpret_cast<uintptr_t>(output_bufs[used].bytes.data()));
                ++used;
                continue;
            }
            auto v = expression(word);
            if (auto n = std::get_if<uint64_t>(&v)) {
                push(*n);
            } else if (auto f = std::get_if<float>(&v)) {
                pushFloat(*f);
            } else if (auto s = std::get_if<std::string>(&v)) {
                strings.push_back(std::move(*s));
                push(reinterpret_cast<uintptr_t>(strings.back().c_str()));
            } else if (auto h = std::get_if<NativeHandle>(&v)) {
                push(h->lo);
                push(h->hi);
            } else {
                const auto vec = std::get<Vec3>(v);
                pushFloat(vec.x);
                pushFloat(vec.y);
                pushFloat(vec.z);
            }
        }
        call(words[0], args, false);
        for (size_t i = 0; i < used; ++i) {
            const auto& out_type = output_types[i];
            const auto prefix = out_type + " = ";
            const auto bits = std::bit_cast<std::array<uint32_t, 4>>(output_bufs[i].bytes);
            if (out_type == "out:int")
                print(prefix + std::to_string(std::bit_cast<int32_t>(bits[0])));
            else if (out_type == "out:float")
                print(prefix + display(std::bit_cast<float>(bits[0])));
            else
                print(prefix + display(Vec3{std::bit_cast<float>(bits[0]), std::bit_cast<float>(bits[1]),
                                            std::bit_cast<float>(bits[2])}));
        }
    }
}

} // namespace vise::console
