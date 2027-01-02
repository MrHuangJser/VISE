#include "console_engine.hpp"
#include "console_diagnostics.hpp"

#include <vise/offline_core.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace {

using namespace vise::console;

#define CHECK(expr)                                                                         \
    do {                                                                                    \
        if (!(expr)) {                                                                      \
            throw std::runtime_error(std::string("vfs_event_bridge_tests failed at line ") + \
                                     std::to_string(__LINE__) + ": " #expr);                \
        }                                                                                   \
    } while (false)

bool output_contains(const Engine& engine, std::string_view needle)
{
    for (const auto& line : engine.visible()) {
        if (line.find(needle) != std::string::npos)
            return true;
    }
    return false;
}

void run_cmd(Engine& engine, const std::string& line)
{
    engine.submit(line);
    engine.drain();
}

void test_vfs_json_codecs_and_validation()
{
    // Slug validation mirrors vise_vfs::xml_presets::detail::is_slug.
    CHECK(is_valid_vfs_preset_id("hardcore-police"));
    CHECK(is_valid_vfs_preset_id("a"));
    CHECK(is_valid_vfs_preset_id("0_drift-pack"));
    CHECK(!is_valid_vfs_preset_id(""));
    CHECK(!is_valid_vfs_preset_id("-leading-dash"));
    CHECK(!is_valid_vfs_preset_id("_leading-under"));
    CHECK(!is_valid_vfs_preset_id("UpperCase"));
    CHECK(!is_valid_vfs_preset_id("../escape"));
    CHECK(!is_valid_vfs_preset_id("a/b"));
    CHECK(!is_valid_vfs_preset_id(std::string(65u, 'a')));

    // vise.vfs.query encode + parse roundtrip.
    const std::string q_status = build_vfs_query_json("status", true, "req-1");
    const auto parsed_q = parse_vfs_query_json(q_status);
    CHECK(parsed_q.has_value());
    CHECK(parsed_q->view == "status");
    CHECK(parsed_q->reply_console == true);
    CHECK(parsed_q->request_id == "req-1");

    const auto parsed_q_empty = parse_vfs_query_json("");
    CHECK(parsed_q_empty.has_value());
    CHECK(parsed_q_empty->view == "status");
    CHECK(parsed_q_empty->reply_console == false);

    const auto parsed_q_console_src = parse_vfs_query_json(R"({"source":"console","view":"presets","request_id":42})");
    CHECK(parsed_q_console_src.has_value());
    CHECK(parsed_q_console_src->view == "presets");
    CHECK(parsed_q_console_src->reply_console == true);
    CHECK(parsed_q_console_src->request_id == "42");

    CHECK(!parse_vfs_query_json("{broken").has_value());
    CHECK(!parse_vfs_query_json(R"({"view":123})").has_value());
    CHECK(!parse_vfs_query_json(R"({"reply_console":"yes"})").has_value());

    // vise.vfs.rescan payload is valid JSON.
    const std::string rescan_json = build_vfs_rescan_json(true, "req-r1");
    CHECK(rescan_json.find("\"reply_console\":true") != std::string::npos);
    CHECK(rescan_json.find("\"request_id\":\"req-r1\"") != std::string::npos);

    // vise.vfs.preset.set encode + parse roundtrip + rejections.
    const std::string set_json = build_vfs_preset_set_json("hardcore-police", true, false, true, "req-p9");
    const auto parsed_set = parse_vfs_preset_set_json(set_json);
    CHECK(parsed_set.has_value());
    CHECK(parsed_set->id == "hardcore-police");
    CHECK(parsed_set->enabled == true);
    CHECK(parsed_set->rescan == false);
    CHECK(parsed_set->reply_console == true);
    CHECK(parsed_set->request_id == "req-p9");

    CHECK(!parse_vfs_preset_set_json("{}").has_value());
    CHECK(!parse_vfs_preset_set_json(R"({"id":"BadCaps","enabled":true})").has_value());
    CHECK(!parse_vfs_preset_set_json(R"({"id":"ok-id","enabled":"true"})").has_value());
    CHECK(!parse_vfs_preset_set_json(R"({"id":"ok-id","enabled":true,"rescan":1})").has_value());
    CHECK(!parse_vfs_preset_set_json("not json").has_value());

    // vise.vfs.state full snapshot parse + formatter.
    const std::string state_json = R"json({
        "schema":"vise.vfs.state.v1",
        "ok":true,
        "reason":"query",
        "request_id":"q77",
        "error":"",
        "generation":4,
        "rescan_pending":false,
        "layer1":{"hook":"active","enabled":true,"files":5,"mounts_count":2,"mounts":["common","platform"],"total_bytes":4096,"lookups":120,"hits":9,"rewrites":9,"awc_banks":1,"case_collisions":1,"skipped_long_paths":0,"skipped_symlinks":0},
        "layer2":{"hook":"deferred","enabled":true,"files":3,"bound":2,"pending":1,"failed":0,"mount_intercepts":1,"addons":1,"late_replacements":0,"skipped_loaded":0,"stem_collisions":0,"anim_clip_dicts":0,"anim_network_defs":0,"anim_frame_filters":0},
        "patches":{"enabled":true,"generation":3,"files_seen":4,"files_ok":3,"targets":2,"warnings":1,"errors":0,"skipped":1,"applied_targets":1,"binary_skips":0,"runtime_failures":0,"conflict_count":1,"conflicts":[{"target":"common:/data/tune/wanted.meta","mod_a":"stealth-witness","mod_b":"hardcore-police","field":"#text","path":"WitnessInformation/NumWitnesses","detail":"set_text"}],"messages":["minor warning"]},
        "presets":[
            {"id":"stealth-witness","title":"Stealth Witness","description":"Quiet witnesses.","group":"wanted-witness","enabled":false,"default_enabled":true,"mod_relative":"patches/stealth-witness","patch_count":1,"patches":["witness.vpatch.json"]},
            {"id":"hardcore-police","title":"Hardcore Police","description":"Max heat.","group":"wanted-witness","enabled":true,"default_enabled":false,"mod_relative":"patches/hardcore-police","patch_count":1,"patches":["police.vpatch.json"]}
        ],
        "counts":{"overrides":5,"stream_files":3,"patches_ok":3,"patch_targets":2,"presets_total":2,"presets_enabled":1,"patch_conflicts":1,"override_collisions":1,"conflicts":2,"warnings":1,"errors":0}
    })json";

    const auto parsed_state = parse_vfs_state_json(state_json);
    CHECK(parsed_state.has_value());
    CHECK(parsed_state->ok == true);
    CHECK(parsed_state->reason == "query");
    CHECK(parsed_state->request_id == "q77");
    CHECK(parsed_state->generation == 4u);
    CHECK(parsed_state->l1_hook == "active");
    CHECK(parsed_state->l1_files == 5u);
    CHECK(parsed_state->l1_mounts.size() == 2u && parsed_state->l1_mounts[0] == "common");
    CHECK(parsed_state->l1_hits == 9u && parsed_state->l1_lookups == 120u);
    CHECK(parsed_state->l2_files == 3u && parsed_state->l2_bound == 2u);
    CHECK(parsed_state->patches_enabled == true);
    CHECK(parsed_state->patches_ok == 3u && parsed_state->patch_targets == 2u);
    CHECK(parsed_state->patch_conflict_count == 1u);
    CHECK(parsed_state->conflicts.size() == 1u);
    CHECK(parsed_state->conflicts[0].mod_a == "stealth-witness");
    CHECK(parsed_state->conflicts[0].mod_b == "hardcore-police");
    CHECK(parsed_state->presets.size() == 2u);
    CHECK(parsed_state->presets_enabled == 1u);
    CHECK(parsed_state->total_conflicts == 2u);

    const auto status_lines = format_vfs_state_lines(*parsed_state, "status");
    CHECK(status_lines.size() == 3u);
    CHECK(status_lines[0].find("L1: active (on) files=5 mounts=2 hits=9/120") != std::string::npos);
    CHECK(status_lines[1].find("patches: on files=3/4 targets=2 applied=1 presets=1/2 conflicts=1") != std::string::npos);
    CHECK(status_lines[2].find("conflict: stealth-witness vs hardcore-police") != std::string::npos);

    const auto preset_lines = format_vfs_state_lines(*parsed_state, "presets");
    CHECK(preset_lines.size() == 3u);
    CHECK(preset_lines[0].find("presets (1/2 enabled)") != std::string::npos);
    CHECK(preset_lines[1].find("[OFF] stealth-witness") != std::string::npos);
    CHECK(preset_lines[2].find("[ON ] hardcore-police") != std::string::npos);

    // Error state & wrong schema rejections.
    const auto err_state = parse_vfs_state_json(R"({"schema":"vise.vfs.state.v1","ok":false,"error":"unknown preset"})");
    CHECK(err_state.has_value() && !err_state->ok && err_state->error == "unknown preset");
    const auto err_lines = format_vfs_state_lines(*err_state, "status");
    CHECK(err_lines.size() == 1u && err_lines[0] == "! [vfs] unknown preset");

    CHECK(!parse_vfs_state_json(R"({"schema":"wrong.v1","ok":true})").has_value());
    CHECK(!parse_vfs_state_json("{truncated").has_value());
}

void test_console_vfs_commands_and_autocomplete()
{
    std::vector<std::pair<std::string, std::string>> emitted;
    vise_status_t next_status = VISE_OK;

    Engine engine({});
    // Without emit_event wired, `vfs` reports unavailable cleanly.
    run_cmd(engine, "vfs status");
    CHECK(output_contains(engine, "! host event bus unavailable"));

    Diagnostics diag{};
    diag.emit_event = [&](std::string_view name, std::string_view payload) {
        if (next_status != VISE_OK)
            return next_status;
        emitted.emplace_back(std::string(name), std::string(payload));
        return VISE_OK;
    };
    diag.complete_vfs_presets = []() { return std::vector<std::string>{"arcade-drift"}; };
    engine.set_diagnostics(std::move(diag));

    // Bare `vfs` defaults to `vfs status`.
    run_cmd(engine, "vfs");
    CHECK(emitted.size() == 1u && emitted.back().first == "vise.vfs.query");
    const auto q0 = parse_vfs_query_json(emitted.back().second);
    CHECK(q0.has_value() && q0->view == "status" && q0->reply_console);

    run_cmd(engine, "vfs status");
    CHECK(emitted.size() == 2u && emitted.back().first == "vise.vfs.query");

    run_cmd(engine, "vfs presets");
    CHECK(emitted.size() == 3u && emitted.back().first == "vise.vfs.query");
    const auto q_presets = parse_vfs_query_json(emitted.back().second);
    CHECK(q_presets.has_value() && q_presets->view == "presets" && q_presets->reply_console);

    run_cmd(engine, "vfs rescan");
    CHECK(emitted.size() == 4u && emitted.back().first == "vise.vfs.rescan");
    CHECK(emitted.back().second.find("\"reply_console\":true") != std::string::npos);

    run_cmd(engine, "vfs preset hardcore-police on");
    CHECK(emitted.size() == 5u && emitted.back().first == "vise.vfs.preset.set");
    const auto p_on = parse_vfs_preset_set_json(emitted.back().second);
    CHECK(p_on.has_value() && p_on->id == "hardcore-police" && p_on->enabled && p_on->rescan && p_on->reply_console);

    run_cmd(engine, "vfs preset STEALTH-WITNESS off");
    CHECK(emitted.size() == 6u && emitted.back().first == "vise.vfs.preset.set");
    const auto p_off = parse_vfs_preset_set_json(emitted.back().second);
    CHECK(p_off.has_value() && p_off->id == "stealth-witness" && !p_off->enabled);

    // Invalid commands & error handling.
    const size_t before_errors = emitted.size();
    run_cmd(engine, "vfs bogus");
    CHECK(output_contains(engine, "! vfs [status|rescan|presets|preset <id> on|off]"));
    run_cmd(engine, "vfs preset hardcore-police maybe");
    CHECK(output_contains(engine, "! vfs preset <id> on|off"));
    run_cmd(engine, "vfs preset ../bad on");
    CHECK(output_contains(engine, "! invalid preset id: ../bad"));
    run_cmd(engine, "vfs status extra");
    CHECK(output_contains(engine, "! vfs status"));
    CHECK(emitted.size() == before_errors);

    // Propagate host emit failure cleanly.
    next_status = VISE_ERR_UNAVAILABLE;
    run_cmd(engine, "vfs rescan");
    CHECK(output_contains(engine, "! vfs vise.vfs.rescan:"));
    next_status = VISE_OK;

    // Help entries.
    run_cmd(engine, "help vfs");
    CHECK(output_contains(engine, "vfs preset <id> on|off"));
    run_cmd(engine, "help");
    CHECK(output_contains(engine, "vfs [status|rescan|presets|preset <id> on|off]"));

    // Ingest live state to populate preset autocomplete cache.
    CHECK(engine.ingest_vfs_state_json(R"json({
        "schema":"vise.vfs.state.v1","ok":true,"reason":"query","generation":1,
        "presets":[
            {"id":"stealth-witness","title":"Stealth Witness","group":"wanted-witness","enabled":true,"patch_count":1},
            {"id":"hardcore-police","title":"Hardcore Police","group":"wanted-witness","enabled":false,"patch_count":1}
        ]
    })json"));
    const auto cached_ids = engine.known_vfs_presets();
    CHECK((cached_ids == std::vector<std::string>{"arcade-drift", "hardcore-police", "stealth-witness"}));
    CHECK(engine.last_vfs_state().has_value() && engine.last_vfs_state()->presets.size() == 2u);

    // First-token and multi-token tab-completion.
    const auto top = engine.complete("vf");
    CHECK(std::find(top.begin(), top.end(), "vfs") != top.end());

    const auto subs = engine.complete("vfs ");
    CHECK((subs == std::vector<std::string>{"preset", "presets", "rescan", "status"}));

    const auto pre = engine.complete("vfs pre");
    CHECK((pre == std::vector<std::string>{"preset", "presets"}));

    size_t tok_start = 0u;
    const auto ids = engine.complete("vfs preset ", &tok_start);
    CHECK(tok_start == 11u);
    CHECK((ids == std::vector<std::string>{"arcade-drift", "hardcore-police", "stealth-witness"}));

    Completion tab;
    std::string input = "vfs preset hard";
    tab.update(engine, input);
    CHECK(tab.token_start == 11u);
    CHECK((tab.matches == std::vector<std::string>{"hardcore-police"}));
    tab.cycle(input, 1);
    CHECK(input == "vfs preset hardcore-police");

    std::string toggle_input = "vfs preset hardcore-police ";
    tab.update(engine, toggle_input);
    CHECK((tab.matches == std::vector<std::string>{"off", "on"}));
    tab.cycle(toggle_input, 1);
    CHECK(toggle_input == "vfs preset hardcore-police off");
    tab.cycle(toggle_input, 1);
    CHECK(toggle_input == "vfs preset hardcore-police on");

    // Alias-aware multi-token completion (`alias vp = vfs preset`).
    CHECK(engine.register_alias("vp", "vfs preset"));
    const auto alias_ids = engine.complete("vp ste");
    CHECK((alias_ids == std::vector<std::string>{"stealth-witness"}));
    const auto alias_toggle = engine.complete("vp stealth-witness ");
    CHECK((alias_toggle == std::vector<std::string>{"off", "on"}));

    // `emit` event name autocomplete includes vise.vfs.* topics.
    const auto emit_vfs = engine.complete("emit vise.vfs");
    CHECK(std::find(emit_vfs.begin(), emit_vfs.end(), "vise.vfs.query") != emit_vfs.end());
    CHECK(std::find(emit_vfs.begin(), emit_vfs.end(), "vise.vfs.rescan") != emit_vfs.end());
    CHECK(std::find(emit_vfs.begin(), emit_vfs.end(), "vise.vfs.preset.set") != emit_vfs.end());
    CHECK(std::find(emit_vfs.begin(), emit_vfs.end(), "vise.vfs.state") != emit_vfs.end());
}

#ifdef _WIN32
struct CaptureBus {
    std::vector<std::string> vfs_states;
    std::vector<std::string> console_prints;
    vise_handle_t h_state{};
    vise_handle_t h_print{};
};

CaptureBus* g_capture = nullptr;

void VISE_CALL on_captured_vfs_state(void* user, vise_str_view_t, vise_str_view_t payload) noexcept
{
    auto* cap = static_cast<CaptureBus*>(user);
    if (cap != nullptr) {
        try {
            cap->vfs_states.emplace_back(vise::view(payload));
        } catch (...) {
        }
    }
}

void VISE_CALL on_captured_console_print(void* user, vise_str_view_t, vise_str_view_t payload) noexcept
{
    auto* cap = static_cast<CaptureBus*>(user);
    if (cap != nullptr) {
        try {
            cap->console_prints.push_back(parse_console_print_payload(vise::view(payload)));
        } catch (...) {
        }
    }
}

vise_status_t VISE_CALL capture_plugin_init(const vise_host_api_v1* host, vise_plugin_info_v1* info) noexcept
{
    if (const auto st = vise::fill_info(info, "vfs-test-capture", "1.0.0", "VISE"); st != VISE_OK)
        return st;
    const vise::Host api(host);
    if (g_capture != nullptr) {
        (void)api.subscribe_event("vise.vfs.state", &on_captured_vfs_state, g_capture, &g_capture->h_state);
        (void)api.subscribe_event("vise.console.print", &on_captured_console_print, g_capture, &g_capture->h_print);
    }
    return VISE_OK;
}

void VISE_CALL capture_plugin_shutdown(const vise_host_api_v1* host) noexcept
{
    const vise::Host api(host);
    if (g_capture != nullptr) {
        if (vise_handle_valid(g_capture->h_print))
            (void)api.unsubscribe_event(g_capture->h_print);
        if (vise_handle_valid(g_capture->h_state))
            (void)api.unsubscribe_event(g_capture->h_state);
        g_capture->h_print = {};
        g_capture->h_state = {};
    }
}

void write_text_file(const std::filesystem::path& path, std::string_view text)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    CHECK(out.good());
}

void test_live_vfs_asi_event_bridge(const char* asi_path)
{
    namespace fs = std::filesystem;
    const fs::path temp_root =
        fs::temp_directory_path() /
        ("vise-vfs-event-bridge-e2e-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup {
        fs::path dir;
        ~Cleanup() {
            std::error_code ec;
            fs::remove_all(dir, ec);
        }
    } const cleanup{temp_root};

    const fs::path mods_dir = temp_root / "mods";
    write_text_file(mods_dir / "common" / "data" / "loose.meta", "<Root/>\n");
    write_text_file(mods_dir / "patches" / "stealth-witness" / "preset.json", R"json({
        "schema":"vise.xml_preset.v1",
        "id":"stealth-witness",
        "title":"Stealth Witness",
        "description":"Quiet ambient witnesses.",
        "group":"wanted-witness",
        "default_enabled":true,
        "patches":["witness.vpatch.json"]
    })json");
    write_text_file(mods_dir / "patches" / "stealth-witness" / "witness.vpatch.json", R"json({
        "schema":"vise.xml_patch.v1",
        "mod":"stealth-witness",
        "target":"common:/data/tune/wanted.meta",
        "priority":10,
        "ops":[{"op":"set_text","path":"WitnessInformation/NumWitnesses","value":"0"}]
    })json");
    write_text_file(mods_dir / "patches" / "hardcore-police" / "preset.json", R"json({
        "schema":"vise.xml_preset.v1",
        "id":"hardcore-police",
        "title":"Hardcore Police",
        "description":"Aggressive backup response.",
        "group":"wanted-witness",
        "default_enabled":false,
        "patches":["police.vpatch.json"]
    })json");
    write_text_file(mods_dir / "patches" / "hardcore-police" / "police.vpatch.json", R"json({
        "schema":"vise.xml_patch.v1",
        "mod":"hardcore-police",
        "target":"common:/data/tune/wanted.meta",
        "priority":20,
        "ops":[{"op":"set_text","path":"WitnessInformation/NumWitnesses","value":"4"}]
    })json");
    // Two standalone patches touching the same attribute -> static conflict detection!
    write_text_file(mods_dir / "patches" / "conflict-a" / "a.vpatch.json", R"json({
        "schema":"vise.xml_patch.v1",
        "mod":"conflict-a",
        "target":"common:/data/tune/handling.meta",
        "priority":10,
        "ops":[{"op":"set_attr","path":"CHandlingData/fBrakeForce","attr":"value","value":"1.2"}]
    })json");
    write_text_file(mods_dir / "patches" / "conflict-b" / "b.vpatch.json", R"json({
        "schema":"vise.xml_patch.v1",
        "mod":"conflict-b",
        "target":"common:/data/tune/handling.meta",
        "priority":20,
        "ops":[{"op":"set_attr","path":"CHandlingData/fBrakeForce","attr":"value","value":"0.9"}]
    })json");

    HMODULE mod = LoadLibraryA(asi_path);
    CHECK(mod != nullptr);
    auto entry = reinterpret_cast<vise_plugin_entry_fn>(GetProcAddress(mod, "vise_plugin_init"));
    auto shutdown = reinterpret_cast<vise_plugin_shutdown_fn>(GetProcAddress(mod, "vise_plugin_shutdown"));
    CHECK(entry != nullptr && shutdown != nullptr);

    CaptureBus capture{};
    g_capture = &capture;

    {
        vise::offline::Core core(nullptr, nullptr, false);
        vise::core::HostInfo host_info{};
        host_info.version = "1.4.0";
        const auto root_u8 = temp_root.u8string();
        const auto mods_u8 = mods_dir.u8string();
        host_info.runner_root.assign(reinterpret_cast<const char*>(root_u8.data()), root_u8.size());
        host_info.mods_dir.assign(reinterpret_cast<const char*>(mods_u8.data()), mods_u8.size());
        CHECK(core.set_host_info(std::move(host_info)));

        vise::offline::Core::Plugin observer(core);
        CHECK(observer.start(&capture_plugin_init, &capture_plugin_shutdown) == VISE_OK);

        vise::offline::Core::Plugin vfs_plugin(core);
        CHECK(vfs_plugin.start(entry, shutdown) == VISE_OK);

        // Dispatch initial tick so deferred init `vise.vfs.state` is delivered.
        CHECK(core.dispatch(1.0 / 60.0) == VISE_OK);
        CHECK(!capture.vfs_states.empty());

        const auto init_state = parse_vfs_state_json(capture.vfs_states.back());
        CHECK(init_state.has_value());
        CHECK(init_state->ok);
        CHECK(init_state->reason == "init");
        CHECK(init_state->l1_files == 1u);
        CHECK(init_state->patches_ok == 3u); // stealth-witness + conflict-a + conflict-b
        CHECK(init_state->patch_targets == 2u);
        CHECK(init_state->patch_conflict_count == 1u);
        CHECK(init_state->conflicts.size() == 1u);
        CHECK(init_state->conflicts[0].mod_a == "conflict-a");
        CHECK(init_state->conflicts[0].mod_b == "conflict-b");
        CHECK(init_state->presets.size() == 2u);
        CHECK(init_state->presets_enabled == 1u);

        // Wire real Console Engine to Core's event bus and ingest initial state.
        Engine console({});
        CHECK(console.ingest_vfs_state_json(capture.vfs_states.back()));
        CHECK((console.complete("vfs preset hard") == std::vector<std::string>{"hardcore-police"}));

        Diagnostics diag{};
        diag.emit_event = [&](std::string_view name, std::string_view payload) {
            return core.emit_event(name, payload, VISE_EVENT_EMIT_DEFERRED);
        };
        console.set_diagnostics(std::move(diag));

        // 1. `vfs status`
        capture.vfs_states.clear();
        capture.console_prints.clear();
        run_cmd(console, "vfs status");
        CHECK(core.dispatch(1.0 / 60.0) == VISE_OK);
        CHECK(core.dispatch(1.0 / 60.0) == VISE_OK);
        CHECK(!capture.vfs_states.empty());
        CHECK(std::any_of(capture.console_prints.begin(), capture.console_prints.end(), [](const std::string& l) {
            return l.find("= [vfs] L1:") != std::string::npos && l.find("files=1") != std::string::npos;
        }));
        CHECK(std::any_of(capture.console_prints.begin(), capture.console_prints.end(), [](const std::string& l) {
            return l.find("conflict: conflict-a vs conflict-b") != std::string::npos;
        }));

        // 2. `vfs presets`
        capture.console_prints.clear();
        run_cmd(console, "vfs presets");
        CHECK(core.dispatch(1.0 / 60.0) == VISE_OK);
        CHECK(core.dispatch(1.0 / 60.0) == VISE_OK);
        CHECK(std::any_of(capture.console_prints.begin(), capture.console_prints.end(), [](const std::string& l) {
            return l.find("[ON ] stealth-witness") != std::string::npos;
        }));
        CHECK(std::any_of(capture.console_prints.begin(), capture.console_prints.end(), [](const std::string& l) {
            return l.find("[OFF] hardcore-police") != std::string::npos;
        }));

        // 3. `vfs preset hardcore-police on` -> radio-group exclusion + persistence + rescan!
        capture.vfs_states.clear();
        capture.console_prints.clear();
        run_cmd(console, "vfs preset hardcore-police on");
        CHECK(core.dispatch(1.0 / 60.0) == VISE_OK); // delivers vise.vfs.preset.set
        CHECK(core.dispatch(1.0 / 60.0) == VISE_OK); // executes rescan & queues vise.vfs.state
        CHECK(core.dispatch(1.0 / 60.0) == VISE_OK); // delivers vise.vfs.state & console print
        CHECK(!capture.vfs_states.empty());
        const auto after_toggle = parse_vfs_state_json(capture.vfs_states.back());
        CHECK(after_toggle.has_value() && after_toggle->ok && after_toggle->reason == "preset_set");
        CHECK(after_toggle->presets_enabled == 1u);
        bool saw_hardcore_on = false;
        bool saw_stealth_off = false;
        for (const auto& p : after_toggle->presets) {
            if (p.id == "hardcore-police")
                saw_hardcore_on = p.enabled;
            if (p.id == "stealth-witness")
                saw_stealth_off = !p.enabled;
        }
        CHECK(saw_hardcore_on && saw_stealth_off);
        CHECK(fs::is_regular_file(mods_dir / ".vise_presets.json"));
        CHECK(std::any_of(capture.console_prints.begin(), capture.console_prints.end(), [](const std::string& l) {
            return l.find("preset hardcore-police -> ON") != std::string::npos;
        }));

        // 4. Unknown preset returns ok=false with error & console diagnostic.
        capture.vfs_states.clear();
        capture.console_prints.clear();
        run_cmd(console, "vfs preset missing-pack on");
        CHECK(core.dispatch(1.0 / 60.0) == VISE_OK);
        CHECK(core.dispatch(1.0 / 60.0) == VISE_OK);
        CHECK(!capture.vfs_states.empty());
        const auto bad_toggle = parse_vfs_state_json(capture.vfs_states.back());
        CHECK(bad_toggle.has_value() && !bad_toggle->ok && bad_toggle->error == "unknown preset");
        CHECK(std::any_of(capture.console_prints.begin(), capture.console_prints.end(), [](const std::string& l) {
            return l.find("! [vfs] unknown preset") != std::string::npos;
        }));

        // 5. Add a new loose override and run `vfs rescan`.
        write_text_file(mods_dir / "common" / "data" / "added.meta", "<Added/>\n");
        capture.vfs_states.clear();
        capture.console_prints.clear();
        run_cmd(console, "vfs rescan");
        CHECK(core.dispatch(1.0 / 60.0) == VISE_OK);
        CHECK(core.dispatch(1.0 / 60.0) == VISE_OK);
        CHECK(core.dispatch(1.0 / 60.0) == VISE_OK);
        CHECK(!capture.vfs_states.empty());
        const auto after_rescan = parse_vfs_state_json(capture.vfs_states.back());
        CHECK(after_rescan.has_value() && after_rescan->ok && after_rescan->reason == "rescan");
        CHECK(after_rescan->l1_files == 2u);
        CHECK(std::any_of(capture.console_prints.begin(), capture.console_prints.end(), [](const std::string& l) {
            return l.find("rescan complete: L1=2 overrides") != std::string::npos;
        }));

        vfs_plugin.stop();
        observer.stop();
    }

    g_capture = nullptr;
    FreeLibrary(mod);
}
#endif

} // namespace

int main(int argc, char** argv)
{
    try {
        test_vfs_json_codecs_and_validation();
        test_console_vfs_commands_and_autocomplete();
#ifdef _WIN32
        if (argc >= 2 && argv[1] != nullptr && argv[1][0] != '\0') {
            test_live_vfs_asi_event_bridge(argv[1]);
        }
#else
        (void)argc;
        (void)argv;
#endif
        std::puts("vfs_event_bridge_tests PASS");
        return 0;
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "vfs_event_bridge_tests FAIL: %s\n", ex.what());
        return 1;
    }
}
