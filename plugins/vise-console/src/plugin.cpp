#include "console_diagnostics.hpp"
#include "console_engine.hpp"
#include "log_file.hpp"

#include <vise/core_runtime.h>
#include <vise/mod_package.hpp>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <iomanip>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace {
namespace fs = std::filesystem;
using vise::console::Diagnostics;
using vise::console::Engine;
using vise::console::LogFile;
using vise::console::PerfMonitor;

using LuauDevEvalFn = vise_status_t(VISE_CALL*)(const char* code, size_t code_len,
                                                uint32_t timeout_ms, char* out_json,
                                                size_t out_cap, size_t* out_len);
using LuauDevListScriptsFn = vise_status_t(VISE_CALL*)(char* out_json, size_t out_cap,
                                                       size_t* out_len);
using LuauDevReloadFn = vise_status_t(VISE_CALL*)(char* out_json, size_t out_cap,
                                                  size_t* out_len);

constexpr size_t kMaxEvalQueue = 8;
constexpr size_t kMaxLuauResponseBytes = 512u * 1024u;

struct Settings {
    uint32_t toggle = 0xC0;
    bool log = true;
    bool show_log = true;
    bool persist_history = true;
    size_t lines = 256;
    size_t history_lines = 128;
    std::vector<std::pair<std::string, std::string>> aliases;
};

std::string lowerAscii(std::string_view text)
{
    std::string out(text);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::string_view trimSv(std::string_view s)
{
    const auto start = s.find_first_not_of(" \t\r\n");
    return start == std::string_view::npos
               ? std::string_view{}
               : s.substr(start, s.find_last_not_of(" \t\r\n") - start + 1);
}

bool enabled(const std::string& value)
{
    const auto v = lowerAscii(value);
    return v != "0" && v != "false" && v != "off";
}

fs::path pathFromView(vise_str_view_t view)
{
    const auto sv = vise::view(view);
    if (sv.empty())
        return {};
    const auto* begin = reinterpret_cast<const char8_t*>(sv.data());
    return fs::path(std::u8string(begin, begin + sv.size()));
}

fs::path pluginDirectory()
{
#ifdef _WIN32
    HMODULE self{};
    static const char marker = 0;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, &marker, &self)) {
        wchar_t path[32768]{};
        const auto n = GetModuleFileNameW(self, path, static_cast<DWORD>(std::size(path)));
        if (n && n < std::size(path))
            return fs::path(path).parent_path();
    }
#endif
    return fs::current_path() / "plugins";
}

Settings settings(const fs::path& file)
{
    Settings config;
    std::ifstream input(file);
    std::string section;
    for (std::string raw; std::getline(input, raw);) {
        const auto cut = raw.find_first_of(";#");
        const auto line = trimSv(cut == std::string::npos ? std::string_view(raw)
                                                          : std::string_view(raw).substr(0, cut));
        if (line.empty())
            continue;
        if (line.size() >= 2 && line.front() == '[' && line.back() == ']') {
            section = lowerAscii(trimSv(line.substr(1, line.size() - 2)));
            continue;
        }
        const auto pos = line.find('=');
        if (pos == std::string_view::npos)
            continue;
        const auto key_sv = trimSv(line.substr(0, pos));
        const auto val_sv = trimSv(line.substr(pos + 1));
        if (section == "aliases") {
            if (!key_sv.empty() && !val_sv.empty())
                config.aliases.emplace_back(std::string(key_sv), std::string(val_sv));
            continue;
        }
        if (lowerAscii(key_sv).starts_with("alias.")) {
            const auto alias_name = key_sv.substr(6);
            if (!alias_name.empty() && !val_sv.empty())
                config.aliases.emplace_back(std::string(alias_name), std::string(val_sv));
            continue;
        }
        std::string key(key_sv);
        std::string value(val_sv);
        std::erase_if(key, [](char c) { return c == ' ' || c == '\t' || c == '\r'; });
        std::erase_if(value, [](char c) { return c == ' ' || c == '\t' || c == '\r'; });
        if (key == "log_calls") {
            config.log = enabled(value);
            continue;
        }
        if (key == "show_log") {
            config.show_log = enabled(value);
            continue;
        }
        if (key == "persist_history") {
            config.persist_history = enabled(value);
            continue;
        }
        try {
            size_t end = 0;
            const auto n = std::stoul(value, &end, 0);
            if (!n || end != value.size())
                continue;
            if (key == "toggle_vk" && n <= 255)
                config.toggle = static_cast<uint32_t>(n);
            if (key == "max_output_lines")
                config.lines = n;
            if (key == "max_history_lines")
                config.history_lines = n;
        } catch (const std::exception&) {
            // Ignore malformed settings independently.
        }
    }
    return config;
}

#ifdef _WIN32
bool guardedCopy(void* dest, const void* src, size_t count)
{
#ifdef _MSC_VER
    __try {
        std::memcpy(dest, src, count);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
#else
    SIZE_T copied = 0;
    return ReadProcessMemory(GetCurrentProcess(), src, dest, count, &copied) && copied == count;
#endif
}

bool readMemory(uint64_t address, std::span<uint8_t> bytes)
{
    while (!bytes.empty()) {
        MEMORY_BASIC_INFORMATION region{};
        auto src = reinterpret_cast<const void*>(address);
        if (!VirtualQuery(src, &region, sizeof(region)) || region.State != MEM_COMMIT ||
            (region.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0)
            return false;
        constexpr DWORD readable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                                   PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
        if (!(region.Protect & readable))
            return false;
        const size_t offset = static_cast<size_t>(address - reinterpret_cast<uintptr_t>(region.BaseAddress));
        if (offset >= region.RegionSize)
            return false;
        const size_t n = std::min(bytes.size(), region.RegionSize - offset);
        if (!guardedCopy(bytes.data(), src, n))
            return false;
        bytes = bytes.subspan(n);
        address += n;
    }
    return true;
}

uint64_t moduleBase(const std::string& name)
{
    return reinterpret_cast<uintptr_t>(GetModuleHandleA(name == "module" ? nullptr : name.c_str()));
}

template <class Fn>
Fn resolveExport(const wchar_t* module_name, const char* export_name)
{
    if (HMODULE mod = ::GetModuleHandleW(module_name))
        return reinterpret_cast<Fn>(::GetProcAddress(mod, export_name));
    return nullptr;
}

bool isPluginModuleLoaded(const fs::path& filename)
{
    return ::GetModuleHandleW(filename.c_str()) != nullptr;
}

char translate(uint32_t vk, bool shift)
{
    if (vk >= 'A' && vk <= 'Z')
        return static_cast<char>(vk + (shift ? 0 : 32));
    if (vk >= '0' && vk <= '9')
        return shift ? ")!@#$%^&*("[vk - '0'] : static_cast<char>(vk);
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9)
        return static_cast<char>('0' + vk - VK_NUMPAD0);
    if (vk == VK_SPACE)
        return ' ';
    if (vk >= VK_OEM_1 && vk <= VK_OEM_3)
        return (shift ? ":+<_>?~" : ";=,-./`")[vk - VK_OEM_1];
    if (vk >= VK_OEM_4 && vk <= VK_OEM_7)
        return (shift ? "{|}\"" : "[\\]'")[vk - VK_OEM_4];
    return 0;
}
#else
constexpr std::nullptr_t readMemory = nullptr;
constexpr std::nullptr_t moduleBase = nullptr;

template <class Fn>
Fn resolveExport(const wchar_t*, const char*)
{
    return nullptr;
}

bool isPluginModuleLoaded(const fs::path&)
{
    return false;
}
#endif

template <class Call>
bool callDynamicJson(Call&& fn, std::string& out_json, vise_status_t& out_status)
{
    size_t cap = 16u * 1024u;
    for (int attempt = 0; attempt < 3; ++attempt) {
        std::string buf(cap, '\0');
        size_t written = 0;
        out_status = fn(buf.data(), buf.size(), &written);
        if (out_status == VISE_OK) {
            buf.resize(std::min(written, buf.size()));
            out_json = std::move(buf);
            return true;
        }
        if (out_status == VISE_ERR_OUT_OF_MEMORY && written > cap && written <= kMaxLuauResponseBytes) {
            cap = std::min(written + 1024u, kMaxLuauResponseBytes);
            continue;
        }
        return false;
    }
    return false;
}

const char* coreStateName(int32_t state)
{
    switch (state) {
    case VISE_CORE_STOPPED: return "stopped";
    case VISE_CORE_WAITING_FOR_IMAGE: return "waiting_for_image";
    case VISE_CORE_ACTIVE: return "active";
    case VISE_CORE_FAILED: return "failed";
    default: return "unknown";
    }
}

struct State {
    vise::Host host;
    vise_handle_t tick{}, hud{}, key{};
    vise_handle_t ev_print{}, ev_eval_result{}, ev_reg_alias{}, ev_vfs_state{};
    Settings config;
    fs::path runner_root;
    fs::path plugins_dir;
    fs::path packages_dir;
    fs::path profiles_dir;
    Engine engine;
    PerfMonitor perf;
    std::mutex editor;
    bool open = false;
    std::string input;
    vise::console::Completion completion;
    uint64_t log_sequence = 0;
    bool host_log = false;
    std::optional<LogFile> log_file;
    double log_poll = 0;

    // Dedicated worker for blocking `vise_luau_dev_eval` calls so we never stall the script tick thread.
    struct EvalJob {
        std::string code;
        uint32_t timeout_ms = 2000u;
    };
    std::mutex eval_mutex;
    std::condition_variable eval_cv;
    std::deque<EvalJob> eval_queue;
    bool eval_stop = false;
    std::thread eval_thread;

    State(vise::Host api, Settings prefs, fs::path plugin_dir)
        : host(api), config(std::move(prefs)),
          runner_root(plugin_dir.parent_path()),
          plugins_dir(std::move(plugin_dir)),
          packages_dir(runner_root / "packages"),
          profiles_dir(runner_root / "profiles"),
          engine([api](uint64_t hash, vise::NativeCall& args) {
              return api.invoke_native(hash, args);
          }, readMemory, moduleBase, config.lines)
    {
        engine.show_log(config.show_log);
        engine.set_history_limit(config.history_lines);
        for (const auto& [name, cmd] : config.aliases)
            (void)engine.register_alias(name, cmd);

        vise_host_info_v1 hinfo{};
        hinfo.size = sizeof(hinfo);
        if (host.host_info(&hinfo) == VISE_OK) {
            if (auto p = pathFromView(hinfo.runner_root); !p.empty())
                runner_root = std::move(p);
            if (auto p = pathFromView(hinfo.plugins_dir); !p.empty())
                plugins_dir = std::move(p);
            if (auto p = pathFromView(hinfo.packages_dir); !p.empty())
                packages_dir = std::move(p);
            if (auto p = pathFromView(hinfo.profiles_dir); !p.empty())
                profiles_dir = std::move(p);
        }

        wireDiagnostics();
    }

    ~State()
    {
        stopEvalWorker();
    }

    void stopEvalWorker()
    {
        {
            std::lock_guard lock(eval_mutex);
            eval_stop = true;
            eval_queue.clear();
        }
        eval_cv.notify_all();
        if (eval_thread.joinable())
            eval_thread.join();
    }

    void enqueueLuauEval(std::string code, uint32_t timeout_ms)
    {
        std::lock_guard lock(eval_mutex);
        if (eval_stop)
            return;
        if (!eval_thread.joinable()) {
            eval_thread = std::thread([this] { evalWorkerLoop(); });
        }
        if (eval_queue.size() >= kMaxEvalQueue) {
            engine.post_line("! [luau] eval queue full; wait for pending snippet");
            return;
        }
        eval_queue.push_back(EvalJob{std::move(code), timeout_ms});
        eval_cv.notify_one();
    }

    void evalWorkerLoop()
    {
        for (;;) {
            EvalJob job;
            {
                std::unique_lock lock(eval_mutex);
                eval_cv.wait(lock, [this] { return eval_stop || !eval_queue.empty(); });
                if (eval_stop)
                    return;
                job = std::move(eval_queue.front());
                eval_queue.pop_front();
            }
            const auto fn = resolveExport<LuauDevEvalFn>(L"vise-luau.asi", "vise_luau_dev_eval");
            if (!fn) {
                engine.post_line("! [luau] vise-luau.asi no longer loaded");
                continue;
            }
            std::string json;
            vise_status_t status = VISE_OK;
            const bool ok = callDynamicJson(
                [&](char* buf, size_t cap, size_t* out_len) {
                    return fn(job.code.data(), job.code.size(), job.timeout_ms, buf, cap, out_len);
                },
                json, status);
            if (!ok) {
                engine.post_line(std::string("! [luau] eval failed: ") + vise_status_name(status));
                continue;
            }
            for (auto& line : vise::console::format_luau_eval_json(json))
                engine.post_line(std::move(line));
        }
    }

    std::vector<std::string> discoverPluginNames() const
    {
        std::set<std::string> names;
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator(plugins_dir, ec)) {
            if (!entry.is_regular_file(ec))
                continue;
            const auto ext = lowerAscii(entry.path().extension().string());
            if (ext == ".asi" || ext == ".so") {
                names.insert(entry.path().filename().string());
                names.insert(entry.path().stem().string());
            }
        }
        const auto scan = vise::mod_package::scan_packages(packages_dir);
        for (const auto& decl : vise::mod_package::declared_package_plugins(scan)) {
            names.insert(decl.filename);
            names.insert(fs::path(decl.filename).stem().string());
        }
        return {names.begin(), names.end()};
    }

    std::vector<std::string> runPluginsCommand(std::string_view args) const
    {
        bool show_all = false;
        bool reloadable_only = false;
        bool verbose = false;
        {
            std::istringstream iss{std::string(args)};
            for (std::string tok; iss >> tok;) {
                const auto f = lowerAscii(tok);
                if (f == "--all" || f == "-a")
                    show_all = true;
                else if (f == "--reloadable")
                    reloadable_only = true;
                else if (f == "--verbose" || f == "-v")
                    verbose = true;
                else
                    return {"! plugins [--all|--reloadable|--verbose]"};
            }
        }

        std::vector<std::string> lines;
        using GetStatusFn = int(VISE_CALL*)(vise_core_status_info_t*);
        using GetReloadableFn = uint32_t(VISE_CALL*)(void);

        std::string summary = "= plugins:";
        if (auto get_status = resolveExport<GetStatusFn>(L"vise_core.dll", "vise_core_get_status")) {
            vise_core_status_info_t st{};
            st.size = sizeof(st);
            if (get_status(&st)) {
                summary += " loaded=" + std::to_string(st.loaded_plugins) +
                           " failed=" + std::to_string(st.failed_plugins) +
                           " state=" + coreStateName(st.state);
            }
        }
        if (auto get_rel = resolveExport<GetReloadableFn>(L"vise_core.dll",
                                                          "vise_core_get_reloadable_plugin_count")) {
            summary += " reloadable=" + std::to_string(get_rel());
        }
        lines.push_back(std::move(summary));
        if (verbose)
            lines.push_back("  dir: " + vise::mod_package::detail::path_to_utf8(plugins_dir));

        struct Entry {
            std::string name;
            std::string source;
            bool loaded = false;
            bool disabled = false;
        };
        std::vector<Entry> found;
        std::error_code ec;
        for (const auto& item : fs::directory_iterator(plugins_dir, ec)) {
            if (!item.is_regular_file(ec))
                continue;
            const auto ext = lowerAscii(item.path().extension().string());
            if (ext != ".asi" && ext != ".so")
                continue;
            const auto fname = item.path().filename();
            found.push_back(Entry{fname.string(), "plugins/", isPluginModuleLoaded(fname), false});
        }
        if (show_all) {
            ec.clear();
            for (const auto& item : fs::directory_iterator(plugins_dir / ".disabled", ec)) {
                if (!item.is_regular_file(ec))
                    continue;
                const auto ext = lowerAscii(item.path().extension().string());
                if (ext != ".asi" && ext != ".so")
                    continue;
                found.push_back(Entry{item.path().filename().string(), "plugins/.disabled/", false, true});
            }
        }
        const auto scan = vise::mod_package::scan_packages(packages_dir);
        for (const auto& decl : vise::mod_package::declared_package_plugins(scan)) {
            const bool loaded = isPluginModuleLoaded(fs::path(decl.filename));
            found.push_back(Entry{decl.filename, "package:" + decl.package_id, loaded, false});
        }

        std::sort(found.begin(), found.end(), [](const Entry& a, const Entry& b) {
            return lowerAscii(a.name) < lowerAscii(b.name);
        });
        for (const auto& e : found) {
            if (reloadable_only && (e.disabled || !e.loaded))
                continue;
            const char* tag = e.disabled ? "disabled" : (e.loaded ? "loaded" : "disk");
            lines.push_back("  [" + std::string(tag) + "] " + e.name + "  (" + e.source + ")");
        }
        if (found.empty())
            lines.push_back("  (no plugin binaries discovered)");
        return lines;
    }

    std::vector<std::string> runPerfCommand(std::string_view args)
    {
        const auto trimmed = trimSv(args);
        if (lowerAscii(trimmed) == "--reset") {
            perf.reset();
            return {"= perf counters reset"};
        }
        uint64_t core_ticks = 0;
        using GetStatusFn = int(VISE_CALL*)(vise_core_status_info_t*);
        if (auto get_status = resolveExport<GetStatusFn>(L"vise_core.dll", "vise_core_get_status")) {
            vise_core_status_info_t st{};
            st.size = sizeof(st);
            if (get_status(&st) && st.size >= offsetof(vise_core_status_info_t, tick_count) + sizeof(st.tick_count))
                core_ticks = st.tick_count;
        }
        std::string build;
        vise_target_image_info_v1 img{};
        img.size = sizeof(img);
        if (host.target_image(&img) == VISE_OK)
            build = std::string(vise::view(img.build));

        return vise::console::format_perf_report(perf.snapshot(), trimmed, engine.recent_hitch_logs(),
                                                 core_ticks, build);
    }

    std::vector<std::string> runReloadCommand(std::string_view args)
    {
        const auto target = trimSv(args);
        const auto k = lowerAscii(target);
        std::vector<std::string> out;

        auto trigger_luau = [&]() {
            if (auto fn = resolveExport<LuauDevReloadFn>(L"vise-luau.asi", "vise_luau_dev_reload")) {
                std::string json;
                vise_status_t st = VISE_OK;
                if (callDynamicJson(fn, json, st)) {
                    for (auto& line : vise::console::format_luau_reload_json(json))
                        out.push_back(std::move(line));
                } else {
                    out.push_back(std::string("! [luau] reload failed: ") + vise_status_name(st));
                }
                return true;
            }
            if (host.has_events()) {
                const auto st = host.emit_event("vise.console.reload", "{\"target\":\"luau\"}",
                                                VISE_EVENT_EMIT_DEFERRED);
                if (st == VISE_OK) {
                    out.push_back("= reload: emitted vise.console.reload event");
                    return true;
                }
            }
            return false;
        };

        auto trigger_core = [&](const char* name_or_null) {
            using ReloadPluginFn = int(VISE_CALL*)(const char*);
            if (auto fn = resolveExport<ReloadPluginFn>(L"vise_core.dll", "vise_core_reload_plugin")) {
                const int queued = fn(name_or_null);
                if (queued) {
                    out.push_back(std::string("= queued plugin reload: ") +
                                  (name_or_null ? name_or_null : "all eligible plugins"));
                } else {
                    out.push_back(std::string("! plugin reload rejected: ") +
                                  (name_or_null ? name_or_null : "all"));
                }
                return true;
            }
            return false;
        };

        if (k.empty() || k == "luau" || k == "scripts") {
            if (!trigger_luau())
                out.push_back("! reload: vise-luau.asi not loaded and event bus unavailable");
            return out;
        }
        if (k == "plugins") {
            if (!trigger_core(nullptr))
                out.push_back("! reload: vise_core.dll reload export unavailable");
            return out;
        }
        if (k == "all") {
            const bool a = trigger_luau();
            const bool b = trigger_core(nullptr);
            if (!a && !b)
                out.push_back("! reload: neither vise-luau.asi nor vise_core.dll reload is available");
            return out;
        }
        const std::string name(target);
        if (!trigger_core(name.c_str()))
            out.push_back("! reload: vise_core.dll reload export unavailable for '" + name + "'");
        return out;
    }

    std::vector<std::string> runScriptsCommand(std::string_view args) const
    {
        auto fn = resolveExport<LuauDevListScriptsFn>(L"vise-luau.asi", "vise_luau_dev_list_scripts");
        if (!fn)
            return {"! scripts: vise-luau.asi is not loaded"};
        std::string json;
        vise_status_t st = VISE_OK;
        if (!callDynamicJson(fn, json, st))
            return {std::string("! scripts: query failed (") + vise_status_name(st) + ")"};
        return vise::console::format_luau_scripts_json(json, args);
    }

    std::vector<std::string> runEvalCommand(std::string_view code, uint32_t timeout_ms)
    {
        if (resolveExport<LuauDevEvalFn>(L"vise-luau.asi", "vise_luau_dev_eval")) {
            enqueueLuauEval(std::string(code), timeout_ms);
            return {"= [luau] eval queued (" + std::to_string(timeout_ms) + " ms timeout)..."};
        }
        if (host.has_events()) {
            const std::string payload =
                "{\"code\":\"" + vise::console::json_escape(code) +
                "\",\"timeout_ms\":" + std::to_string(timeout_ms) + "}";
            const auto st = host.emit_event("vise.console.eval", payload, VISE_EVENT_EMIT_DEFERRED);
            if (st == VISE_OK)
                return {"= [luau] emitted vise.console.eval on host event bus"};
            return {std::string("! [luau] event bus eval failed: ") + vise_status_name(st)};
        }
        return {"! [luau] eval unavailable (vise-luau.asi not loaded and event bus unavailable)"};
    }

    std::vector<std::string> runStatusCommand() const
    {
        std::vector<std::string> lines;
        const auto* raw = host.get();
        std::string abi = raw ? ("v" + std::to_string(raw->abi_major) + "." + std::to_string(raw->abi_minor))
                              : "unknown";
        std::string host_ver;
        std::string features;
        vise_host_info_v1 hinfo{};
        hinfo.size = sizeof(hinfo);
        if (host.host_info(&hinfo) == VISE_OK) {
            host_ver = std::string(vise::view(hinfo.version));
            for (size_t i = 0; i < hinfo.feature_count && hinfo.features; ++i) {
                if (!features.empty())
                    features += ",";
                features += vise::view(hinfo.features[i]);
            }
        }
        std::string header = "= status: vise-console 1.4.0  host_abi=" + abi;
        if (!host_ver.empty())
            header += "  vise=" + host_ver;
        if (!features.empty())
            header += "  features=[" + features + "]";
        lines.push_back(std::move(header));

        vise_target_image_info_v1 img{};
        img.size = sizeof(img);
        if (host.target_image(&img) == VISE_OK) {
            std::ostringstream os;
            os << "  target: build=" << vise::view(img.build) << " base=0x" << std::uppercase
               << std::hex << img.base_address << std::dec << " size=" << img.image_size;
            lines.push_back(os.str());
        }

        std::string caps;
        for (const char* cap : {"natives", "events", "log_read", "host_info", "overlay_draw", "keyboard", "hooks"}) {
            if (host.has_capability(cap)) {
                if (!caps.empty())
                    caps += " ";
                caps += cap;
            }
        }
        const bool luau_ready = resolveExport<LuauDevEvalFn>(L"vise-luau.asi", "vise_luau_dev_eval") != nullptr;
        lines.push_back("  caps: " + (caps.empty() ? std::string("(none reported)") : caps) +
                        "  luau_eval=" + (luau_ready ? "direct" : (host.has_events() ? "event-bus" : "unavailable")));
        return lines;
    }

    void wireDiagnostics()
    {
        Diagnostics diag{};
        diag.packages = [this](std::string_view args) {
            return vise::console::format_packages_report(packages_dir, args);
        };
        diag.plugins = [this](std::string_view args) { return runPluginsCommand(args); };
        diag.perf = [this](std::string_view args) { return runPerfCommand(args); };
        diag.reload = [this](std::string_view args) { return runReloadCommand(args); };
        diag.scripts = [this](std::string_view args) { return runScriptsCommand(args); };
        diag.eval_luau = [this](std::string_view code, uint32_t timeout_ms) {
            return runEvalCommand(code, timeout_ms);
        };
        diag.status = [this]() { return runStatusCommand(); };
        diag.emit_event = [this](std::string_view name, std::string_view payload) {
            return host.emit_event(name, payload, VISE_EVENT_EMIT_DEFERRED);
        };
        diag.complete_plugins = [this]() { return discoverPluginNames(); };
        engine.set_diagnostics(std::move(diag));
    }

    static void VISE_CALL onLogLine(void* user, uint64_t, vise_log_level_t level,
                                    vise_str_view_t message)
    {
        static_cast<Engine*>(user)->log(level, std::string_view(message.data, message.len));
    }

    static void VISE_CALL onPrintEvent(void* user, vise_str_view_t, vise_str_view_t payload) try
    {
        auto* self = static_cast<State*>(user);
        auto line = vise::console::parse_console_print_payload(vise::view(payload));
        if (!line.empty())
            self->engine.post_line(std::move(line));
    } catch (...) {}

    static void VISE_CALL onEvalResultEvent(void* user, vise_str_view_t, vise_str_view_t payload) try
    {
        auto* self = static_cast<State*>(user);
        for (auto& line : vise::console::format_luau_eval_json(vise::view(payload)))
            self->engine.post_line(std::move(line));
    } catch (...) {}

    static void VISE_CALL onRegisterAliasEvent(void* user, vise_str_view_t, vise_str_view_t payload) try
    {
        auto* self = static_cast<State*>(user);
        if (auto parsed = vise::console::parse_register_alias_json(vise::view(payload)))
            (void)self->engine.register_alias(std::move(parsed->first), std::move(parsed->second));
    } catch (...) {}

    static void VISE_CALL onVfsStateEvent(void* user, vise_str_view_t, vise_str_view_t payload) try
    {
        auto* self = static_cast<State*>(user);
        (void)self->engine.ingest_vfs_state_json(vise::view(payload));
    } catch (...) {}

    void registerEventSubscriptions()
    {
        if (!host.has_events())
            return;
        (void)host.subscribe_event("vise.console.print", onPrintEvent, this, &ev_print);
        (void)host.subscribe_event("vise.console.eval.result", onEvalResultEvent, this, &ev_eval_result);
        (void)host.subscribe_event("vise.console.register_alias", onRegisterAliasEvent, this, &ev_reg_alias);
        (void)host.subscribe_event("vise.vfs.state", onVfsStateEvent, this, &ev_vfs_state);
    }

    // Script thread only. Lines are read while hidden so "log on" starts from now.
    void pollLog(double dt)
    {
        if (host_log) {
            (void)host.read_log(log_sequence, onLogLine, &engine, &log_sequence);
        } else if (log_file && (log_poll += dt) >= 0.25) {
            log_poll = 0;
            log_file->poll([this](vise_log_level_t level, std::string_view text) {
                engine.log(level, text);
            });
        }
    }

    void edit(std::string text)
    {
        input = std::move(text);
        completion.update(engine, input);
    }

    void setOpen(bool next)
    {
        if (open == next)
            return;
        open = next;
#ifdef _WIN32
        using SetCaptureFn = void(VISE_CALL*)(int);
        if (auto fn = resolveExport<SetCaptureFn>(L"vise_core.dll", "vise_core_set_input_capture"))
            fn(open ? 1 : 0);
#endif
    }

    void unregister()
    {
        {
            std::lock_guard lock(editor);
            setOpen(false);
        }
        stopEvalWorker();
        engine.flush_history();
        if (ev_vfs_state.id)
            host.unsubscribe_event(ev_vfs_state);
        if (ev_reg_alias.id)
            host.unsubscribe_event(ev_reg_alias);
        if (ev_eval_result.id)
            host.unsubscribe_event(ev_eval_result);
        if (ev_print.id)
            host.unsubscribe_event(ev_print);
        if (key.id)
            host.unregister_key(key);
        if (hud.id)
            host.unregister_hud(hud);
        if (tick.id)
            host.unregister_tick(tick);
    }
};

std::mutex lifecycle;
std::shared_ptr<State> active;

std::shared_ptr<State> current()
{
    std::lock_guard lock(lifecycle);
    return active;
}

void disableGameControlsWhileOpen(const vise::Host& host)
{
    static constexpr uint64_t kDisableControlAction = 0xF863094301664992ULL;
    static constexpr std::string_view kControls[] = {
        "INPUT_MOVE_LR", "INPUT_MOVE_UD", "INPUT_MOVE_UP_ONLY", "INPUT_MOVE_DOWN_ONLY",
        "INPUT_MOVE_LEFT_ONLY", "INPUT_MOVE_RIGHT_ONLY", "INPUT_SPRINT", "INPUT_JUMP",
        "INPUT_DUCK", "INPUT_ENTER", "INPUT_VEH_EXIT", "INPUT_VEH_ACCELERATE",
        "INPUT_VEH_BRAKE", "INPUT_VEH_MOVE_LR", "INPUT_VEH_MOVE_UD", "INPUT_VEH_HANDBRAKE",
        "INPUT_VEH_HORN", "INPUT_VEH_ATTACK", "INPUT_VEH_AIM", "INPUT_ATTACK", "INPUT_AIM",
        "INPUT_RELOAD", "INPUT_COVER", "INPUT_MELEE_ATTACK_LIGHT", "INPUT_MELEE_ATTACK_HEAVY",
        "INPUT_PHONE", "INPUT_CELLPHONE_CANCEL", "INPUT_OPEN_WHEEL_MENU", "INPUT_CHARACTER_WHEEL",
        "INPUT_SELECT_WEAPON", "INPUT_NEXT_CAMERA", "INPUT_LOOK_BEHIND", "INPUT_CONTEXT",
        "INPUT_CONTEXT_Y", "INPUT_HUD_SPECIAL", "INPUT_SPECIAL_ABILITY",
        "INPUT_FRONTEND_PAUSE", "INPUT_FRONTEND_PAUSE_ALTERNATE", "INPUT_FRONTEND_UP",
        "INPUT_FRONTEND_DOWN", "INPUT_FRONTEND_LEFT", "INPUT_FRONTEND_RIGHT",
        "INPUT_FRONTEND_ACCEPT", "INPUT_FRONTEND_CANCEL", "INPUT_FRONTEND_X", "INPUT_FRONTEND_Y",
        "INPUT_GAME_MENU_UP", "INPUT_GAME_MENU_DOWN", "INPUT_GAME_MENU_LEFT", "INPUT_GAME_MENU_RIGHT",
        "INPUT_GAME_MENU_ACCEPT", "INPUT_GAME_MENU_CANCEL", "INPUT_GAME_MENU_OPTION",
        "INPUT_GAME_MENU_TAB_LEFT", "INPUT_GAME_MENU_TAB_RIGHT",
    };
    static const auto kHashes = [] {
        std::vector<uint32_t> out;
        out.reserve(std::size(kControls));
        for (const auto name : kControls) {
            uint32_t h = 0u;
            for (const char ch : name) {
                const auto c = static_cast<unsigned char>(ch >= 'A' && ch <= 'Z' ? (ch + 32) : ch);
                h += c;
                h += (h << 10);
                h ^= (h >> 6);
            }
            h += (h << 3);
            h ^= (h >> 11);
            h += (h << 15);
            out.push_back(h);
        }
        return out;
    }();
    for (const int32_t group : {0, 2}) {
        for (const uint32_t hash : kHashes) {
            vise::NativeCall args{};
            (void)args.push_i32(group);
            (void)args.push_u32(hash);
            (void)args.push_bool(true);
            (void)host.invoke_native(kDisableControlAction, args);
        }
    }
}

void VISE_CALL onTick(void*, double dt) try
{
    if (auto state = current()) {
        state->perf.record_tick(dt);
        state->pollLog(dt);
        bool is_open = false;
        {
            std::lock_guard lock(state->editor);
            is_open = state->open;
        }
        if (is_open)
            disableGameControlsWhileOpen(state->host);
        const auto t0 = std::chrono::steady_clock::now();
        state->engine.drain();
        const auto us = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - t0).count());
        state->perf.record_drain_us(us);
    }
} catch (...) {}

void VISE_CALL onKey(void*, uint32_t vk, int32_t down, uint32_t mods) try
{
    auto s = current();
    if (!down || !s)
        return;
    std::lock_guard lock(s->editor);
    if (vk == s->config.toggle) {
        if (!(mods & VISE_KEY_MOD_REPEAT))
            s->setOpen(!s->open);
        return;
    }
#ifdef _WIN32
    if (!s->open || (mods & VISE_KEY_MOD_ALT))
        return;
    if (mods & VISE_KEY_MOD_CTRL) {
        switch (vk) {
        case 'L': s->engine.clear_output(); break;
        case 'U': s->edit({}); break;
        case 'F': s->edit("search "); break;
        case VK_HOME: s->engine.scroll_to_top(); break;
        case VK_END: s->engine.scroll_to_bottom(); break;
        default: break;
        }
        return;
    }
    switch (vk) {
    case VK_ESCAPE: s->setOpen(false); break;
    case VK_RETURN:
        s->engine.submit(s->input);
        s->edit({});
        break;
    case VK_BACK:
        if (!s->input.empty())
            s->edit(s->input.substr(0, s->input.size() - 1));
        break;
    case VK_UP:
    case VK_DOWN: s->edit(s->engine.navigate(vk == VK_UP ? -1 : 1, s->input)); break;
    case VK_PRIOR:
    case VK_NEXT: s->engine.scroll(vk == VK_PRIOR ? 6 : -6); break;
    case VK_TAB:
        s->completion.cycle(s->input, (mods & VISE_KEY_MOD_SHIFT) ? -1 : 1);
        break;
    default:
        if (const char c = translate(vk, (mods & VISE_KEY_MOD_SHIFT) != 0); c && s->input.size() < 1024)
            s->edit(s->input + c);
    }
#endif
} catch (...) {}

void VISE_CALL onHud(void*, const vise_draw_api_v1* d) try
{
    auto s = current();
    if (!s || !d || d->size < sizeof(*d) || !d->draw_rect || !d->draw_text)
        return;
    const auto t0 = std::chrono::steady_clock::now();
    std::string input;
    std::vector<std::string> suggestions;
    size_t total_matches = 0;
    size_t active_match = 0;
    {
        std::lock_guard lock(s->editor);
        if (!s->open)
            return;
        input = s->input;
        const auto& matches = s->completion.matches;
        total_matches = matches.size();
        active_match = total_matches ? (s->completion.next % total_matches) : 0u;
        for (size_t i = 0; i < std::min<size_t>(6, matches.size()); ++i)
            suggestions.push_back(matches[(s->completion.next + i) % matches.size()]);
    }
    const float w = d->viewport_width, h = d->viewport_height * 0.44f;
    if (w < 180 || h < 90)
        return;
    struct Color { float r, g, b; };
    constexpr Color mint{0.29f, 0.93f, 0.8f}, white{0.91f, 0.94f, 1.0f};
    constexpr Color gray{0.63f, 0.71f, 0.84f}, red{1, 0.44f, 0.53f};
    constexpr Color amber{1, 0.78f, 0.38f}, blue{0.55f, 0.75f, 1}, dim{0.47f, 0.53f, 0.63f};
    auto color = [&](std::string_view line) {
        if (line.starts_with("[ERROR] ") || line.starts_with('!'))
            return red;
        if (line.starts_with("[WARN] "))
            return amber;
        if (line.starts_with("[INFO] ") || line.starts_with("[luau] "))
            return blue;
        if (line.starts_with("[DEBUG] ") || line.starts_with("[TRACE] "))
            return dim;
        return line.starts_with('>') ? gray : line.starts_with('=') ? mint : white;
    };
    auto text = [d](float x, float y, std::string_view str, Color c, int align = VISE_TEXT_ALIGN_LEFT) {
        d->draw_text(d->ctx, x, y, vise::view(str), 1.0f, c.r, c.g, c.b, 1, align);
    };
    auto width = [d](std::string_view str) {
        float x = static_cast<float>(str.size()) * 8, y = 0;
        if (d->measure_text)
            d->measure_text(d->ctx, vise::view(str), 1, &x, &y);
        return x;
    };
    d->draw_rect(d->ctx, 0, 0, w, h, .035f, .046f, .08f, .92f, 0);
    d->draw_rect(d->ctx, 0, 0, w, 32, .09f, .12f, .18f, .98f, 0);
    text(16, 8, "VISE 1.4  /  DEV CONSOLE", mint);

    const auto filter_state = s->engine.filter();
    const auto search_state = s->engine.search();
    std::string status_right = std::to_string(s->engine.catalog.size()) + " natives";
    if (filter_state.active())
        status_right = "filter:" + filter_state.describe() + "  |  " + status_right;
    if (search_state.active())
        status_right = "search:" + search_state.describe() + "  |  " + status_right;
    text(w - 16, 8, status_right, filter_state.active() ? amber : gray, VISE_TEXT_ALIGN_RIGHT);

    float y = h - 56;
    auto lines = s->engine.visible(static_cast<size_t>((h - 70) / 19));
    if (lines.empty()) {
        if (filter_state.active() || (search_state.active() && search_state.filter_mode))
            text(16, y, "No lines match active filter/search    /    Type 'filter off' or 'search off'", amber);
        else
            text(16, y, "Type help for commands    /    Tab completes    /    Ctrl+F search    /    Esc closes", gray);
    }
    for (auto it = lines.rbegin(); it != lines.rend(); ++it, y -= 19) {
        if (search_state.active() && s->engine.matches_search(*it))
            d->draw_rect(d->ctx, 8, y - 2, w - 16, 18, .20f, .32f, .28f, .45f, 3);
        text(16, y, *it, color(*it));
    }
    d->draw_rect(d->ctx, 0, h - 32, w, 32, .07f, .09f, .14f, 1, 0);
    d->draw_rect(d->ctx, 0, h - 2, w, 2, mint.r, mint.g, mint.b, 1, 0);
    text(16, h - 25, ">", mint);
    std::string_view tail(input);
    while (!tail.empty() && width(tail) > w - 52)
        tail.remove_prefix(std::min<size_t>(8, tail.size()));
    text(34, h - 25, tail, white);
    using namespace std::chrono;
    if (duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count() % 1000 < 550)
        d->draw_rect(d->ctx, 36 + width(tail), h - 24, 2, 15, mint.r, mint.g, mint.b, 1, 0);
    if (!suggestions.empty()) {
        const float left = std::max(8.f, w - 500);
        const float box_h = 20.f * static_cast<float>(suggestions.size()) + 12.f;
        y = h - 34.f - box_h;
        d->draw_rect(d->ctx, left, y, w - left - 8, box_h, .10f, .14f, .21f, .98f, 5);
        float row_y = y + 6.f;
        for (const auto& match : suggestions) {
            text(left + 10, row_y, match, &match == &suggestions.front() ? mint : white);
            row_y += 20;
        }
        if (total_matches > 1) {
            const std::string badge = std::to_string(active_match + 1u) + "/" + std::to_string(total_matches);
            text(w - 18, y + 6.f, badge, gray, VISE_TEXT_ALIGN_RIGHT);
        }
    }
    const auto us = static_cast<uint64_t>(
        duration_cast<microseconds>(steady_clock::now() - t0).count());
    s->perf.record_hud_us(us);
} catch (...) {}
} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) try
{
    if (!host || host->size < offsetof(vise_host_api_v1, register_pause_entry) ||
        host->abi_major != 1 || host->abi_minor < 4)
        return VISE_ERR_ABI_MISMATCH;
    if (!host->unregister_tick || !host->unregister_key || !host->unregister_hud)
        return VISE_ERR_NOT_SUPPORTED;
    if (auto status = vise::fill_info(info, "vise-console", "1.4.0", "VISE"); status != VISE_OK)
        return status;
    info->abi_minor = 4;
    const auto dir = pluginDirectory();
    const vise::Host api(host);
    auto s = std::make_shared<State>(api, settings(dir / "vise-console.ini"), dir);
    if (!s->engine.catalog.load(s->profiles_dir / "1.0.2.1.json"))
        api.log(VISE_LOG_WARN, "vise-console: missing native map, raw hashes available");
    if (s->config.log && !s->engine.open_log(s->runner_root / "vise_console.log"))
        api.log(VISE_LOG_WARN, "vise-console: cannot open vise_console.log");
    if (s->config.persist_history)
        (void)s->engine.bind_history_file(s->runner_root / "vise_console_history.txt");
    s->host_log = api.has_capability("log_read");
    if (!s->host_log)
        s->log_file.emplace(s->runner_root / "vise.log");
    {
        std::lock_guard lock(lifecycle);
        if (active)
            return VISE_ERR_ALREADY_REGISTERED;
        active = s;
    }
    auto status = api.register_tick(onTick, nullptr, &s->tick);
    if (status == VISE_OK)
        status = api.register_hud(onHud, nullptr, &s->hud);
    if (status == VISE_OK)
        status = api.register_key(onKey, nullptr, &s->key);
    if (status != VISE_OK) {
        {
            std::lock_guard lock(lifecycle);
            active.reset();
        }
        s->unregister();
        return status;
    }
    s->registerEventSubscriptions();
    api.log(VISE_LOG_INFO, "vise-console 1.4.0 ready");
    return VISE_OK;
} catch (...) {
    return VISE_ERR_INTERNAL;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    std::shared_ptr<State> s;
    {
        std::lock_guard lock(lifecycle);
        if (!active || active->host.get() != host)
            return;
        s = std::move(active);
    }
    s->unregister();
}
