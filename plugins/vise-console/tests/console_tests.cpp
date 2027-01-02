#include "console_diagnostics.hpp"
#include "console_engine.hpp"
#include "log_file.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>
#include <iostream>
#include <stdexcept>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

VISE_PLUGIN_ENTRY(const vise_host_api_v1*, vise_plugin_info_v1*);
VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1*);

namespace {
using namespace vise::console;
constexpr uint64_t raw = 0x123456789ABCDEF0ull;
constexpr uint64_t player = 0x6471F11FF69D8A77ull;

#define CHECK(test) do { if (!(test)) throw std::runtime_error( \
    std::to_string(__LINE__) + ": " #test); } while (false)

bool contains(const Engine& e, std::string_view text)
{
    const auto lines = e.visible();
    return std::any_of(lines.begin(), lines.end(), [&](const auto& line) {
        return line.find(text) != line.npos;
    });
}

void run(Engine& e, const std::string& line)
{
    e.submit(line);
    e.drain();
}

void catalogTests(const std::filesystem::path& path)
{
    Engine e({});
    CHECK(e.catalog.load(path));
    CHECK(e.catalog.size() >= 6800);
    CHECK(e.catalog.resolve("player::Player_Ped_Id").hash == player);
    CHECK(e.catalog.resolve("player_ped_id").hash == player);
    CHECK(e.catalog.resolve("0x123456789abcdef0").hash == raw);
    CHECK(e.catalog.resolve("IS_SPECIAL_ABILITY_ENABLED").hint == "h,i32->b");
    const auto matches = e.catalog.complete("ped");
    CHECK(matches.size() > 100);
    auto middle = std::partition_point(matches.begin(), matches.end(), [](const auto& name) {
        return name.starts_with("PED") || name.find("::PED") != name.npos;
    });
    CHECK(middle != matches.end() && middle != matches.begin());
    CHECK(std::is_sorted(matches.begin(), middle));
    CHECK(std::is_sorted(middle, matches.end()));
    run(e, "find player_ped_id");
    CHECK(contains(e, "PLAYER::PLAYER_PED_ID (0x6471F11FF69D8A77)"));
    std::ofstream("ambiguous.json") << R"({"schema":"vise.native_map.v1","build":"test","natives":[
        {"name":"A::TEST","hash":"0x0000000000000001"},
        {"name":"B::TEST","hash":"0x0000000000000002"}]})";
    CHECK(e.catalog.load("ambiguous.json"));
    Completion tab;
    std::string input = "tes";
    tab.update(e.catalog, input);
    tab.cycle(input);
    CHECK(input == "A::TEST");
    tab.cycle(input);
    CHECK(input == "B::TEST");
    tab.cycle(input);
    CHECK(input == "A::TEST");
    run(e, "test");
    CHECK(contains(e, "ambiguous: A::TEST B::TEST"));

    // Builtins survive a catalog replace, and a short "TES" prefix must not hit them.
    CHECK(e.catalog.resolve("VISE::_SHOW_SUBTITLE").hash == 0x5649534553554231ull);
    CHECK(e.catalog.resolve("VISE::_WARDROBE_ADD_ITEM").hash == 0x5649534557524441ull);
    CHECK(e.catalog.resolve("VISE::_FLOW_PASS_NODE").hash == 0x5649534553544F09ull);
    CHECK(e.catalog.resolve("VISE::_FLOW_POST_NODE").hash == 0x5649534553544F0Dull);
    CHECK(e.catalog.resolve("VISE::_GIVE_ITEM_TO_PED").hash == 0x5649534547495631ull);
    for (const auto& name : e.catalog.complete("TES"))
        CHECK(name.rfind("VISE::", 0) != 0);
}

void viseBuiltinTests()
{
    struct Item {
        const char* name;
        const char* alias;
        uint64_t hash;
        const char* prefix;
    };
    constexpr Item items[] = {
        {"VISE::_SHOW_SUBTITLE", "_SHOW_SUBTITLE", 0x5649534553554231ull, "VISE::_SHOW_SUB"},
        {"VISE::_WARDROBE_ADD_ITEM", "_WARDROBE_ADD_ITEM", 0x5649534557524441ull, "VISE::_WARDROBE_ADD"},
        {"VISE::_FLOW_PASS_NODE", "_FLOW_PASS_NODE", 0x5649534553544F09ull, "VISE::_FLOW_PASS"},
        {"VISE::_FLOW_POST_NODE", "_FLOW_POST_NODE", 0x5649534553544F0Dull, "VISE::_FLOW_POST"},
        {"VISE::_GIVE_ITEM_TO_PED", "_GIVE_ITEM_TO_PED", 0x5649534547495631ull, "VISE::_GIVE_ITEM"},
    };

    Catalog fresh;
    CHECK(fresh.size() >= 37);
    for (const auto& item : items) {
        const std::string lower = [&] {
            std::string text = item.name;
            for (char& c : text)
                if (c >= 'A' && c <= 'Z')
                    c = static_cast<char>(c - 'A' + 'a');
            return text;
        }();
        CHECK(fresh.resolve(item.name).hash == item.hash);
        CHECK(fresh.resolve(item.alias).hash == item.hash);
        CHECK(fresh.resolve(lower).hash == item.hash);
        const auto matches = fresh.complete(item.prefix);
        CHECK(!matches.empty() && matches.front() == item.name);
        Completion tab;
        std::string input = item.prefix;
        tab.update(fresh, input);
        tab.cycle(input);
        CHECK(input == item.name);
    }
    CHECK(fresh.complete("TES").empty());

    // A natives JSON file must not replace a builtin hash.
    const auto dir = std::filesystem::temp_directory_path() / "vise-builtin-catalog";
    std::filesystem::create_directories(dir);
    const auto file = dir / "vise-builtin.json";
    {
        std::ofstream out(file);
        out << R"({"schema":"vise.native_map.v1","build":"test","natives":[
            {"name":"VISE::_SHOW_SUBTITLE","hash":"0x1"}]})";
    }
    Catalog loaded;
    CHECK(loaded.load(file));
    CHECK(loaded.resolve("VISE::_SHOW_SUBTITLE").hash == 0x5649534553554231ull);
    CHECK(loaded.resolve("_show_subtitle").hash == 0x5649534553554231ull);
    std::filesystem::remove(file);
    std::filesystem::remove(dir);
}

uint32_t bits(float f) { return std::bit_cast<uint32_t>(f); }

void argumentTests()
{
    int calls = 0;
    Engine e([&](uint64_t hash, vise::NativeCall& c) {
        CHECK(hash == raw);
        const auto& a = c.ctx.args;
        CHECK(c.ctx.size == sizeof(c.ctx) && c.ctx.arg_count == 15);
        CHECK(a[0] == UINT64_MAX && a[1] == bits(2.5f) && a[2] == 1 && a[3] == 0);
        CHECK(std::string_view(reinterpret_cast<const char*>(a[4])) == "hello world");
        CHECK(a[5] == 0xFEED && a[6] == 0x072B3FF4 && a[7] == 0xB2106F480E0DA5D6ull);
        CHECK(a[8] == bits(1) && a[9] == bits(-2) && a[10] == bits(3.5f));
        CHECK(a[11] == UINT64_MAX && a[14] % 16 == 0);
        *reinterpret_cast<int32_t*>(a[12]) = -42;
        *reinterpret_cast<float*>(a[13]) = 4.25f;
        *reinterpret_cast<vise::Vec3*>(a[14]) = {7, 8, 9};
        c.ctx.return_count = 1;
        c.ctx.returns[0] = UINT64_MAX;
        ++calls;
        return VISE_OK;
    });
    CHECK(e.open_log("console-test.log"));
    e.submit(R"(0x123456789ABCDEF0 -1 2.5 true false "hello world" 0xFEED joaat("PLAYER_JASON") mm3("ADDER") vec3(1, -2, 3.5) 18446744073709551615 out:int out:float out:vec3)");
    CHECK(calls == 0);
    e.drain();
    CHECK(calls == 1);
    CHECK(contains(e, "out:int = -42") && contains(e, "out:float = 4.25"));
    CHECK(contains(e, "out:vec3 = vec3(7, 8, 9)"));
    std::ifstream log("console-test.log");
    std::string text(std::istreambuf_iterator<char>{log}, {});
    CHECK(text.find("hello world") != text.npos && text.find("i64=-1, f32=") != text.npos);
    run(e, "hash adder");
    CHECK(contains(e, "joaat=0xB779A091  mm3_64=0xB2106F480E0DA5D6"));
    run(e, "0x123456789ABCDEF0 vec3(1, 2)");
    run(e, "0x123456789ABCDEF0 \"oops");
    run(e, "0x123456789ABCDEF0 1.2bad");
    std::string longLine = "0x123456789ABCDEF0";
    for (int i = 0; i < 33; ++i)
        longLine += " 0";
    run(e, longLine);
    CHECK(calls == 1 && contains(e, "! too many argument slots"));
}

void variableTests(const std::filesystem::path& profile)
{
    int peds = 0, direct = 0;
    Catalog names;
    CHECK(names.load(profile));
    const auto veh = names.resolve("GET_VEHICLE_PED_IS_USING").hash;
    const auto pos = names.resolve("GET_ENTITY_COORDS").hash;
    Engine e([&](uint64_t hash, vise::NativeCall& c) {
        auto& ctx = c.ctx;
        ctx.return_count = 2;
        if (hash == player) {
            ++peds;
            ctx.returns[0] = 11;
            ctx.returns[1] = 22;
        } else if (hash == veh || hash == pos) {
            CHECK(ctx.arg_count == 3 && ctx.args[0] == 11 && ctx.args[1] == 22);
            CHECK(ctx.args[2] == static_cast<uint64_t>(hash == pos));
            ctx.returns[0] = hash == veh ? 33 : bits(1) | (uint64_t(bits(2)) << 32);
            ctx.returns[1] = hash == veh ? 44 : bits(3);
        } else {
            CHECK(hash == raw);
            if (direct == 1) {
                constexpr uint64_t expected[] = {11, 22, 33, 44, 11, 22, 0x3f800000,
                                                 0x40000000, 0x40400000, 7, 99, 99};
                CHECK(ctx.arg_count == std::size(expected));
                CHECK(std::equal(std::begin(expected), std::end(expected), ctx.args));
            }
            ctx.returns[0] = 99;
            ++direct;
        }
        return VISE_OK;
    });
    e.catalog = std::move(names);
    e.submit("0x123456789ABCDEF0");
    e.submit("set x = 7");
    e.submit("0x123456789ABCDEF0 me veh me pos x $last $_");
    e.submit("vars");
    e.drain();
    CHECK(direct == 2 && peds == 1 && contains(e, "x = 0x0000000000000007"));
    run(e, "pos");
    CHECK(peds == 2 && contains(e, "vec3(1, 2, 3)"));
}

void bufferTests()
{
    size_t read = 0;
    Engine e({}, [&](uint64_t address, std::span<uint8_t> data) {
        if (address != 0x1010)
            return false;
        read = data.size();
        data.front() = 'A';
        return true;
    }, [](const auto& name) { return name == "module" ? 0x1000u : 0u; });
    run(e, "peek module+0x10 999");
    CHECK(read == 256 && contains(e, "41 00 00") && contains(e, "|A..."));
    run(e, "peek 0x1010 0");
    CHECK(read == 1);
    run(e, "peek 0x2000");
    run(e, "peek 0xffffffffffffffff 2");
    CHECK(contains(e, "unreadable range") && contains(e, "address overflow"));
    run(e, "clear");
    CHECK(e.visible().empty());
    for (int i = 0; i < 150; ++i)
        e.submit("hash " + std::to_string(i));
    e.drain();
    CHECK(e.visible().size() == 256);
    CHECK(e.navigate(-1, "draft") == "hash 149");
    CHECK(e.navigate(1, "") == "draft");
    for (int i = 0; i < 64; ++i)
        e.navigate(-1, "");
    CHECK(e.navigate(-1, "") == "hash 86");
    e.scroll(2);
    CHECK(e.visible(2).front() == "> hash 148");
    e.scroll(-2);
    CHECK(e.visible(2).front() == "> hash 149");
}

struct Fixture {
    vise_key_fn key{};
    vise_hud_fn hud{};
    vise_tick_fn tick{};
    int removed = 0;
    int calls = 0;
    int labels = 0;
    std::string rendered;
};

void pluginTests()
{
    Fixture f;
    vise_host_api_v1 api{};
    api.ctx = &f;
    api.size = offsetof(vise_host_api_v1, register_pause_entry);
    api.abi_major = 1;
    api.abi_minor = 4;
    api.register_key = [](void* p, vise_key_fn fn, void*, vise_handle_t* h) {
        static_cast<Fixture*>(p)->key = fn;
        h->id = 1;
        return VISE_OK;
    };
    api.register_tick = [](void* p, vise_tick_fn fn, void*, vise_handle_t* h) {
        static_cast<Fixture*>(p)->tick = fn;
        h->id = 2;
        return VISE_OK;
    };
    api.register_hud = [](void* p, vise_hud_fn fn, void*, vise_handle_t* h) {
        static_cast<Fixture*>(p)->hud = fn;
        h->id = 3;
        return VISE_OK;
    };
    api.unregister_key = api.unregister_hud = api.unregister_tick = [](void* p, vise_handle_t) {
        ++static_cast<Fixture*>(p)->removed;
        return VISE_OK;
    };
    api.invoke_native = [](void* p, uint64_t hash, vise_native_ctx_v1*) {
        if (hash == raw)
            ++static_cast<Fixture*>(p)->calls;
        return VISE_OK;
    };
    vise_plugin_info_v1 info{};
    CHECK(vise_plugin_init(&api, &info) == VISE_OK && info.abi_minor == 4);
    CHECK(f.key && f.tick && f.hud);
    f.key(nullptr, 0xC0, 1, 0);
    vise_draw_api_v1 d{};
    d.size = sizeof(d);
    d.ctx = &f;
    d.viewport_width = 1280;
    d.viewport_height = 720;
    d.draw_rect = [](void*, float, float, float, float, float, float, float, float, float) {};
    d.draw_text = [](void* p, float, float, vise_str_view_t text, float, float, float, float, float, int32_t) {
        auto& fixture = *static_cast<Fixture*>(p);
        ++fixture.labels;
        fixture.rendered += vise::view(text);
    };
    f.hud(nullptr, &d);
    CHECK(f.labels > 0);
#ifdef _WIN32
    auto type = [&](std::string_view line) {
        for (char c : line)
            f.key(nullptr, static_cast<uint32_t>(c), 1, 0);
        f.key(nullptr, 13, 1, 0);
    };
    type("0X123456789ABCDEF0");
    CHECK(!f.calls);
    f.tick(nullptr, 0);
    CHECK(f.calls == 1);
    const char sample[] = "VISE";
    type("PEEK " + std::to_string(reinterpret_cast<uintptr_t>(sample)) + " 4");
    type("PEEK 1 4");
    f.tick(nullptr, 0);
    f.hud(nullptr, &d);
    CHECK(f.rendered.find("|VISE|") != std::string::npos);
    CHECK(f.rendered.find("unreadable range") != std::string::npos);
    f.key(nullptr, 27, 1, 0);
    f.labels = 0;
    f.hud(nullptr, &d);
    CHECK(f.labels == 0);
#endif
    vise_plugin_shutdown(&api);
    CHECK(f.removed == 3);
    api.register_key = nullptr;
    CHECK(vise_plugin_init(&api, &info) == VISE_ERR_NOT_SUPPORTED);
    CHECK(f.removed == 5);
}

void engineLogTests()
{
    const auto file = std::filesystem::path("console_log_test.log");
    std::filesystem::remove(file);
    {
        Engine e({});
        CHECK(e.open_log(file));
        e.log(VISE_LOG_WARN, "tab\there\x01");
        CHECK(contains(e, "[WARN] tab here?"));
        e.log(VISE_LOG_ERROR, "");
        CHECK(e.visible(1).front() == "[ERROR] ");
        run(e, "log off");
        CHECK(contains(e, "= vise.log lines hidden"));
        e.log(VISE_LOG_INFO, "while hidden");
        CHECK(!contains(e, "while hidden"));
        run(e, "LOG");
        CHECK(e.visible(1).front() == "= vise.log lines hidden");
        run(e, "log maybe");
        CHECK(contains(e, "! log [on|off]"));
        run(e, "log on");
        e.log(VISE_LOG_DEBUG, "back");
        CHECK(e.visible(1).front() == "[DEBUG] back");
        run(e, "help");
        CHECK(contains(e, "log [on|off]   show or hide vise.log lines")); // The help row itself.
    }
    std::ifstream in(file);
    const std::string written((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(written.find("> log off") != std::string::npos);
    CHECK(written.find("tab") == std::string::npos); // Host lines stay out of vise_console.log.
    in.close();
    std::filesystem::remove(file);
}

struct LogHost {
    vise_key_fn key{};
    vise_hud_fn hud{};
    vise_tick_fn tick{};
    std::vector<std::pair<vise_log_level_t, std::string>> lines;
    std::vector<uint64_t> cursors;
    std::string rendered;
    vise_host_api_v1 api{};
    vise_draw_api_v1 draw{};

    explicit LogHost(bool readable)
    {
        api.ctx = this;
        api.abi_major = 1;
        api.abi_minor = readable ? 7 : 4;
        api.size = readable ? sizeof(api) : offsetof(vise_host_api_v1, register_pause_entry);
        api.register_key = [](void* p, vise_key_fn fn, void*, vise_handle_t* h) {
            static_cast<LogHost*>(p)->key = fn;
            h->id = 1;
            return VISE_OK;
        };
        api.register_tick = [](void* p, vise_tick_fn fn, void*, vise_handle_t* h) {
            static_cast<LogHost*>(p)->tick = fn;
            h->id = 2;
            return VISE_OK;
        };
        api.register_hud = [](void* p, vise_hud_fn fn, void*, vise_handle_t* h) {
            static_cast<LogHost*>(p)->hud = fn;
            h->id = 3;
            return VISE_OK;
        };
        api.unregister_key = api.unregister_hud = api.unregister_tick = [](void*, vise_handle_t) {
            return VISE_OK;
        };
        api.invoke_native = [](void*, uint64_t, vise_native_ctx_v1*) { return VISE_OK; };
        if (readable) {
            api.query_capability = [](void*, vise_str_view_t name, int32_t* out) {
                *out = vise::view(name) == "log_read";
                return VISE_OK;
            };
            api.read_log = [](void* p, uint64_t after, vise_log_line_fn fn, void* user, uint64_t* last) {
                auto& host = *static_cast<LogHost*>(p);
                host.cursors.push_back(after);
                *last = after;
                for (uint64_t i = after; i < host.lines.size(); ++i) {
                    const auto& [level, text] = host.lines[i];
                    fn(user, i + 1, level, vise::view(text));
                    *last = i + 1;
                }
                return VISE_OK;
            };
        }
        draw.size = sizeof(draw);
        draw.ctx = this;
        draw.viewport_width = 1280;
        draw.viewport_height = 720;
        draw.draw_rect = [](void*, float, float, float, float, float, float, float, float, float) {};
        draw.draw_text = [](void* p, float, float, vise_str_view_t text, float, float, float, float,
                            float, int32_t) {
            static_cast<LogHost*>(p)->rendered += std::string(vise::view(text)) + "\n";
        };
    }

    std::string screen()
    {
        rendered.clear();
        hud(nullptr, &draw);
        return rendered;
    }
};

void hostLogTests()
{
    LogHost host(true);
    host.lines = {{VISE_LOG_INFO, "core booted"}, {VISE_LOG_ERROR, "script failed"}};
    vise_plugin_info_v1 info{};
    CHECK(vise_plugin_init(&host.api, &info) == VISE_OK);
    host.key(nullptr, 0xC0, 1, 0);
    host.tick(nullptr, 0);
    auto screen = host.screen();
    CHECK(screen.find("[INFO] core booted\n") != std::string::npos);
    CHECK(screen.find("[ERROR] script failed\n") != std::string::npos);
    host.lines.emplace_back(VISE_LOG_WARN, "later");
    host.tick(nullptr, 0);
    host.tick(nullptr, 0);
    CHECK((host.cursors == std::vector<uint64_t>{0, 2, 3}));
    screen = host.screen();
    CHECK(screen.find("[WARN] later\n") != std::string::npos);
    const auto booted = screen.find("[INFO] core booted\n");
    CHECK(booted != std::string::npos && booted == screen.rfind("[INFO] core booted\n")); // Exactly once.
    vise_plugin_shutdown(&host.api);
}

// Moves an existing file aside and puts it back on scope exit, even when a check
// throws, so a test run never destroys a real vise.log.
void fileFollowTests();

struct KeepAside {
    std::filesystem::path path, aside;
    explicit KeepAside(std::filesystem::path file) : path(std::move(file)), aside(path)
    {
        aside += ".console-test-aside";
        std::error_code ec;
        if (std::filesystem::exists(path, ec))
            std::filesystem::rename(path, aside, ec);
        else
            aside.clear();
    }
    ~KeepAside()
    {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        if (!aside.empty())
            std::filesystem::rename(aside, path, ec);
    }
};

// The folder the plugin takes vise.log from: the parent of the folder its own
// module is in (here the test executable, which the plugin is linked into), or
// the current folder where it can't tell. Not the current folder on Windows: a
// single-config build (Ninja) runs the test from the executable's own folder,
// a Visual Studio build from one above it.
std::filesystem::path pluginRoot()
{
#ifdef _WIN32
    wchar_t path[32768]{};
    const auto n = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    if (n && n < std::size(path))
        return std::filesystem::path(path).parent_path().parent_path();
#endif
    return std::filesystem::current_path();
}

void fileLogTests()
{
    // Without read_log the console follows vise.log beside plugins/. The plugin
    // finds that folder itself (beside the executable on Windows), so keep any
    // vise.log already there aside for the test.
    const auto path = pluginRoot() / "vise.log";
    const KeepAside kept(path);
    std::ofstream(path, std::ios::binary) << std::string(20 * 1024, 'x') << "\n[INFO] old\r\n[WARN] half";
    LogHost host(false);
    vise_plugin_info_v1 info{};
    CHECK(vise_plugin_init(&host.api, &info) == VISE_OK);
    host.key(nullptr, 0xC0, 1, 0);
    host.tick(nullptr, 0.1);
    CHECK(host.screen().find("[INFO] old") == std::string::npos); // Polls every 0.25 s.
    host.tick(nullptr, 0.2);
    auto screen = host.screen();
    CHECK(screen.find("[INFO] old\n") != std::string::npos);
    CHECK(screen.find("xxxx") == std::string::npos); // Cut-off first line is skipped.
    CHECK(screen.find("half") == std::string::npos);  // Partial line waits for its end.
    std::ofstream(path, std::ios::binary | std::ios::app) << " done\nplain\n";
    host.tick(nullptr, 0.3);
    screen = host.screen();
    CHECK(screen.find("[WARN] half done\n") != std::string::npos);
    CHECK(screen.find("[WARN] plain\n") != std::string::npos); // Continues the WARN message.
    std::ofstream(path, std::ios::binary | std::ios::trunc) << "[ERROR] new session\n";
    host.tick(nullptr, 0.3);
    CHECK(host.screen().find("[ERROR] new session\n") != std::string::npos);
    vise_plugin_shutdown(&host.api);
    fileFollowTests();
}

void fileFollowTests()
{
    // LogFile alone, on a file of its own in a fresh temporary folder.
    const auto dir = std::filesystem::temp_directory_path() /
                     ("vise-console-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    struct RemoveDir {
        std::filesystem::path dir;
        ~RemoveDir() { std::error_code ec; std::filesystem::remove_all(dir, ec); }
    } const cleanup{dir};
    const auto path = dir / "vise.log";

    // A truncated file starts on a line, even if the backlog's cut line never ended.
    {
        std::ofstream(path, std::ios::binary | std::ios::trunc) << std::string(20 * 1024, 'x');
        vise::console::LogFile file(path);
        std::vector<std::string> rows;
        auto collect = [&](vise_log_level_t, std::string_view text) { rows.emplace_back(text); };
        file.poll(collect);
        std::ofstream(path, std::ios::binary | std::ios::trunc) << "[ERROR] new session\n";
        file.poll(collect);
        CHECK(rows.size() == 1u && rows[0] == "new session");
    }

    // Continuation lines of a multi-line message keep its level; a new prefix resets it.
    {
        std::ofstream(path, std::ios::binary | std::ios::trunc)
            << "untagged\n[ERROR] first\n  second\n[DEBUG] next\n  more\n";
        vise::console::LogFile file(path);
        std::vector<std::pair<vise_log_level_t, std::string>> rows;
        file.poll([&](vise_log_level_t level, std::string_view text) { rows.emplace_back(level, text); });
        CHECK((rows == std::vector<std::pair<vise_log_level_t, std::string>>{
                   {VISE_LOG_INFO, "untagged"}, {VISE_LOG_ERROR, "first"}, {VISE_LOG_ERROR, "  second"},
                   {VISE_LOG_DEBUG, "next"}, {VISE_LOG_DEBUG, "  more"}}));
    }

    // A huge line is kept to max_line bytes (on a UTF-8 boundary) across polls,
    // and the lines after it read normally.
    {
        std::ofstream(path, std::ios::binary | std::ios::trunc) << "[INFO] start\n";
        vise::console::LogFile file(path);
        std::vector<std::string> rows;
        auto collect = [&](vise_log_level_t, std::string_view text) { rows.emplace_back(text); };
        file.poll(collect);
        const std::string big = "[WARN] " + std::string(vise::console::LogFile::max_line - 1, 'y') + "\xC3\xA9" +
                                std::string(200 * 1024, 'z');
        std::ofstream(path, std::ios::binary | std::ios::app) << big << "\n[INFO] after\n";
        for (int i = 0; i < 6; ++i)
            file.poll(collect); // 64 KB a poll.
        CHECK(rows.size() == 3u && rows[0] == "start" && rows[2] == "after");
        // The limit is on the message, after the prefix: the 2-byte character after
        // max_line - 1 bytes does not fit whole.
        CHECK(rows[1] == std::string(vise::console::LogFile::max_line - 1, 'y'));
    }

    // A replacement as long as the old file or longer is noticed too, and starts clean.
    {
        std::ofstream(path, std::ios::binary | std::ios::trunc) << "[WARN] unfinished";
        vise::console::LogFile file(path);
        std::vector<std::pair<vise_log_level_t, std::string>> rows;
        auto collect = [&](vise_log_level_t level, std::string_view text) { rows.emplace_back(level, text); };
        file.poll(collect);
        std::ofstream(path, std::ios::binary | std::ios::trunc) << "[ERROR] new session\n";
        file.poll(collect);
        CHECK((rows == std::vector<std::pair<vise_log_level_t, std::string>>{{VISE_LOG_ERROR, "new session"}}));
        // Plain appends keep the cursor and the partial line.
        std::ofstream(path, std::ios::binary | std::ios::app) << "[INFO] par";
        file.poll(collect);
        std::ofstream(path, std::ios::binary | std::ios::app) << "tial\n";
        file.poll(collect);
        CHECK((rows.size() == 2u && rows[1] == std::pair<vise_log_level_t, std::string>{VISE_LOG_INFO, "partial"}));
    }

    // Only a CR right before the line break is dropped, also when the two arrive
    // in separate polls; a CR inside the line stays, even at the byte limit.
    {
        std::ofstream(path, std::ios::binary | std::ios::trunc) << "[INFO] crlf\r";
        vise::console::LogFile file(path);
        std::vector<std::string> rows;
        auto collect = [&](vise_log_level_t, std::string_view text) { rows.emplace_back(text); };
        file.poll(collect);
        const std::string inner(vise::console::LogFile::max_line - 1, 'a');
        std::ofstream(path, std::ios::binary | std::ios::app) << "\n" << inner << "\rb\n";
        file.poll(collect);
        CHECK((rows == std::vector<std::string>{"crlf", inner + "\r"}));
    }

    // The backlog skips its first line only when it starts mid-line.
    for (const bool midLine : {false, true}) {
        {
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            out << (midLine ? "ab" : "a\n");
            for (int i = 0; i < 128; ++i) {
                std::string row = "[WARN] row " + std::to_string(i) + " ";
                row.resize(127, '.');
                out << row << '\n';
            }
        }
        vise::console::LogFile file(path);
        std::vector<std::string> rows;
        file.poll([&](vise_log_level_t level, std::string_view text) {
            CHECK(level == VISE_LOG_WARN);
            rows.emplace_back(text);
        });
        CHECK(rows.size() == (midLine ? 127u : 128u));
        CHECK(rows.back().starts_with("row 127 "));
        CHECK(rows.front().starts_with(midLine ? "row 1 " : "row 0 "));
    }
    std::filesystem::remove(path);
}


void historyPersistenceTests()
{
    const auto dir = std::filesystem::temp_directory_path() /
                     ("vise-console-hist-" +
                      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    struct Cleanup {
        std::filesystem::path dir;
        ~Cleanup() { std::error_code ec; std::filesystem::remove_all(dir, ec); }
    } const cleanup{dir};
    const auto hist_file = dir / "history.txt";

    {
        Engine e({});
        e.set_history_limit(4);
        CHECK(e.history_limit() == 4);
        CHECK(e.bind_history_file(hist_file));
        e.submit("hash one");
        e.submit("hash one"); // Consecutive duplicate collapsed.
        e.submit("hash two");
        e.submit("hash three");
        e.submit("hash four");
        e.submit("hash five"); // Evicts "hash one" under limit=4.
        e.drain();
        const auto entries = e.history_entries();
        CHECK((entries == std::vector<std::string>{"hash two", "hash three", "hash four", "hash five"}));
    }

    // Reload persisted history into a fresh Engine instance.
    {
        Engine e({});
        e.set_history_limit(16);
        CHECK(e.bind_history_file(hist_file));
        const auto entries = e.history_entries();
        CHECK((entries == std::vector<std::string>{"hash two", "hash three", "hash four", "hash five"}));
        CHECK(e.navigate(-1, "wip") == "hash five");
        CHECK(e.navigate(-1, "wip") == "hash four");
        CHECK(e.navigate(1, "wip") == "hash five");
        CHECK(e.navigate(1, "wip") == "wip");
        run(e, "history search four");
        CHECK(contains(e, "= history search \"four\": 1 match(es)"));
        CHECK(contains(e, "hash four"));
        run(e, "history clear");
        CHECK(e.history_entries().empty());
    }

    // Sanitization on load: blank lines, CRLF, tabs, control chars, oversized lines.
    {
        std::ofstream out(hist_file, std::ios::binary | std::ios::trunc);
        out << "\n  \r\nhelp\r\nfind\tped\nbad\x01line\n"
            << std::string(1200, 'a') << "\nstatus\nstatus\n";
        out.close();

        Engine e({});
        CHECK(e.load_history(hist_file));
        const auto entries = e.history_entries();
        CHECK((entries == std::vector<std::string>{"help", "find ped", "status"}));
    }
}

void aliasAndParserTests()
{
    std::string eval_seen_code;
    uint32_t eval_seen_timeout = 0;
    std::string emit_seen_name, emit_seen_payload;

    Engine e({});
    Diagnostics diag{};
    diag.eval_luau = [&](std::string_view code, uint32_t timeout_ms) {
        eval_seen_code = std::string(code);
        eval_seen_timeout = timeout_ms;
        return std::vector<std::string>{"= [luau] ok"};
    };
    diag.emit_event = [&](std::string_view name, std::string_view payload) {
        emit_seen_name = std::string(name);
        emit_seen_payload = std::string(payload);
        return VISE_OK;
    };
    e.set_diagnostics(std::move(diag));

    run(e, "alias h = hash");
    CHECK(contains(e, "= alias h = hash"));
    run(e, "h adder");
    CHECK(contains(e, "joaat=0xB779A091"));
    run(e, "alias");
    CHECK(contains(e, "h = hash"));

    // Built-in alias/unalias cannot be shadowed.
    run(e, "alias alias = help");
    CHECK(contains(e, "! cannot shadow built-in command: alias"));

    // Recursive alias cycle guard.
    run(e, "alias loop1 = loop2");
    run(e, "alias loop2 = loop1");
    run(e, "loop1");
    CHECK(contains(e, "! alias expansion depth exceeded"));

    run(e, "unalias h");
    CHECK(contains(e, "= removed alias h"));
    run(e, "unalias nonexistent");
    CHECK(contains(e, "! unknown alias: nonexistent"));

    // Raw-argument parser handles nested parentheses, single quotes, and JSON payloads.
    run(e, "eval --timeout 750 return print(math.sin(1) + (2 * 3))");
    CHECK(eval_seen_timeout == 750u);
    CHECK(eval_seen_code == "return print(math.sin(1) + (2 * 3))");
    run(e, "lua return {a = 'ok', b = (1 + 2)}");
    CHECK(eval_seen_timeout == 2000u);
    CHECK(eval_seen_code == "return {a = 'ok', b = (1 + 2)}");
    run(e, R"json(emit custom.event {"msg":"(hello)","n":3})json");
    CHECK(emit_seen_name == "custom.event");
    CHECK(emit_seen_payload == R"json({"msg":"(hello)","n":3})json");

    run(e, "help filter");
    CHECK(contains(e, "filter [trace|debug|info|warn|error]"));
}

void smartAutocompleteTests(const std::filesystem::path& profile)
{
    Engine e({});
    CHECK(e.catalog.load(profile));
    Diagnostics diag{};
    diag.complete_plugins = [] { return std::vector<std::string>{"vise-menu.asi", "vise-vfs.asi"}; };
    e.set_diagnostics(std::move(diag));

    CHECK(e.register_alias("pkg", "packages"));
    CHECK(e.register_alias("myalias", "status"));
    run(e, "set myvar = 42");
    e.log(VISE_LOG_INFO, "vise-luau: script loaded");
    e.log(VISE_LOG_WARN, "[vfs] override active");

    // First-token completion includes commands, aliases, vars, and natives.
    const auto fi = e.complete("fi");
    CHECK(std::find(fi.begin(), fi.end(), "filter") != fi.end());
    CHECK(std::find(fi.begin(), fi.end(), "find") != fi.end());
    const auto my = e.complete("my");
    CHECK(std::find(my.begin(), my.end(), "myalias") != my.end());
    CHECK(std::find(my.begin(), my.end(), "myvar") != my.end());

    // Filter subcommand + dynamic log tag completion.
    const auto flt = e.complete("filter ");
    CHECK(std::find(flt.begin(), flt.end(), "warn") != flt.end());
    CHECK(std::find(flt.begin(), flt.end(), "--exact") != flt.end());
    CHECK(std::find(flt.begin(), flt.end(), "vise-luau") != flt.end());
    CHECK(std::find(flt.begin(), flt.end(), "vfs") != flt.end());

    // Reload plugin target completion.
    const auto rel = e.complete("reload vise-");
    CHECK(std::find(rel.begin(), rel.end(), "vise-menu.asi") != rel.end());
    CHECK(std::find(rel.begin(), rel.end(), "vise-vfs.asi") != rel.end());

    // Alias-aware flag completion (`pkg` -> `packages`).
    const auto pkg_flags = e.complete("pkg --p");
    CHECK(!pkg_flags.empty() && pkg_flags.front() == "--plugins");

    // Eval helper completion.
    const auto ev = e.complete("eval vise.s");
    CHECK(std::find(ev.begin(), ev.end(), "vise.services") != ev.end());
    CHECK(std::find(ev.begin(), ev.end(), "vise.state") != ev.end());

    // Multi-token forward + reverse Tab cycling preserves preceding tokens.
    Completion tab;
    std::string input = "packages --";
    tab.update(e, input);
    CHECK(tab.token_start == 9u);
    CHECK(tab.matches.size() >= 6u);
    tab.cycle(input, 1);
    const std::string first = input;
    CHECK(first.starts_with("packages --"));
    tab.cycle(input, 1);
    const std::string second = input;
    CHECK(second != first && second.starts_with("packages --"));
    tab.cycle(input, -1); // Shift+Tab returns to previous match.
    CHECK(input == first);
}

void liveFilterAndSearchTests()
{
    Engine e({});
    e.log(VISE_LOG_TRACE, "dx12: frame 1");
    e.log(VISE_LOG_DEBUG, "vise-luau: compiling main.luau");
    e.log(VISE_LOG_INFO, "vise-luau: loaded main.luau");
    e.log(VISE_LOG_WARN, "vise-luau: slow tick");
    e.log(VISE_LOG_ERROR, "[vfs] missing archive");
    e.log(VISE_LOG_ERROR, "dx12: device lost");

    const auto tags = e.known_tags();
    CHECK(std::find(tags.begin(), tags.end(), "dx12") != tags.end());
    CHECK(std::find(tags.begin(), tags.end(), "vise-luau") != tags.end());
    CHECK(std::find(tags.begin(), tags.end(), "vfs") != tags.end());

    // Level >= WARN hides TRACE/DEBUG/INFO logs.
    run(e, "filter warn");
    CHECK(contains(e, "[WARN] vise-luau: slow tick"));
    CHECK(contains(e, "[ERROR] [vfs] missing archive"));
    CHECK(!contains(e, "[INFO] vise-luau: loaded main.luau"));
    CHECK(!contains(e, "[DEBUG] vise-luau: compiling main.luau"));

    // Exact level match shows ONLY WARN logs.
    run(e, "filter --exact warn");
    CHECK(contains(e, "[WARN] vise-luau: slow tick"));
    CHECK(!contains(e, "[ERROR] [vfs] missing archive"));

    // Combined level + tag filter.
    run(e, "filter warn luau");
    CHECK(contains(e, "[WARN] vise-luau: slow tick"));
    CHECK(!contains(e, "[ERROR] [vfs] missing archive"));
    CHECK(!contains(e, "[INFO] vise-luau: loaded main.luau"));

    // Inverted tag filter excludes dx12 logs.
    run(e, "filter --invert dx12");
    CHECK(contains(e, "[ERROR] [vfs] missing archive"));
    CHECK(!contains(e, "dx12: device lost"));
    CHECK(!contains(e, "dx12: frame 1"));

    // Logs-only filter hides console command echo lines.
    run(e, "filter --logs error");
    const auto err_only = e.visible();
    CHECK(err_only.size() == 2u);
    CHECK(err_only[0].starts_with("[ERROR] "));
    CHECK(err_only[1].starts_with("[ERROR] "));

    // Clearing filter restores all hidden lines losslessly.
    run(e, "filter off");
    CHECK(contains(e, "[TRACE] dx12: frame 1"));
    CHECK(contains(e, "[INFO] vise-luau: loaded main.luau"));

    // Output search (case-insensitive & case-sensitive).
    const auto hits = e.find_in_output("MAIN.LUAU", false);
    CHECK(hits.size() == 2u);
    CHECK(e.find_in_output("MAIN.LUAU", true).empty());

    run(e, "search missing archive");
    CHECK(contains(e, "= search \"missing archive\": 1 match(es)"));
    CHECK(e.matches_search("[ERROR] [vfs] missing archive"));
    CHECK(!e.matches_search("[INFO] vise-luau: loaded main.luau"));

    // Live search filter mode narrows visible() until `search off`.
    run(e, "search --filter vise-luau");
    for (const auto& line : e.visible())
        CHECK(line.find("luau") != std::string::npos || line.find("LUAU") != std::string::npos);
    run(e, "search off");
    CHECK(!e.search().active());
    CHECK(contains(e, "[TRACE] dx12: frame 1"));
}

void diagnosticsAndBridgeTests()
{
    // PerfMonitor rolling window, p95, hitch counters, and reset.
    PerfMonitor perf;
    for (int i = 0; i < 10; ++i)
        perf.record_tick(0.010); // 10 ms
    perf.record_tick(0.020);     // 20 ms -> hitch (>16.67ms)
    perf.record_tick(0.040);     // 40 ms -> hitch + severe (>33.33ms)
    perf.record_drain_us(125);
    perf.record_hud_us(310);
    const auto snap = perf.snapshot();
    CHECK(snap.frames == 12u);
    CHECK(snap.hitches_16ms == 2u);
    CHECK(snap.severe_33ms == 1u);
    CHECK(snap.max_ms >= 39.9 && snap.max_ms <= 40.1);
    CHECK(snap.p95_ms >= 20.0);
    CHECK(snap.last_drain_us == 125u && snap.max_hud_us == 310u);
    const auto perf_lines = format_perf_report(snap, "--hitches", {"[WARN] perf hitch: luau 22ms"}, 99, "1.0.2.1");
    CHECK(!perf_lines.empty() && perf_lines.front().find("build=1.0.2.1") != std::string::npos);
    CHECK(std::any_of(perf_lines.begin(), perf_lines.end(),
                      [](const auto& l) { return l.find("perf hitch: luau 22ms") != std::string::npos; }));
    perf.reset();
    CHECK(perf.snapshot().frames == 0u);

    // Packages report with real active, disabled, and invalid packages.
    const auto dir = std::filesystem::temp_directory_path() /
                     ("vise-console-pkgs-" +
                      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup {
        std::filesystem::path dir;
        ~Cleanup() { std::error_code ec; std::filesystem::remove_all(dir, ec); }
    } const cleanup{dir};
    std::filesystem::create_directories(dir / "demo_pkg" / "scripts");
    std::filesystem::create_directories(dir / "demo_pkg" / "plugins");
    std::filesystem::create_directories(dir / ".disabled" / "off_pkg" / "scripts");
    std::filesystem::create_directories(dir / "bad_pkg");
    std::ofstream(dir / "demo_pkg" / "scripts" / "main.luau") << "return 1\n";
    std::ofstream(dir / "demo_pkg" / "plugins" / "demo.asi") << "MZ";
    std::ofstream(dir / "demo_pkg" / "vise.mod.json")
        << R"({"schema":"vise.mod.v1","id":"demo_pkg","name":"Demo Mod","version":"1.4.0","entry":"scripts/main.luau","plugins":["plugins/demo.asi"],"load_order":5})";
    std::ofstream(dir / ".disabled" / "off_pkg" / "scripts" / "main.luau") << "return 0\n";
    std::ofstream(dir / ".disabled" / "off_pkg" / "vise.mod.json")
        << R"({"schema":"vise.mod.v1","id":"off_pkg","version":"0.9.0","entry":"scripts/main.luau"})";
    std::ofstream(dir / "bad_pkg" / "vise.mod.json") << "{broken json";

    const auto pkg_all = format_packages_report(dir, "--all");
    CHECK(!pkg_all.empty() && pkg_all.front().find("1 active, 1 disabled, 1 invalid") != std::string::npos);
    CHECK(std::any_of(pkg_all.begin(), pkg_all.end(),
                      [](const auto& l) { return l.find("[active] demo_pkg v1.4.0") != std::string::npos; }));
    CHECK(std::any_of(pkg_all.begin(), pkg_all.end(),
                      [](const auto& l) { return l.find("[disabled] off_pkg v0.9.0") != std::string::npos; }));
    CHECK(std::any_of(pkg_all.begin(), pkg_all.end(),
                      [](const auto& l) { return l.find("[invalid] bad_pkg") != std::string::npos; }));
    const auto pkg_plugins = format_packages_report(dir, "--plugins");
    CHECK(std::any_of(pkg_plugins.begin(), pkg_plugins.end(),
                      [](const auto& l) { return l.find("demo_pkg -> plugins/demo.asi") != std::string::npos; }));

    // Luau dev bridge JSON formatters & event payload parsers.
    const auto eval_ok = format_luau_eval_json(
        R"({"ok":true,"result":{"hp":100},"prints":["hello"],"error":"","elapsed_ms":1.25})");
    CHECK(eval_ok.size() == 2u && eval_ok[0] == "[luau] hello");
    CHECK(eval_ok[1].find("= [luau] {hp=100} (1.25 ms)") != std::string::npos);
    const auto eval_err = format_luau_eval_json(
        R"({"ok":false,"result":null,"prints":[],"error":"syntax error","elapsed_ms":0.2})");
    CHECK(eval_err.size() == 1u && eval_err[0].find("! [luau] syntax error") != std::string::npos);

    const auto reload_ok = format_luau_reload_json(R"({"ok":true,"reloaded":3,"message":"watched dir"})");
    CHECK(reload_ok.size() == 1u && reload_ok[0].find("reloaded 3 script(s)") != std::string::npos);

    const auto scripts_all = format_luau_scripts_json(
        R"({"ok":true,"scripts":[{"name":"a.luau","path":"s/a.luau","active":true,"last_error":"","memory_bytes":2048},{"name":"b.luau","path":"s/b.luau","active":false,"last_error":"boom","memory_bytes":0}]})");
    CHECK(scripts_all.front().find("2 total, 1 active, 1 with errors") != std::string::npos);
    const auto scripts_err = format_luau_scripts_json(
        R"({"ok":true,"scripts":[{"name":"a.luau","path":"s/a.luau","active":true,"last_error":"","memory_bytes":2048},{"name":"b.luau","path":"s/b.luau","active":false,"last_error":"boom","memory_bytes":0}]})",
        "--errors");
    CHECK(scripts_err.size() == 2u && scripts_err[1].find("b.luau") != std::string::npos);

    const auto alias_ev = parse_register_alias_json(R"json({"name":"heal","command":"eval player.heal()"})json");
    CHECK(alias_ev.has_value() && alias_ev->first == "heal" && alias_ev->second == "eval player.heal()");
    CHECK(parse_console_print_payload(R"({"text":"from-mod"})") == "from-mod");
    CHECK(parse_console_print_payload(R"("quoted")") == "quoted");
    CHECK(parse_console_print_payload("plain text") == "plain text");
}

struct EventHost {
    vise_key_fn key{};
    vise_hud_fn hud{};
    vise_tick_fn tick{};
    struct Sub {
        std::string name;
        vise_event_fn fn{};
        void* user{};
        uint32_t id = 0;
    };
    std::vector<Sub> subs;
    std::vector<std::pair<std::string, std::string>> emitted;
    int unsubscribed = 0;
    std::string rendered;
    vise_host_api_v1 api{};
    vise_draw_api_v1 draw{};

    EventHost()
    {
        api.ctx = this;
        api.abi_major = 1;
        api.abi_minor = 12;
        api.size = sizeof(api);
        api.register_key = [](void* p, vise_key_fn fn, void*, vise_handle_t* h) {
            static_cast<EventHost*>(p)->key = fn;
            h->id = 1;
            return VISE_OK;
        };
        api.register_tick = [](void* p, vise_tick_fn fn, void*, vise_handle_t* h) {
            static_cast<EventHost*>(p)->tick = fn;
            h->id = 2;
            return VISE_OK;
        };
        api.register_hud = [](void* p, vise_hud_fn fn, void*, vise_handle_t* h) {
            static_cast<EventHost*>(p)->hud = fn;
            h->id = 3;
            return VISE_OK;
        };
        api.unregister_key = api.unregister_hud = api.unregister_tick = [](void*, vise_handle_t) {
            return VISE_OK;
        };
        api.invoke_native = [](void*, uint64_t, vise_native_ctx_v1*) { return VISE_OK; };
        api.query_capability = [](void*, vise_str_view_t name, int32_t* out) {
            const auto sv = vise::view(name);
            *out = (sv == "events" || sv == "host_info");
            return VISE_OK;
        };
        api.subscribe_event = [](void* p, vise_str_view_t name, vise_event_fn fn, void* user,
                                 vise_handle_t* h) {
            auto& self = *static_cast<EventHost*>(p);
            const uint32_t id = static_cast<uint32_t>(self.subs.size() + 10u);
            self.subs.push_back(Sub{std::string(vise::view(name)), fn, user, id});
            h->id = id;
            return VISE_OK;
        };
        api.unsubscribe_event = [](void* p, vise_handle_t) {
            ++static_cast<EventHost*>(p)->unsubscribed;
            return VISE_OK;
        };
        api.emit_event = [](void* p, vise_str_view_t name, vise_str_view_t payload, uint32_t) {
            static_cast<EventHost*>(p)->emitted.emplace_back(std::string(vise::view(name)),
                                                             std::string(vise::view(payload)));
            return VISE_OK;
        };
        draw.size = sizeof(draw);
        draw.ctx = this;
        draw.viewport_width = 1280;
        draw.viewport_height = 720;
        draw.draw_rect = [](void*, float, float, float, float, float, float, float, float, float) {};
        draw.draw_text = [](void* p, float, float, vise_str_view_t text, float, float, float, float,
                            float, int32_t) {
            static_cast<EventHost*>(p)->rendered += std::string(vise::view(text)) + "\n";
        };
    }

    void deliver(std::string_view name, std::string_view payload)
    {
        for (const auto& s : subs) {
            if (s.name == name)
                s.fn(s.user, vise::view(name), vise::view(payload));
        }
    }

    std::string screen()
    {
        rendered.clear();
        hud(nullptr, &draw);
        return rendered;
    }
};

void pluginEventBusTests()
{
    EventHost host;
    vise_plugin_info_v1 info{};
    CHECK(vise_plugin_init(&host.api, &info) == VISE_OK);
    CHECK(vise::view(info.version) == "1.4.0");
    CHECK(host.subs.size() == 4u);

    host.key(nullptr, 0xC0, 1, 0);
    host.deliver("vise.console.print", R"({"text":"hello from bus"})");
    host.deliver("vise.console.eval.result",
                 R"({"ok":true,"result":42,"prints":["step"],"error":"","elapsed_ms":0.5})");
    host.deliver("vise.console.register_alias", R"({"name":"ping","command":"hash pong"})");

    const auto screen = host.screen();
    CHECK(screen.find("hello from bus\n") != std::string::npos);
    CHECK(screen.find("[luau] step\n") != std::string::npos);
    CHECK(screen.find("= [luau] 42 (0.5 ms)\n") != std::string::npos);

#ifdef _WIN32
    auto type = [&](std::string_view line) {
        for (char c : line) {
            if (c == ' ')
                host.key(nullptr, VK_SPACE, 1, 0);
            else if (c >= 'a' && c <= 'z')
                host.key(nullptr, static_cast<uint32_t>(c - 'a' + 'A'), 1, 0);
            else if (c >= 'A' && c <= 'Z')
                host.key(nullptr, static_cast<uint32_t>(c), 1, VISE_KEY_MOD_SHIFT);
            else if (c >= '0' && c <= '9')
                host.key(nullptr, static_cast<uint32_t>(c), 1, 0);
        }
        host.key(nullptr, VK_RETURN, 1, 0);
    };
    type("ping");
    type("eval return 9");
    host.tick(nullptr, 0.016);
    const auto after = host.screen();
    CHECK(after.find("joaat=") != std::string::npos);
    CHECK(std::any_of(host.emitted.begin(), host.emitted.end(), [](const auto& ev) {
        return ev.first == "vise.console.eval" && ev.second.find("return 9") != std::string::npos;
    }));
#endif

    vise_plugin_shutdown(&host.api);
    CHECK(host.unsubscribed == 4);
}


} // namespace

int main(int argc, char** argv) try
{
    CHECK(argc == 2);
    viseBuiltinTests();
    catalogTests(argv[1]);
    argumentTests();
    variableTests(argv[1]);
    bufferTests();
    pluginTests();
    engineLogTests();
    hostLogTests();
    fileLogTests();
    historyPersistenceTests();
    aliasAndParserTests();
    smartAutocompleteTests(argv[1]);
    liveFilterAndSearchTests();
    diagnosticsAndBridgeTests();
    pluginEventBusTests();
    std::cout << "Console tests passed\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
