#include "plugin_menu_registry.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "[FAIL] plugin_menu_rich_rows_tests.cpp:%d: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) check(static_cast<bool>(expr), #expr, __LINE__)

struct ScopedTempDir {
    std::filesystem::path path;
    explicit ScopedTempDir(const char* prefix) {
        const auto base = std::filesystem::temp_directory_path();
        const auto stamp = static_cast<unsigned long long>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        path = base / (std::string("vise_rich_rows_") + prefix + "_" + std::to_string(stamp));
        std::error_code ec;
        std::filesystem::create_directories(path, ec);
    }
    ~ScopedTempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

std::string read_text_file(const std::filesystem::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    std::ostringstream oss;
    oss << ifs.rdbuf();
    std::string out = oss.str();
    while (!out.empty() && std::isspace(static_cast<unsigned char>(out.back()))) {
        out.pop_back();
    }
    return out;
}

void write_text_file(const std::filesystem::path& p, std::string_view content) {
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
}

void test_parse_all_seven_row_kinds_and_validation() {
    using namespace vise_menu;

    std::vector<PluginMenuRegistry::ParsedJsonMenu> menus;
    const char* json = R"({
        "menus": [
            {
                "id": "mod_cfg",
                "title": "Mod Settings",
                "description": "Rich Luau rows",
                "items": [
                    {"id": "hdr_main", "label": "General", "type": "header"},
                    {"id": "info_ver", "label": "Version", "type": "info", "text": "v1.4.0"},
                    {"id": "info_alt", "label": "Mode", "type": "info", "value": "Fallback Text"},
                    {"id": "enabled", "label": "Enabled", "type": "toggle", "value": true},
                    {"id": "count", "label": "Max NPCs", "type": "int", "min": 1, "max": 50, "step": 5, "value": 999},
                    {"id": "scale", "label": "Damage Mult", "type": "float", "min": 0.25, "max": 4.0, "step": 0.25, "value": -2.0},
                    {"id": "preset", "label": "Difficulty", "type": "list", "options": ["Casual", "Normal", "Hard"], "value": 2},
                    {"id": "preset_idx", "label": "Weather", "type": "list", "options": ["Clear", "Rain"], "index": 9},
                    {"id": "reset", "label": "Reset Defaults", "type": "action"},
                    {"id": "hidden_row", "label": "Hidden", "type": "int", "min": 0, "max": 10, "value": 3, "visible": false},
                    {"id": "bad_int_range", "label": "Bad Int", "type": "int", "min": 20, "max": 10, "step": 1},
                    {"id": "bad_int_step", "label": "Bad Int Step", "type": "int", "min": 0, "max": 10, "step": 0},
                    {"id": "bad_int_huge", "label": "Bad Int Huge", "type": "int", "min": 0, "max": 1e308},
                    {"id": "bad_float_range", "label": "Bad Float", "type": "float", "min": 5.0, "max": 1.0, "step": 0.5},
                    {"id": "bad_float_step", "label": "Bad Float Step", "type": "float", "min": 0.0, "max": 1.0, "step": -0.1},
                    {"id": "bad_list_empty", "label": "Empty List", "type": "list", "options": []},
                    {"id": "bad_list_missing", "label": "No Options", "type": "list"},
                    {"id": "bad_list_num", "label": "Num Options", "type": "list", "options": [1, 2]},
                    {"id": "bad_list_blank", "label": "Blank Option", "type": "list", "options": ["Ok", "   "]},
                    {"id": "bad_type", "label": "Unknown", "type": "color_picker"}
                ]
            }
        ]
    })";

    CHECK(PluginMenuRegistry::parse_custom_menu_json(json, menus));
    CHECK(menus.size() == 1u);
    const auto& items = menus[0].items;
    CHECK(items.size() == 10u);

    CHECK(items[0].kind == ExtItemKind::Header && items[0].label == "General");
    CHECK(items[1].kind == ExtItemKind::Info && items[1].info_text == "v1.4.0");
    CHECK(items[2].kind == ExtItemKind::Info && items[2].info_text == "Fallback Text");
    CHECK(items[3].kind == ExtItemKind::Toggle && items[3].initial_value);
    CHECK(items[4].kind == ExtItemKind::Int && items[4].int_min == 1 && items[4].int_max == 50 &&
          items[4].int_step == 5 && items[4].int_value == 50);
    CHECK(items[5].kind == ExtItemKind::Float && items[5].float_min == 0.25f &&
          items[5].float_max == 4.0f && items[5].float_step == 0.25f && items[5].float_value == 0.25f);
    CHECK(items[6].kind == ExtItemKind::List && items[6].options.size() == 3u &&
          items[6].options[0] == "Casual" && items[6].options[2] == "Hard" &&
          items[6].int_min == 0 && items[6].int_max == 2 && items[6].int_value == 2);
    CHECK(items[7].kind == ExtItemKind::List && items[7].options.size() == 2u &&
          items[7].int_value == 1);
    CHECK(items[8].kind == ExtItemKind::Action && items[8].id == "reset");
    CHECK(items[9].kind == ExtItemKind::Int && !items[9].visible && items[9].int_value == 3);

    // Verify option count cap (> kMaxExtListOptions rejected).
    std::ostringstream big_opts;
    big_opts << R"({"menus":[{"id":"cap","title":"Cap","items":[{"id":"big","label":"Big","type":"list","options":[)";
    for (std::size_t i = 0u; i <= kMaxExtListOptions; ++i) {
        if (i > 0u) big_opts << ",";
        big_opts << "\"Opt" << i << "\"";
    }
    big_opts << R"(]}]}]})";
    CHECK(PluginMenuRegistry::parse_custom_menu_json(big_opts.str(), menus));
    CHECK(menus.size() == 1u && menus[0].items.empty());
}

void test_sync_preserve_clamping_and_command_emission() {
    using namespace vise_menu;

    ScopedTempDir tmp("bridge");
    const auto menu_json = tmp.path / "custom_menu.json";
    const auto cmd_json = tmp.path / "custom_menu_cmd.json";

    PluginMenuRegistry reg;
    reg.set_json_bridge_paths(menu_json, cmd_json);

    write_text_file(menu_json, R"({
        "menus": [
            {
                "id": "mod_cfg",
                "title": "Mod Settings",
                "items": [
                    {"id": "hdr", "label": "Tuning", "type": "header"},
                    {"id": "info", "label": "Status", "type": "info", "text": "Ready"},
                    {"id": "flag", "label": "Enabled", "type": "toggle", "value": false},
                    {"id": "ammo", "label": "Ammo Cap", "type": "int", "min": 0, "max": 100, "step": 10, "value": 20},
                    {"id": "mult", "label": "Speed Mult", "type": "float", "min": 0.5, "max": 5.0, "step": 0.5, "value": 1.0},
                    {"id": "tier", "label": "Tier", "type": "list", "options": ["Bronze", "Silver", "Gold", "Platinum"], "value": 0},
                    {"id": "hidden", "label": "Secret", "type": "int", "min": 0, "max": 5, "value": 1, "visible": false}
                ]
            }
        ]
    })");

    CHECK(reg.sync_json_bridge(true));
    CHECK(reg.item_count() == 7u);
    auto snap = reg.snapshot_items("mod_cfg");
    CHECK(snap.size() == 6u); // hidden row omitted from visible snapshot
    CHECK(snap[0].kind == ExtItemKind::Header);
    CHECK(snap[1].kind == ExtItemKind::Info && snap[1].info_text == "Ready");
    CHECK(snap[2].kind == ExtItemKind::Toggle && !snap[2].toggle_state);
    CHECK(snap[3].kind == ExtItemKind::Int && snap[3].int_value == 20);
    CHECK(snap[4].kind == ExtItemKind::Float && std::fabs(snap[4].float_value - 1.0f) < 1e-5f);
    CHECK(snap[5].kind == ExtItemKind::List && snap[5].int_value == 0 && snap[5].options.size() == 4u);

    // Emit int command and verify JSON payload.
    CHECK(reg.set_int(snap[3].handle, 80) == VISE_OK);
    CHECK(reg.notify_int(snap[3].handle, 80));
    {
        const std::string cmd = read_text_file(cmd_json);
        std::string type_str;
        std::string item_id;
        double val = 0.0;
        CHECK(menu_settings_detail::find_json_string(cmd, "type", type_str) && type_str == "int");
        CHECK(menu_settings_detail::find_json_string(cmd, "item_id", item_id) && item_id == "ammo");
        CHECK(menu_settings_detail::find_json_number(cmd, "value", val) && val == 80.0);
    }

    // Emit float command and reject non-finite floats.
    CHECK(!reg.notify_float(snap[4].handle, std::numeric_limits<float>::quiet_NaN()));
    CHECK(!reg.notify_float(snap[4].handle, std::numeric_limits<float>::infinity()));
    CHECK(reg.set_float(snap[4].handle, 3.25f) == VISE_OK);
    CHECK(reg.notify_float(snap[4].handle, 3.25f));
    {
        const std::string cmd = read_text_file(cmd_json);
        std::string type_str;
        double val = 0.0;
        CHECK(menu_settings_detail::find_json_string(cmd, "type", type_str) && type_str == "float");
        CHECK(menu_settings_detail::find_json_number(cmd, "value", val) && std::fabs(val - 3.25) < 1e-4);
    }

    // Emit list command (0-based index).
    CHECK(reg.set_list_index(snap[5].handle, 3) == VISE_OK);
    CHECK(reg.notify_int(snap[5].handle, 3));
    {
        const std::string cmd = read_text_file(cmd_json);
        std::string type_str;
        std::string item_id;
        double val = -1.0;
        CHECK(menu_settings_detail::find_json_string(cmd, "type", type_str) && type_str == "list");
        CHECK(menu_settings_detail::find_json_string(cmd, "item_id", item_id) && item_id == "tier");
        CHECK(menu_settings_detail::find_json_number(cmd, "value", val) && val == 3.0);
    }

    // Reload with narrower bounds: live values are preserved and clamped to the new bounds!
    write_text_file(menu_json, R"({
        "menus": [
            {
                "id": "mod_cfg",
                "title": "Mod Settings",
                "items": [
                    {"id": "ammo", "label": "Ammo Cap", "type": "int", "min": 0, "max": 60, "step": 10, "value": 10},
                    {"id": "mult", "label": "Speed Mult", "type": "float", "min": 0.5, "max": 2.5, "step": 0.5, "value": 1.0},
                    {"id": "tier", "label": "Tier", "type": "list", "options": ["Bronze", "Silver"], "value": 0}
                ]
            }
        ]
    })");
    CHECK(reg.sync_json_bridge(true));
    auto snap2 = reg.snapshot_items("mod_cfg");
    CHECK(snap2.size() == 3u);
    CHECK(snap2[0].int_value == 60);                       // preserved 80 -> clamped to 60
    CHECK(std::fabs(snap2[1].float_value - 2.5f) < 1e-5f); // preserved 3.25 -> clamped to 2.5
    CHECK(snap2[2].int_value == 1);                        // preserved 3 -> clamped to 1

    // Reload with force_value=true adopts the JSON values (e.g. reset_defaults or save load).
    write_text_file(menu_json, R"({
        "menus": [
            {
                "id": "mod_cfg",
                "title": "Mod Settings",
                "items": [
                    {"id": "ammo", "label": "Ammo Cap", "type": "int", "min": 0, "max": 60, "step": 10, "value": 10, "force_value": true},
                    {"id": "mult", "label": "Speed Mult", "type": "float", "min": 0.5, "max": 2.5, "step": 0.5, "value": 1.0, "force_value": true},
                    {"id": "tier", "label": "Tier", "type": "list", "options": ["Bronze", "Silver"], "value": 0, "force_value": true}
                ]
            }
        ]
    })");
    CHECK(reg.sync_json_bridge(true));
    auto snap3 = reg.snapshot_items("mod_cfg");
    CHECK(snap3.size() == 3u);
    CHECK(snap3[0].int_value == 10);
    CHECK(std::fabs(snap3[1].float_value - 1.0f) < 1e-5f);
    CHECK(snap3[2].int_value == 0);

    // Blocked command path must fail notify_int / notify_float cleanly without updating state.
    write_text_file(tmp.path / "blocked", "regular file");
    reg.set_json_bridge_paths(menu_json, tmp.path / "blocked" / "cmd.json");
    CHECK(!reg.notify_int(snap3[0].handle, 40));
    CHECK(!reg.notify_float(snap3[1].handle, 2.0f));
    auto snap4 = reg.snapshot_items("mod_cfg");
    CHECK(snap4[0].int_value == 10);
    CHECK(std::fabs(snap4[1].float_value - 1.0f) < 1e-5f);
}

} // namespace

int main() {
    test_parse_all_seven_row_kinds_and_validation();
    test_sync_preserve_clamping_and_command_emission();
    if (g_failures != 0) {
        std::fprintf(stderr, "vise_menu_rich_rows_tests: %d failure(s)\n", g_failures);
        return EXIT_FAILURE;
    }
    std::printf("vise_menu_rich_rows_tests: PASS\n");
    return EXIT_SUCCESS;
}
