#include "../../scarlett_image.hpp"
#include "attach_retry.hpp"
#include "byte_ranges.hpp"
#include "fidevice_hook.hpp"
#include "package_labels.hpp"
#include "range_reads.hpp"
#include "runtime_shutdown.hpp"
#include "stream_hook.hpp"
#include "stream_index.hpp"
#include "stream_like.hpp"
#include "stream_textures.hpp"
#include "vfs_config.hpp"
#include "vfs_index.hpp"
#include "xml_patch_store.hpp"
#include "xml_preset_registry.hpp"

#include <vise.hpp>
#include <vise/game_ui.hpp>
#include <vise/mod_package.hpp>
#include <vise/text_labels.hpp>
#include <vise_startup_vfs.h>
#include <vise_table_merge_abi.h>
#include <vise_vfs_anim.h>

static vise_vfs::AnimStreamCatalog g_anim_catalog{};

namespace {

uint64_t VISE_CALL vfs_anim_catalog_generation(void) {
    return g_anim_catalog.generation();
}

size_t VISE_CALL vfs_anim_catalog_copy_json(char* out_buf, size_t out_cap) {
    return g_anim_catalog.copy_snapshot_json(out_buf, out_cap);
}

} // namespace

static const vise_vfs_anim_catalog_v1 g_anim_catalog_abi = {
    sizeof(vise_vfs_anim_catalog_v1),
    VISE_VFS_ANIM_CATALOG_ABI_MAJOR,
    VISE_VFS_ANIM_CATALOG_ABI_MINOR,
    &vfs_anim_catalog_generation,
    &vfs_anim_catalog_copy_json,
};

extern "C" VISE_PLUGIN_EXPORT const vise_vfs_anim_catalog_v1* VISE_CALL vise_vfs_get_anim_catalog_v1(void) {
    return &g_anim_catalog_abi;
}

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <Windows.h>
#  include "native_probe_1021.hpp"
#  include "../../runner_paths.hpp"
#  include <fstream>
#  include "../../runner_paths.hpp"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <thread>
#include <unordered_set>
#include <vector>

namespace {

// Optional vise-menu.asi C11 extension ABI v1.0 (matches sdk/examples/custom_menu_plugin.cpp)
constexpr uint16_t kMenuExtAbiMajor = 1u;

using vise_menu_ext_handle_t = uint64_t;
using vise_menu_action_fn = void (VISE_CALL *)(void* user);
using vise_menu_toggle_fn = void (VISE_CALL *)(void* user, int32_t enabled);

struct vise_menu_ext_v1 {
    uint32_t size;
    uint16_t abi_major;
    uint16_t abi_minor;

    vise_status_t (VISE_CALL *register_submenu)(
        const char* page_id,
        const char* title,
        const char* description,
        vise_menu_ext_handle_t* out_handle);

    vise_status_t (VISE_CALL *unregister_submenu)(
        vise_menu_ext_handle_t handle);

    vise_status_t (VISE_CALL *register_action)(
        const char* page_id,
        const char* label,
        const char* description,
        vise_menu_action_fn fn,
        void* user,
        vise_menu_ext_handle_t* out_handle);

    vise_status_t (VISE_CALL *register_toggle)(
        const char* page_id,
        const char* label,
        const char* description,
        int32_t initial_value,
        vise_menu_toggle_fn fn,
        void* user,
        vise_menu_ext_handle_t* out_handle);

    vise_status_t (VISE_CALL *unregister_item)(
        vise_menu_ext_handle_t handle);

    vise_status_t (VISE_CALL *set_toggle_state)(
        vise_menu_ext_handle_t handle,
        int32_t enabled);
};

using vise_menu_get_ext_v1_fn = const vise_menu_ext_v1* (VISE_CALL *)(void);

bool menu_ext_compatible(const vise_menu_ext_v1* ext) noexcept {
    return ext != nullptr &&
           ext->size >= sizeof(vise_menu_ext_v1) &&
           ext->abi_major == kMenuExtAbiMajor;
}

constexpr const char* kMenuPageId = "vise_vfs";

struct VfsRuntime;

// One vise-menu toggle. The binding outlives the callback because the menu
// holds the raw pointer until unregister_item.
struct PresetToggleBinding {
    VfsRuntime* rt = nullptr;
    std::string id;
    std::string label;
    std::string description;
    vise_menu_ext_handle_t handle = 0u;
};

// Dedupes tuning virtual paths and rewrites `<base_dir>/vise-vfs-paths.txt`.
// The mutex guards the set only. File I/O happens after the lock is released.
struct MetaPathTracer {
    static constexpr std::size_t kCap = 16384u;
    static constexpr auto kFlushInterval = std::chrono::seconds(5);

    std::mutex mu{};
    std::unordered_set<std::string> paths{};
    std::uint64_t generation = 0u;
    std::atomic<bool> dirty{false};
    std::filesystem::path output{};
    std::chrono::steady_clock::time_point last_flush{};

    void set_output(std::filesystem::path path) {
        std::lock_guard lock(mu);
        output = std::move(path);
    }

    void observe(const char* filename) {
        if (filename == nullptr || filename[0] == '\0') {
            return;
        }
        std::string key;
        if (!vise_vfs::normalize_vfs_path(filename, key) || !vise_vfs::is_meta_trace_path(key)) {
            return;
        }
        std::lock_guard lock(mu);
        if (paths.size() >= kCap && paths.find(key) == paths.end()) {
            return;
        }
        if (paths.insert(std::move(key)).second) {
            ++generation;
            dirty.store(true, std::memory_order_relaxed);
        }
    }

    void flush_if_due(bool force) {
        if (!dirty.load(std::memory_order_relaxed)) {
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        if (!force && last_flush.time_since_epoch().count() != 0 &&
            (now - last_flush) < kFlushInterval) {
            return;
        }
        if (flush_snapshot()) {
            last_flush = now;
        }
    }

private:
    bool flush_snapshot() {
        std::vector<std::string> lines;
        std::filesystem::path dest;
        std::uint64_t gen = 0u;
        {
            std::lock_guard lock(mu);
            if (!dirty.load(std::memory_order_relaxed) || output.empty()) {
                return false;
            }
            lines.assign(paths.begin(), paths.end());
            dest = output;
            gen = generation;
        }
        std::sort(lines.begin(), lines.end());
        std::filesystem::path tmp = dest;
        tmp += ".tmp";
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            if (!out.is_open()) {
                return false;
            }
            for (const std::string& line : lines) {
                out.write(line.data(), static_cast<std::streamsize>(line.size()));
                out.put('\n');
            }
            out.flush();
            if (!out.good()) {
                return false;
            }
        }
        std::error_code ec;
        std::filesystem::rename(tmp, dest, ec);
        if (ec) {
            std::filesystem::remove(dest, ec);
            ec.clear();
            std::filesystem::rename(tmp, dest, ec);
            if (ec) {
                std::filesystem::remove(tmp, ec);
                return false;
            }
        }
        std::lock_guard lock(mu);
        if (generation == gen) {
            dirty.store(false, std::memory_order_relaxed);
        }
        return true;
    }
};

void on_meta_path(const char* filename, void* user) noexcept;

struct VfsRuntime {
    const vise_host_api_v1* host = nullptr;
    vise_handle_t tick_handle{};
    vise_handle_t ev_preset_set_handle{};
    vise_handle_t ev_rescan_handle{};
    vise_handle_t ev_query_handle{};
    vise::scarlett::ImageCache image{};
    vise_vfs::AttachRetry device_retry{};
    vise_vfs::AttachRetry stream_retry{};
    vise_vfs::AttachRetry menu_retry{};
    std::filesystem::path plugin_dir;
    std::filesystem::path base_dir;
    std::filesystem::path mods_dir;
    std::filesystem::path stream_dir;
    std::filesystem::path packages_dir;
    std::vector<std::filesystem::path> pkg_stream_roots{};
    std::vector<vise_vfs::xml_presets::PresetRoot> pkg_patch_roots{};
    // The game folder, found as vise-textures finds it; byte ranges and table merges
    // both read the title's files from it. Title thread only.
    std::filesystem::path title_root{};
    // Byte-range overrides (packages/<id>/ranges/). Title thread only.
    std::shared_ptr<const vise_vfs::byte_ranges::Snapshot> ranges{};
    std::string last_range_hooks{};
    uint32_t range_hook_tries = 0u;
    // Per-language package text labels (packages/<id>/labels/). Title thread only.
    struct AppliedLabel {
        std::string value;
        bool via_gameui = true;
    };
    vise_vfs::package_labels::LabelCatalog label_catalog{};
    std::string active_label_language{vise_vfs::package_labels::kFallbackLanguage};
    std::map<std::uint32_t, AppliedLabel> applied_labels{};
    bool labels_sync_needed = false;
    bool labels_unavail_logged = false;
    uint32_t labels_sync_tries = 0u;
    // Merged shared tables (packages/<id>/tables/), written to mods/.vise_cache/tables/
    // and served as the first package stream root. Title thread only.
    bool tables_served = false;
    // Merged tables the title opens by path, in mods/.vise_cache/table-paths/ and served as
    // the first package overrides root. Title thread only.
    bool table_paths_served = false;
    // Stock entries under new keys (packages/<id>/entries/), written by the helper to
    // mods/.vise_cache/entries/addon/ and served as the next package stream root.
    bool entries_served = false;
    // common.rpf rebuilt by the helper with the packages' tints (allow_unsigned_archives), in
    // mods/.vise_cache/archives/g/ and served as the first package overrides root. Built
    // at the initial scan only: the title keeps the archive open. Title thread only.
    std::filesystem::path archive_root{};
    std::uint64_t archive_tints_hash = 0u;
#ifdef _WIN32
    HMODULE table_merge_dll = nullptr;
    vise_table_merge_run_v1_fn table_merge_run_fn = nullptr;
    // Null with a helper from before vise_table_merge_run_v2: no stock entries then.
    vise_table_merge_run_v2_fn table_merge_run_v2_fn = nullptr;
    // Null with a helper from before vise_table_merge_run_v3: no tints then.
    vise_table_merge_run_v3_fn table_merge_run_v3_fn = nullptr;
    bool table_merge_dll_missing_logged = false;
    bool table_merge_v2_missing_logged = false;
    bool table_merge_v3_missing_logged = false;
#endif
    vise_vfs::VfsConfig config{};
    vise_vfs::VfsIndex index{};
    vise_vfs::XmlPatchStore patch_store{};
    vise_vfs::FiDeviceHook hook{};
    MetaPathTracer meta_tracer{};
    vise_vfs::StreamIndex stream_index{};
    vise_vfs::StreamHook stream_hook{};
    // Title thread only (and shutdown): `.needs` lists of the stream files.
    vise_vfs::NeedsResidency needs{};

    std::atomic<bool> verbose_log{false};
    std::atomic<bool> log_first_hits{true};
    std::atomic<bool> rescan_requested{false};
    bool stream_rescan_pending = false;
    std::atomic<bool> status_dump_requested{false};
    std::atomic<bool> stream_sync_needed{false};
    std::atomic<uint64_t> tick_counter{0u};
    const std::chrono::steady_clock::time_point startup = std::chrono::steady_clock::now();
    std::string last_readiness{};
    // Atomic: written by the early-attach watcher thread, read by the tick/menu thread.
    std::atomic<bool> hook_permanently_failed{false};
    std::atomic<bool> stream_hook_permanently_failed{false};
    std::mutex hook_install_mutex{};

    // Early-attach watcher: polls for fiDeviceLocal::sm_Instance and RawStreamer from plugin load
    // instead of waiting for script ticks, which start only after the game has read startup data.
    std::thread attach_watcher{};
    std::atomic<bool> attach_watcher_active{false};
    std::atomic<bool> attach_watcher_stop{false};

    std::mutex hook_log_mutex{};
    bool hook_log_enabled = true;
    struct EarlyLogLine {
        vise_log_level_t level = VISE_LOG_INFO;
        std::string message;
    };
    static constexpr std::size_t kMaxEarlyLogs = 64u;
    std::vector<EarlyLogLine> early_logs{};
    bool early_started = false;
    std::size_t early_scan_files = 0u;
    std::size_t early_scan_mounts = 0u;
    std::mutex logged_hits_mutex{};
    std::unordered_set<std::string> logged_first_hits{};
    std::unordered_set<std::string> logged_map_types_hits{};
    // Title thread only. Tracks the last deferred MapTypesStore readiness reason.
    std::string last_map_types_not_ready{};

    // Optional vise-menu extension handles
    const vise_menu_ext_v1* menu_ext = nullptr;
    vise_menu_ext_handle_t submenu_handle = 0u;
    vise_menu_ext_handle_t enable_toggle_handle = 0u;
    vise_menu_ext_handle_t stream_enable_toggle_handle = 0u;
    vise_menu_ext_handle_t rescan_action_handle = 0u;
    vise_menu_ext_handle_t verbose_toggle_handle = 0u;
    vise_menu_ext_handle_t status_action_handle = 0u;
    vise_menu_ext_handle_t l1_stats_handle = 0u;
    vise_menu_ext_handle_t l2_stats_handle = 0u;
    vise_menu_ext_handle_t xml_stats_handle = 0u;
    std::mutex preset_mutex{};
    vise_vfs::xml_presets::PresetRegistry preset_registry{};
    bool presets_scanned = false;
    std::vector<std::unique_ptr<PresetToggleBinding>> preset_toggles{};
    std::string last_l1_stats_label{};
    std::string last_l2_stats_label{};
    std::string last_xml_stats_label{};
    std::atomic<bool> menu_stats_dirty{false};
    uint64_t last_anim_catalog_gen = 0u;
    // Title thread only. One headroom line after the stream hook is live.
    bool streaming_pool_headroom_logged = false;

    // Live XML patch conflict & runtime materialization telemetry (reset on scan).
    struct RecordedPatchConflict {
        std::string target;
        std::string mod_a;
        std::string mod_b;
        std::string field;
        std::string path;
        std::string detail;
    };
    static constexpr std::size_t kMaxRecordedConflicts = 64u;
    std::mutex patch_telemetry_mutex{};
    std::vector<RecordedPatchConflict> patch_conflicts{};
    std::size_t patch_conflicts_total = 0u;
    std::unordered_set<std::string> patch_applied_targets{};
    std::size_t patch_binary_skips = 0u;
    std::size_t patch_runtime_failures = 0u;

    // Pending event-bus state broadcast after an asynchronous rescan / preset toggle.
    struct PendingVfsBroadcast {
        bool pending = false;
        bool ok = true;
        bool reply_console = false;
        std::string reason;
        std::string view;
        std::string request_id;
        std::string error;
        std::string preset_id;
        bool preset_enabled = false;
    };
    std::mutex broadcast_mutex{};
    PendingVfsBroadcast pending_rescan_broadcast{};
    std::atomic<uint64_t> vfs_state_generation{0u};

    VfsRuntime() = default;
    VfsRuntime(const VfsRuntime&) = delete;
    VfsRuntime& operator=(const VfsRuntime&) = delete;
};

// The host invokes explicit shutdown. Process exit reclaims an active runtime
// without running a static destructor while its watcher can still use it.
VfsRuntime* g_rt = nullptr;
// Early Layer 1 runtime created by `vise_plugin_start_early` before the host table
// exists, then adopted seamlessly by `vise_plugin_init` with zero unhook gap.
VfsRuntime* g_early_rt = nullptr;
std::mutex lifecycle_mutex;

void cache_host_image(VfsRuntime& rt) noexcept {
    vise_target_image_info_v1 info{};
    if (vise::Host(rt.host).target_image(&info) == VISE_OK && info.base_address) {
        rt.image.set_host(info.base_address, info.image_size, info.coff_timestamp);
    }
}

uintptr_t title_base(VfsRuntime& rt) noexcept {
    return vise::scarlett::resolve_image(rt.image).base;
}

void log_msg(const vise_host_api_v1* host, vise_log_level_t level, std::string_view msg) noexcept {
    if (host == nullptr) {
        return;
    }
    try {
        vise::Host(host).log(level, msg);
    } catch (...) {
    }
}

void log_hook_event(VfsRuntime& rt, vise_log_level_t level, std::string_view message) {
    const vise_host_api_v1* active_host = nullptr;
    {
        std::lock_guard lock(rt.hook_log_mutex);
        if (!rt.hook_log_enabled) {
            return;
        }
        if (rt.host == nullptr) {
            if (rt.early_started && rt.early_logs.size() < VfsRuntime::kMaxEarlyLogs) {
                try {
                    rt.early_logs.push_back(VfsRuntime::EarlyLogLine{level, std::string(message)});
                } catch (...) {
                }
            }
            return;
        }
        active_host = rt.host;
    }
    log_msg(active_host, level, message);
}

void attach_host_and_flush_early_logs(VfsRuntime& rt, const vise_host_api_v1* host) {
    std::vector<VfsRuntime::EarlyLogLine> buffered;
    {
        std::lock_guard lock(rt.hook_log_mutex);
        rt.host = host;
        buffered.swap(rt.early_logs);
    }
    for (const auto& entry : buffered) {
        log_msg(host, entry.level, entry.message);
    }
}

void record_patch_conflict_locked(VfsRuntime& rt, VfsRuntime::RecordedPatchConflict entry) {
    for (const auto& existing : rt.patch_conflicts) {
        if (existing.target == entry.target &&
            existing.path == entry.path &&
            existing.field == entry.field &&
            existing.mod_a == entry.mod_a &&
            existing.mod_b == entry.mod_b) {
            return;
        }
    }
    ++rt.patch_conflicts_total;
    if (rt.patch_conflicts.size() < VfsRuntime::kMaxRecordedConflicts) {
        rt.patch_conflicts.push_back(std::move(entry));
    }
}

void parse_conflict_lines_locked(VfsRuntime& rt, std::string_view target, std::string_view text) {
    std::size_t pos = 0u;
    while (pos < text.size()) {
        const std::size_t eol = text.find('\n', pos);
        const std::size_t end = (eol == std::string_view::npos) ? text.size() : eol;
        std::string_view row = text.substr(pos, end - pos);
        if (!row.empty() && row.back() == '\r') {
            row.remove_suffix(1u);
        }
        constexpr std::string_view kPrefix = "conflict: ";
        if (row.size() > kPrefix.size() && row.substr(0u, kPrefix.size()) == kPrefix) {
            std::string_view body = row.substr(kPrefix.size());
            const std::size_t vs_pos = body.find(" vs ");
            const std::size_t field_pos = (vs_pos != std::string_view::npos)
                ? body.find(" field ", vs_pos + 4u)
                : std::string_view::npos;
            const std::size_t path_pos = (field_pos != std::string_view::npos)
                ? body.find(" path ", field_pos + 7u)
                : std::string_view::npos;
            if (vs_pos != std::string_view::npos &&
                field_pos != std::string_view::npos &&
                path_pos != std::string_view::npos) {
                VfsRuntime::RecordedPatchConflict entry{};
                entry.target = std::string(target);
                entry.mod_a = std::string(body.substr(0u, vs_pos));
                entry.mod_b = std::string(body.substr(vs_pos + 4u, field_pos - (vs_pos + 4u)));
                entry.field = std::string(body.substr(field_pos + 7u, path_pos - (field_pos + 7u)));
                std::string_view tail = body.substr(path_pos + 6u);
                if (!tail.empty() && tail.back() == ')') {
                    const std::size_t open = tail.rfind(" (");
                    if (open != std::string_view::npos) {
                        entry.detail = std::string(tail.substr(open + 2u, tail.size() - open - 3u));
                        tail = tail.substr(0u, open);
                    }
                }
                entry.path = std::string(tail);
                record_patch_conflict_locked(rt, std::move(entry));
            }
        }
        if (eol == std::string_view::npos) {
            break;
        }
        pos = eol + 1u;
    }
}

void observe_patch_log_telemetry(VfsRuntime& rt, std::string_view msg) noexcept {
    try {
        constexpr std::string_view kSkipped = "[vise-vfs] xml patch skipped ";
        constexpr std::string_view kFailed = "[vise-vfs] xml patch failed ";
        constexpr std::string_view kSuperseded = "[vise-vfs] xml patch superseded ";
        constexpr std::string_view kApplied = "[vise-vfs] xml patch ";
        if (msg.size() >= kSkipped.size() && msg.substr(0u, kSkipped.size()) == kSkipped) {
            if (msg.find("target is binary") != std::string_view::npos) {
                std::lock_guard lock(rt.patch_telemetry_mutex);
                ++rt.patch_binary_skips;
            }
            return;
        }
        if (msg.size() >= kFailed.size() && msg.substr(0u, kFailed.size()) == kFailed) {
            const std::string_view rest = msg.substr(kFailed.size());
            const std::size_t delim = rest.find_first_of(" :\r\n");
            const std::string_view target = (delim == std::string_view::npos) ? rest : rest.substr(0u, delim);
            std::lock_guard lock(rt.patch_telemetry_mutex);
            ++rt.patch_runtime_failures;
            parse_conflict_lines_locked(rt, target, msg);
            return;
        }
        if (msg.size() >= kSuperseded.size() && msg.substr(0u, kSuperseded.size()) == kSuperseded) {
            return;
        }
        if (msg.size() >= kApplied.size() && msg.substr(0u, kApplied.size()) == kApplied) {
            const std::string_view rest = msg.substr(kApplied.size());
            const std::size_t delim = rest.find_first_of(" \r\n");
            const std::string_view target = (delim == std::string_view::npos) ? rest : rest.substr(0u, delim);
            if (!target.empty() && target.find(":/") != std::string_view::npos) {
                std::lock_guard lock(rt.patch_telemetry_mutex);
                if (rt.patch_applied_targets.size() < 1024u) {
                    rt.patch_applied_targets.emplace(target);
                }
                parse_conflict_lines_locked(rt, target, msg);
            }
        }
    } catch (...) {
    }
}

void on_patch_log(void* user, bool warning, const char* line) {
    auto* rt = static_cast<VfsRuntime*>(user);
    if (rt == nullptr || line == nullptr) {
        return;
    }
    observe_patch_log_telemetry(*rt, line);
    log_hook_event(*rt, warning ? VISE_LOG_WARN : VISE_LOG_INFO, line);
}

void on_redirect_hit(const char* vfs_path, const char* local_path, void* user) {
    auto* rt = static_cast<VfsRuntime*>(user);
    if (rt == nullptr || vfs_path == nullptr || local_path == nullptr) {
        return;
    }
    const bool verbose = rt->verbose_log.load(std::memory_order_relaxed);
    const bool first_only = rt->log_first_hits.load(std::memory_order_relaxed);
    if (!verbose && !first_only) {
        return;
    }

    if (!verbose) {
        std::lock_guard lock(rt->logged_hits_mutex);
        if (rt->logged_first_hits.size() >= 512u ||
            !rt->logged_first_hits.emplace(vfs_path).second) {
            return;
        }
    }

    std::string line = "[vise-vfs] redirect ";
    line.append(vfs_path);
    line.append(" -> ");
    line.append(local_path);
    log_hook_event(*rt, VISE_LOG_INFO, line);
}

bool host_can_emit_event(const vise_host_api_v1* host) noexcept {
    if (host == nullptr || host->abi_major != 1u || host->abi_minor < 3u || host->emit_event == nullptr) {
        return false;
    }
    constexpr uint32_t kEmitEnd = static_cast<uint32_t>(offsetof(vise_host_api_v1, emit_event) +
                                                        sizeof(host->emit_event));
    return host->size >= kEmitEnd;
}

bool host_can_subscribe_event(const vise_host_api_v1* host) noexcept {
    if (host == nullptr || host->abi_major != 1u || host->abi_minor < 3u ||
        host->subscribe_event == nullptr || host->unsubscribe_event == nullptr) {
        return false;
    }
    constexpr uint32_t kUnsubEnd = static_cast<uint32_t>(offsetof(vise_host_api_v1, unsubscribe_event) +
                                                         sizeof(host->unsubscribe_event));
    return host->size >= kUnsubEnd;
}

void emit_vfs_event(const vise_host_api_v1* host, const char* name, const std::string& payload) noexcept {
    if (!host_can_emit_event(host) || name == nullptr) {
        return;
    }
    try {
        const vise_str_view_t name_view{name, std::char_traits<char>::length(name)};
        const vise_str_view_t payload_view{payload.data(), payload.size()};
        (void)host->emit_event(host->ctx, name_view, payload_view, VISE_EVENT_EMIT_DEFERRED);
    } catch (...) {
    }
}

void emit_console_print_line(const vise_host_api_v1* host, std::string_view text) noexcept {
    if (!host_can_emit_event(host) || text.empty()) {
        return;
    }
    try {
        std::string payload;
        payload.reserve(text.size() + 16u);
        payload += "{\"text\":";
        vise_vfs::xml_presets::detail::append_json_string(payload, text);
        payload.push_back('}');
        emit_vfs_event(host, "vise.console.print", payload);
    } catch (...) {
    }
}

std::string_view path_extension(std::string_view path) noexcept {
    const auto slash = path.find_last_of("/\\");
    const std::string_view base = (slash == std::string_view::npos) ? path : path.substr(slash + 1u);
    const auto dot = base.rfind('.');
    if (dot == std::string_view::npos || dot + 1u >= base.size()) {
        return {};
    }
    return base.substr(dot + 1u);
}

bool extension_is_anim(std::string_view ext) noexcept {
    auto lower_eq = [](std::string_view text, std::string_view expect) noexcept {
        if (text.size() != expect.size()) {
            return false;
        }
        for (std::size_t i = 0u; i < text.size(); ++i) {
            char ch = text[i];
            if (ch >= 'A' && ch <= 'Z') {
                ch = static_cast<char>(ch + ('a' - 'A'));
            }
            if (ch != expect[i]) {
                return false;
            }
        }
        return true;
    };
    return lower_eq(ext, "zcd") || lower_eq(ext, "mrf") || lower_eq(ext, "zfd") || lower_eq(ext, "zmmd");
}

void note_anim_registration(VfsRuntime& rt, vise_vfs::StreamEventKind kind, const char* asset_path) {
    if (asset_path == nullptr ||
        (kind != vise_vfs::StreamEventKind::RegisteredAddon &&
         kind != vise_vfs::StreamEventKind::InterceptedAtMount &&
         kind != vise_vfs::StreamEventKind::ReplacedLate)) {
        return;
    }
    if (!extension_is_anim(path_extension(asset_path))) {
        return;
    }
    vise_vfs::StreamEntry entry{};
    if (!rt.stream_index.get_entry_by_path(asset_path, entry) ||
        (!vise_vfs::is_animation_stream_type(entry.file_type_id) &&
         !vise_vfs::is_animation_loose_ext(entry.ext))) {
        return;
    }
    g_anim_catalog.record(entry.file_type_id, entry.ext, entry.stem, entry.hash32, entry.str_index,
                          kind == vise_vfs::StreamEventKind::RegisteredAddon, entry.local_utf8_path);
    std::string payload;
    if (g_anim_catalog.entry_json_by_path(entry.local_utf8_path, payload)) {
        emit_vfs_event(rt.host, "vise.vfs.anim_registered", payload);
        if (vise_vfs::should_emit_animgraph_registered(kind, entry.file_type_id, entry.ext)) {
            emit_vfs_event(rt.host, vise_vfs::kAnimGraphRegisteredEvent, payload);
        }
    }
    rt.menu_stats_dirty.store(true, std::memory_order_release);
}

void publish_anim_catalog(VfsRuntime& rt) {
    const uint64_t gen = g_anim_catalog.generation();
    if (gen == rt.last_anim_catalog_gen) {
        return;
    }
    const auto counts = g_anim_catalog.counts();
    std::string payload = "{\"generation\":";
    payload += std::to_string(gen);
    payload += ",\"clip_dicts\":";
    payload += std::to_string(counts.clip_dicts);
    payload += ",\"network_defs\":";
    payload += std::to_string(counts.network_defs);
    payload += ",\"frame_filters\":";
    payload += std::to_string(counts.frame_filters);
    payload += "}";
    emit_vfs_event(rt.host, "vise.vfs.anim_catalog_updated", payload);
    rt.last_anim_catalog_gen = gen;
    rt.menu_stats_dirty.store(true, std::memory_order_release);
}

void on_stream_event(vise_vfs::StreamEventKind kind,
                     const char* asset_path,
                     const char* detail,
                     void* user) {
    auto* rt = static_cast<VfsRuntime*>(user);
    if (rt == nullptr || rt->host == nullptr) {
        return;
    }
    if (kind == vise_vfs::StreamEventKind::PassFinished) {
        const auto startup_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - rt->startup).count();
        log_hook_event(*rt, VISE_LOG_INFO, "[vise-vfs] [stream] startup_ms=" + std::to_string(startup_ms) +
                       " " + (detail != nullptr ? detail : ""));
        return;
    }
    note_anim_registration(*rt, kind, asset_path);
    if (kind == vise_vfs::StreamEventKind::RegisteredAddon) {
        // Ensure the next title tick runs MapTypesStore permanent requests promptly
        // even if the add-on registered after tick 1's initial sync pass.
        rt->stream_sync_needed.store(true, std::memory_order_release);
    }

    const bool verbose = rt->verbose_log.load(std::memory_order_relaxed);
    const bool first_only = rt->log_first_hits.load(std::memory_order_relaxed);
    const bool is_warn = (kind == vise_vfs::StreamEventKind::BindFailed ||
                          kind == vise_vfs::StreamEventKind::SyncError ||
                          kind == vise_vfs::StreamEventKind::SkippedLoaded);
    const bool is_map_types = (kind == vise_vfs::StreamEventKind::RequestedMapTypes);

    if (kind == vise_vfs::StreamEventKind::Bound && !verbose) {
        return;
    }
    if (!is_warn && !is_map_types && !verbose && !first_only) {
        return;
    }
    if (!is_warn && !verbose && asset_path != nullptr) {
        std::lock_guard lock(rt->logged_hits_mutex);
        if (is_map_types) {
            if (rt->logged_map_types_hits.size() >= 2048u ||
                !rt->logged_map_types_hits.emplace(asset_path).second) {
                return;
            }
        } else {
            std::string key = "stream:";
            key.append(vise_vfs::stream_event_kind_name(kind));
            key.push_back(':');
            key.append(asset_path);
            if (rt->logged_first_hits.size() >= 1024u ||
                !rt->logged_first_hits.emplace(std::move(key)).second) {
                return;
            }
        }
    }

    std::string line = "[vise-vfs] [stream:";
    line.append(vise_vfs::stream_event_kind_name(kind));
    line.append("] ");
    if (asset_path != nullptr) {
        line.append(asset_path);
    }
    if (detail != nullptr && detail[0] != '\0') {
        line.append(" (");
        line.append(detail);
        line.append(")");
    }
    const auto level = kind == vise_vfs::StreamEventKind::BindFailed ? VISE_LOG_ERROR
                     : is_warn ? VISE_LOG_WARN : VISE_LOG_INFO;
    log_hook_event(*rt, level, line);
}

// Reads the `.needs` sidecars of a stream scan. Sets held for a list the scan changed
// or dropped are let go; an unchanged list keeps its own.
// Reads the `.like` sidecars of a stream scan: the donors new models take their
// texture list from when they are registered.
void load_stream_like(VfsRuntime& rt, const vise_vfs::StreamScanStats& st) {
    std::vector<std::string> messages;
    auto donors = vise_vfs::load_like(st.like_sidecars, rt.stream_index.snapshot_entries(), messages);
    for (std::size_t i = 0u; i < messages.size() && i < 64u; ++i) {
        log_msg(rt.host, VISE_LOG_WARN, "[vise-vfs] [like] " + messages[i]);
    }
    if (!st.like_sidecars.empty()) {
        log_msg(rt.host, VISE_LOG_INFO,
                "[vise-vfs] [like] " + std::to_string(donors.size()) + " of " +
                    std::to_string(st.like_sidecars.size()) + " .like donor(s) used");
    }
    rt.stream_index.set_texture_donors(std::move(donors));
}

// Reads the `.textures` sidecars of a stream scan: extra 64-bit texture keys appended
// to a model's external texture list when it is registered.
void load_stream_textures(VfsRuntime& rt, const vise_vfs::StreamScanStats& st) {
    std::vector<std::string> messages;
    auto lists = vise_vfs::load_textures(st.textures_sidecars, rt.stream_index.snapshot_entries(), messages);
    for (std::size_t i = 0u; i < messages.size() && i < 64u; ++i) {
        log_msg(rt.host, VISE_LOG_WARN, "[vise-vfs] [textures] " + messages[i]);
    }
    if (!st.textures_sidecars.empty()) {
        std::size_t keys = 0u;
        for (const auto& list : lists) {
            keys += list.keys.size();
        }
        log_msg(rt.host, VISE_LOG_INFO,
                "[vise-vfs] [textures] " + std::to_string(lists.size()) + " of " +
                    std::to_string(st.textures_sidecars.size()) + " .textures list(s) used, " +
                    std::to_string(keys) + " texture key(s)");
    }
    rt.stream_index.set_texture_additions(std::move(lists));
}

void load_stream_needs(VfsRuntime& rt, const vise_vfs::StreamScanStats& st) {
    std::vector<std::string> messages;
    auto lists = vise_vfs::load_needs(st.needs_sidecars, rt.stream_index.snapshot_entries(), messages);
    for (std::size_t i = 0u; i < messages.size() && i < 64u; ++i) {
        log_msg(rt.host, VISE_LOG_WARN, "[vise-vfs] [needs] " + messages[i]);
    }
    if (!st.needs_sidecars.empty()) {
        std::size_t keys = 0u;
        for (const auto& list : lists) {
            keys += list.keys.size();
        }
        log_msg(rt.host, VISE_LOG_INFO,
                "[vise-vfs] [needs] " + std::to_string(lists.size()) + " of " +
                    std::to_string(st.needs_sidecars.size()) + " .needs list(s) used, " +
                    std::to_string(keys) + " texture key(s)");
    }
    std::vector<std::string> lines;
    rt.stream_hook.replace_needed_textures(rt.needs, std::move(lists), lines);
    for (const auto& line : lines) {
        log_msg(rt.host, VISE_LOG_WARN, "[vise-vfs] [needs] " + line);
    }
}

void format_stream_scan_summary(VfsRuntime& rt, const vise_vfs::StreamScanStats& st, const char* reason) {
    const auto u8_root = rt.stream_dir.u8string();
    const std::string root_str(reinterpret_cast<const char*>(u8_root.data()), u8_root.size());

    if (!st.root_exists) {
        log_msg(rt.host, VISE_LOG_INFO,
                "[vise-vfs] " + std::string(reason) + ": stream folder not present at '" +
                root_str + "' (drop single streaming assets into mods/stream/)");
        return;
    }

    char buf[512];
    std::snprintf(buf, sizeof(buf),
                  "[vise-vfs] %s: %zu stream asset(s) (%llu KB, ignored=%zu)",
                  reason,
                  st.file_count,
                  static_cast<unsigned long long>(st.total_bytes / 1024u),
                  st.skipped_ignored);
    log_msg(rt.host, VISE_LOG_INFO, buf);

    if (st.skipped_long_paths > 0u) {
        char warn[256];
        std::snprintf(warn, sizeof(warn),
                      "[vise-vfs] skipped %zu stream file(s) exceeding RAGE local path limit (%zu bytes)",
                      st.skipped_long_paths, vise_vfs::kStreamMaxPathBytes);
        log_msg(rt.host, VISE_LOG_WARN, warn);
    }
    if (st.skipped_symlinks > 0u) {
        char warn[192];
        std::snprintf(warn, sizeof(warn),
                      "[vise-vfs] skipped %zu symlink(s) in mods/stream/ for safety",
                      st.skipped_symlinks);
        log_msg(rt.host, VISE_LOG_WARN, warn);
    }
    if (st.skipped_stem_collisions > 0u) {
        char warn[192];
        std::snprintf(warn, sizeof(warn),
                      "[vise-vfs] skipped %zu duplicate stream stem(s); first sorted path wins",
                      st.skipped_stem_collisions);
        log_msg(rt.host, VISE_LOG_WARN, warn);
        for (const auto& note : st.stem_collisions) {
            log_msg(rt.host, VISE_LOG_WARN, "[vise-vfs] stem collision: " + note);
        }
    }
}

void log_streaming_pool_headroom_once(VfsRuntime& rt) noexcept {
    if (rt.streaming_pool_headroom_logged || !rt.stream_hook.installed()) {
        return;
    }
    rt.streaming_pool_headroom_logged = true;
    try {
        const auto pools = vise_vfs::snapshot_streaming_pools_1021(title_base(rt));
        const std::string summary = vise_vfs::format_addon_pool_headroom_summary(pools);
        if (summary.empty()) {
            return;
        }
        const bool low = summary.find("[LOW]") != std::string::npos;
        log_msg(rt.host, low ? VISE_LOG_WARN : VISE_LOG_INFO,
                std::string("[vise-vfs] streaming pool headroom: ") + summary);
    } catch (...) {
    }
}

void log_stream_sync_summary(VfsRuntime& rt, const vise_vfs::StreamSyncSummary& s) {
    if (s.bound_now == 0u && s.addons_registered == 0u && s.map_types_requested == 0u &&
        s.late_replacements == 0u && s.skipped_loaded == 0u && s.failures == 0u) {
        return;
    }
    char buf[448];
    if (s.not_ready > 0u) {
        std::snprintf(buf, sizeof(buf),
                      "[vise-vfs] stream sync: bound=%zu addons=%zu map_types=%zu late_replacements=%zu skipped_loaded=%zu failures=%zu not_ready=%zu",
                      s.bound_now,
                      s.addons_registered,
                      s.map_types_requested,
                      s.late_replacements,
                      s.skipped_loaded,
                      s.failures,
                      s.not_ready);
    } else {
        std::snprintf(buf, sizeof(buf),
                      "[vise-vfs] stream sync: bound=%zu addons=%zu map_types=%zu late_replacements=%zu skipped_loaded=%zu failures=%zu",
                      s.bound_now,
                      s.addons_registered,
                      s.map_types_requested,
                      s.late_replacements,
                      s.skipped_loaded,
                      s.failures);
    }
    log_msg(rt.host, (s.failures > 0u || s.skipped_loaded > 0u) ? VISE_LOG_WARN : VISE_LOG_INFO, buf);
}

void format_scan_summary(VfsRuntime& rt, const vise_vfs::ScanStats& st, const char* reason) {
    const auto u8_root = rt.mods_dir.u8string();
    const std::string root_str(reinterpret_cast<const char*>(u8_root.data()), u8_root.size());

    if (!st.root_exists) {
        log_msg(rt.host, VISE_LOG_INFO,
                "[vise-vfs] " + std::string(reason) + ": mods folder not present at '" +
                root_str + "' (create mods/<mount>/<path>, e.g. mods/common/data/...)");
        return;
    }

    std::string mounts_str;
    for (std::size_t i = 0u; i < st.mounts.size(); ++i) {
        if (i > 0u) {
            mounts_str.append(", ");
        }
        mounts_str.append(st.mounts[i]);
        mounts_str.append(":/");
    }
    if (mounts_str.empty()) {
        mounts_str = "none";
    }

    char buf[512];
    std::snprintf(buf, sizeof(buf),
                  "[vise-vfs] %s: %zu loose override(s) across %zu mount(s) [%s] (%llu KB)",
                  reason,
                  st.file_count,
                  st.mount_count,
                  mounts_str.c_str(),
                  static_cast<unsigned long long>(st.total_bytes / 1024u));
    log_msg(rt.host, VISE_LOG_INFO, buf);

    if (st.skipped_long_paths > 0u) {
        char warn[256];
        std::snprintf(warn, sizeof(warn),
                      "[vise-vfs] skipped %zu file(s) exceeding RAGE local path limit (%zu bytes)",
                      st.skipped_long_paths, vise_vfs::kRageLocalMaxPathBytes);
        log_msg(rt.host, VISE_LOG_WARN, warn);
    }
    if (st.skipped_symlinks > 0u) {
        char warn[192];
        std::snprintf(warn, sizeof(warn),
                      "[vise-vfs] skipped %zu symlink(s) in mods/ for safety",
                      st.skipped_symlinks);
        log_msg(rt.host, VISE_LOG_WARN, warn);
    }
    if (st.skipped_case_collisions > 0u) {
        char warn[192];
        std::snprintf(warn, sizeof(warn),
                      "[vise-vfs] skipped %zu case-folded mount collision(s); first sorted path wins",
                      st.skipped_case_collisions);
        log_msg(rt.host, VISE_LOG_WARN, warn);
        for (const auto& note : st.case_collisions) {
            log_msg(rt.host, VISE_LOG_WARN, "[vise-vfs] mount collision: " + note);
        }
    }
}

void log_status_snapshot(VfsRuntime& rt) {
    const auto st = rt.index.stats();
    const auto cnt = rt.index.counters();
    const auto stream_st = rt.stream_index.stats();
    const auto stream_sc = rt.stream_index.state_counts();
    const auto stream_cnt = rt.stream_index.counters();
    char buf[768];
    std::snprintf(buf, sizeof(buf),
                  "[vise-vfs] status: hook=%s enabled=%s files=%zu mounts=%zu lookups=%llu hits=%llu rewrites=%llu | "
                  "stream_hook=%s stream_enabled=%s stream_files=%zu stream_bound=%zu stream_failed=%zu "
                  "mount_intercepts=%llu addons=%llu late_replacements=%llu skipped_loaded=%llu",
                  rt.hook.installed() ? "active" : (rt.hook_permanently_failed ? "failed" : "deferred"),
                  rt.index.enabled() ? "on" : "off",
                  st.file_count,
                  st.mount_count,
                  static_cast<unsigned long long>(cnt.lookups_total),
                  static_cast<unsigned long long>(cnt.redirect_hits),
                  static_cast<unsigned long long>(cnt.device_calls_rewritten),
                  rt.stream_hook.installed() ? "active" : (rt.stream_hook_permanently_failed.load(std::memory_order_acquire) ? "failed" : "deferred"),
                  rt.stream_index.enabled() ? "on" : "off",
                  stream_st.file_count,
                  stream_sc.active_bound(),
                  stream_sc.failed,
                  static_cast<unsigned long long>(stream_cnt.mount_intercepts),
                  static_cast<unsigned long long>(stream_cnt.addons_registered),
                  static_cast<unsigned long long>(stream_cnt.late_replacements),
                  static_cast<unsigned long long>(stream_cnt.skipped_loaded));
    log_msg(rt.host, VISE_LOG_INFO, buf);
    if (rt.ranges && !rt.ranges->empty()) {
        const auto rs = vise_vfs::range_reads::stats();
        std::snprintf(buf, sizeof(buf),
                      "[vise-vfs] status: byte ranges files=%zu file_hooks=%s ds_hooks=%s file_reads=%llu "
                      "ds_reads=%llu ds_bytes=%llu",
                      rt.ranges->files.size(), vise_vfs::range_reads::file_hooks_installed() ? "on" : "off",
                      vise_vfs::range_reads::ds_hooks_installed() ? "on" : "off",
                      static_cast<unsigned long long>(rs.file_reads), static_cast<unsigned long long>(rs.ds_reads),
                      static_cast<unsigned long long>(rs.ds_bytes));
        log_msg(rt.host, VISE_LOG_INFO, buf);
    }
    if (!rt.label_catalog.empty() || !rt.applied_labels.empty()) {
        std::snprintf(buf, sizeof(buf),
                      "[vise-vfs] status: package labels language=%s active=%zu packages=%zu",
                      rt.active_label_language.c_str(),
                      rt.applied_labels.size(),
                      rt.label_catalog.packages.size());
        log_msg(rt.host, VISE_LOG_INFO, buf);
    }
}

void log_patch_scan(VfsRuntime& rt, const vise_vfs::PatchScanStats& st) {
    std::size_t conflict_count = 0u;
    std::size_t binary_skips = 0u;
    {
        std::lock_guard lock(rt.patch_telemetry_mutex);
        conflict_count = rt.patch_conflicts_total;
        binary_skips = rt.patch_binary_skips;
    }
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "[vise-vfs] patch scan: %zu file(s), %zu target(s), %zu conflict(s), %zu binary-skip(s)",
                  st.files_ok, st.targets, conflict_count, binary_skips);
    log_msg(rt.host, (st.errors > 0u || st.warnings > 0u || conflict_count > 0u) ? VISE_LOG_WARN : VISE_LOG_INFO, buf);
    if (st.warnings > 0u || st.errors > 0u) {
        char extra[160];
        std::snprintf(extra, sizeof(extra),
                      "[vise-vfs] patch scan warnings=%zu errors=%zu skipped=%zu",
                      st.warnings, st.errors, st.skipped);
        log_msg(rt.host, VISE_LOG_WARN, extra);
    }
    for (const std::string& message : st.messages) {
        log_msg(rt.host, VISE_LOG_WARN, std::string("[vise-vfs] patch warning: ") + message);
    }
}

struct PackageTablesRoot {
    std::string package_id;
    std::filesystem::path tables_dir;
};

struct PackageVfsRoots {
    std::vector<std::filesystem::path> overrides;
    std::vector<std::filesystem::path> stream;
    std::vector<vise_vfs::xml_presets::PresetRoot> patches;
    std::vector<vise_vfs::byte_ranges::PackageRanges> ranges;
    std::vector<PackageTablesRoot> tables;
    // packages/<id>/entries/; tables_dir is the entries/ folder.
    std::vector<PackageTablesRoot> entries;
    // packages/<id>/labels/: per-language JSON text label tables.
    std::vector<vise_vfs::package_labels::PackageLabelsRoot> labels;
};

PackageVfsRoots collect_package_vfs_roots(VfsRuntime& rt) {
    PackageVfsRoots roots{};
    if (!rt.config.enable_package_assets || rt.packages_dir.empty()) {
        return roots;
    }
    const auto scan = vise::mod_package::scan_packages(rt.packages_dir);
    if (!scan.root_error.empty()) {
        log_msg(rt.host, VISE_LOG_WARN, "[vise-vfs] " + scan.root_error);
        return roots;
    }
    for (const auto& entry : scan.active) {
        if (!entry.valid || entry.disabled) {
            continue;
        }
        if (auto dir = vise::mod_package::package_subdir_if_valid(entry, "overrides"); !dir.empty()) {
            roots.overrides.push_back(std::move(dir));
        }
        if (auto dir = vise::mod_package::package_subdir_if_valid(entry, "stream"); !dir.empty()) {
            roots.stream.push_back(std::move(dir));
        }
        if (auto dir = vise::mod_package::package_subdir_if_valid(entry, "patches"); !dir.empty()) {
            roots.patches.push_back(vise_vfs::xml_presets::PresetRoot{
                "@pkg/" + entry.id + "/patches", std::move(dir)});
        }
        if (auto dir = vise::mod_package::package_subdir_if_valid(entry, "ranges"); !dir.empty()) {
            roots.ranges.push_back(vise_vfs::byte_ranges::PackageRanges{entry.id, std::move(dir)});
        }
        if (auto dir = vise::mod_package::package_subdir_if_valid(entry, "tables"); !dir.empty()) {
            roots.tables.push_back(PackageTablesRoot{entry.id, std::move(dir)});
        }
        if (auto dir = vise::mod_package::package_subdir_if_valid(entry, "entries"); !dir.empty()) {
            roots.entries.push_back(PackageTablesRoot{entry.id, std::move(dir)});
        }
        if (auto dir = vise::mod_package::package_subdir_if_valid(entry, "labels"); !dir.empty()) {
            roots.labels.push_back(vise_vfs::package_labels::PackageLabelsRoot{entry.id, std::move(dir)});
        }
    }
    return roots;
}

void on_range_log(const char* line, void* user) noexcept {
    auto* rt = static_cast<VfsRuntime*>(user);
    if (rt == nullptr || line == nullptr) {
        return;
    }
    try {
        log_hook_event(*rt, VISE_LOG_INFO, line);
    } catch (...) {
    }
}

// The folder the title's files are in, found as vise-textures finds it: the runner's
// search on Windows, VISE_GAME_DIR elsewhere. Empty when not found.
std::filesystem::path find_title_root(const VfsRuntime& rt, std::string& tried) {
    const auto has_title_data = [](const std::filesystem::path& folder) {
        std::error_code ec;
        return folder.is_absolute() && std::filesystem::is_directory(folder / "data" / "ttdb", ec);
    };
#ifdef _WIN32
    wchar_t exe[MAX_PATH * 4u]{};
    const DWORD len = GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
    const std::filesystem::path exe_dir =
        (len == 0u || len >= std::size(exe)) ? std::filesystem::path{} : std::filesystem::path(exe).parent_path();
    std::filesystem::path root = vise::launcher::find_game_root(rt.base_dir, exe_dir, has_title_data, tried);
#else
    (void)rt;
    const char* env = std::getenv("VISE_GAME_DIR");
    std::filesystem::path root = env != nullptr ? std::filesystem::path(env) : std::filesystem::path();
    tried = " " + root.string();
#endif
    return has_title_data(root) ? root : std::filesystem::path{};
}

// Hooks the title's file reads and DirectStorage once ranges are loaded. Logs only
// when the outcome changes; retried from the tick while the image is not matched.
void install_range_hooks(VfsRuntime& rt) {
    namespace rr = vise_vfs::range_reads;
    if (!rt.ranges || rt.ranges->empty() || (rr::file_hooks_installed() && rr::ds_hooks_installed())) {
        return;
    }
    const uintptr_t base = title_base(rt);
    std::string files = rr::file_hooks_installed() ? std::string{} : rr::install_file_hooks(base);
    std::string ds = rr::ds_hooks_installed() ? std::string{} : rr::install_ds_hooks(base);
    const std::string outcome =
        std::string("file reads ") + (rr::file_hooks_installed() ? "hooked" : "not hooked") +
        (files.empty() ? "" : " (" + files + ")") + ", DirectStorage " +
        (rr::ds_hooks_installed() ? "hooked" : "not hooked") + (ds.empty() ? "" : " (" + ds + ")");
    if (outcome != rt.last_range_hooks) {
        rt.last_range_hooks = outcome;
        const bool all = rr::file_hooks_installed() && rr::ds_hooks_installed();
        log_msg(rt.host, all ? VISE_LOG_INFO : VISE_LOG_WARN, "[vise-vfs] byte ranges: " + outcome);
    }
}

void scan_byte_ranges(VfsRuntime& rt, const std::vector<vise_vfs::byte_ranges::PackageRanges>& roots,
                      const char* label) {
    namespace br = vise_vfs::byte_ranges;
    if (!rt.config.enable_byte_ranges || roots.empty()) {
        const bool had = rt.ranges && !rt.ranges->empty();
        rt.ranges.reset();
        vise_vfs::range_reads::set_ranges(nullptr);
        if (had) {
            log_msg(rt.host, VISE_LOG_INFO, std::string("[vise-vfs] byte ranges (") + label + "): none active");
        }
        return;
    }
    if (rt.title_root.empty()) {
        std::string tried;
        rt.title_root = find_title_root(rt, tried);
        if (rt.title_root.empty()) {
            log_msg(rt.host, VISE_LOG_WARN, "[vise-vfs] byte ranges: game folder not found; tried" + tried);
        }
    }
    br::LoadReport report;
    std::shared_ptr<const br::Snapshot> snap;
    try {
        snap = br::load(roots, rt.title_root, report, {rt.mods_dir, rt.packages_dir});
    } catch (const std::exception& ex) {
        // Keep the ranges that were active; the rest of vise-vfs carries on.
        log_msg(rt.host, VISE_LOG_WARN, std::string("[vise-vfs] byte ranges (") + label +
                                            "): loading failed (" + ex.what() + "); ranges unchanged");
        return;
    }
    const bool problems = report.skipped > 0u || report.bad_manifests > 0u;
    log_msg(rt.host, problems ? VISE_LOG_WARN : VISE_LOG_INFO, br::format_summary(report, label));
    for (const std::string& message : report.messages) {
        log_msg(rt.host, VISE_LOG_WARN, "[vise-vfs] byte ranges: " + message);
    }
    if (report.dropped_messages > 0u) {
        log_msg(rt.host, VISE_LOG_WARN,
                "[vise-vfs] byte ranges: " + std::to_string(report.dropped_messages) + " more line(s) not shown");
    }
    rt.ranges = std::move(snap);
    vise_vfs::range_reads::set_ranges(rt.ranges);
    rt.range_hook_tries = 0u;
    install_range_hooks(rt);
}

constexpr uint64_t kGetCurrentLanguageNative = 0x397CA033246E825Aull; // LOCALIZATION::GET_CURRENT_LANGUAGE

bool query_gameui_text_api(vise_gameui_api_v1& out_api) noexcept {
    out_api = {};
#ifdef _WIN32
    HMODULE core = GetModuleHandleW(L"vise_core.dll");
    FARPROC proc = core != nullptr ? GetProcAddress(core, "vise_core_get_gameui_api") : nullptr;
    if (proc == nullptr) {
        return false;
    }
    using GetGameUiFn = int (VISE_CALL*)(void* out_api, uint32_t api_size);
    GetGameUiFn fn = nullptr;
    static_assert(sizeof(fn) == sizeof(proc));
    std::memcpy(&fn, &proc, sizeof(fn));
    if (fn(&out_api, static_cast<uint32_t>(sizeof(out_api))) == 0) {
        out_api = {};
        return false;
    }
    constexpr uint32_t kNeed = static_cast<uint32_t>(
        offsetof(vise_gameui_api_v1, text_override) + sizeof(out_api.text_override));
    if (out_api.size < kNeed || out_api.ctx == nullptr ||
        out_api.text_override == nullptr || out_api.text_clear == nullptr) {
        out_api = {};
        return false;
    }
    return true;
#else
    return false;
#endif
}

std::string_view poll_game_language_archive(const vise_host_api_v1* host) noexcept {
    if (host == nullptr || host->invoke_native == nullptr) {
        return {};
    }
    vise_native_ctx_v1 nc{};
    nc.arg_count = 0u;
    if (host->invoke_native(host->ctx, kGetCurrentLanguageNative, &nc) != VISE_OK || nc.return_count < 1u) {
        return {};
    }
    return vise_vfs::package_labels::language_archive_from_game_raw(static_cast<uint32_t>(nc.returns[0]));
}

void scan_package_labels(VfsRuntime& rt,
                         const std::vector<vise_vfs::package_labels::PackageLabelsRoot>& roots,
                         const char* label) {
    namespace pl = vise_vfs::package_labels;
    if (!rt.config.enable_package_labels || roots.empty()) {
        const bool had = !rt.label_catalog.empty() || !rt.applied_labels.empty();
        rt.label_catalog = {};
        rt.labels_sync_needed = !rt.applied_labels.empty();
        rt.labels_sync_tries = 0u;
        rt.labels_unavail_logged = false;
        if (had) {
            log_msg(rt.host, VISE_LOG_INFO, std::string("[vise-vfs] labels (") + label + "): none active");
        }
        return;
    }
    pl::LoadReport report{};
    try {
        rt.label_catalog = pl::load(roots, report);
    } catch (const std::exception& ex) {
        log_msg(rt.host, VISE_LOG_WARN,
                std::string("[vise-vfs] labels (") + label + "): loading failed (" + ex.what() + "); unchanged");
        return;
    }
    const bool problems = report.files_refused > 0u || report.labels_refused > 0u;
    log_msg(rt.host, problems ? VISE_LOG_WARN : VISE_LOG_INFO, pl::format_load_summary(report, label));
    for (const std::string& message : report.messages) {
        log_msg(rt.host, VISE_LOG_WARN, "[vise-vfs] labels: " + message);
    }
    if (report.dropped_messages > 0u) {
        log_msg(rt.host, VISE_LOG_WARN,
                "[vise-vfs] labels: " + std::to_string(report.dropped_messages) + " more line(s) not shown");
    }
    rt.labels_sync_needed = !rt.label_catalog.empty() || !rt.applied_labels.empty();
    rt.labels_sync_tries = 0u;
    rt.labels_unavail_logged = false;
}

void sync_package_labels_on_tick(VfsRuntime& rt, bool allow_language_poll) {
    namespace pl = vise_vfs::package_labels;
    if (allow_language_poll && !rt.label_catalog.empty()) {
        const std::string_view detected = poll_game_language_archive(rt.host);
        if (!detected.empty() && detected != rt.active_label_language) {
            rt.active_label_language.assign(detected);
            rt.labels_sync_needed = true;
            rt.labels_sync_tries = 0u;
        }
    }
    if (!rt.labels_sync_needed) {
        return;
    }

    pl::MergeReport merge_report{};
    const auto desired = rt.label_catalog.merge_for_language(rt.active_label_language, merge_report);

    std::map<std::uint32_t, std::string> applied_values;
    for (const auto& [hash, entry] : rt.applied_labels) {
        applied_values.emplace(hash, entry.value);
    }
    const pl::SyncOps ops = pl::compute_sync_ops(applied_values, desired);
    if (ops.to_clear.empty() && ops.to_set.empty()) {
        rt.labels_sync_needed = false;
        return;
    }

    vise_gameui_api_v1 gameui{};
    const bool have_gameui = query_gameui_text_api(gameui);
    const bool have_native = rt.host != nullptr && rt.host->invoke_native != nullptr;

    bool any_retryable = false;
    std::size_t failed_count = 0u;

    for (const std::uint32_t hash : ops.to_clear) {
        const auto it = rt.applied_labels.find(hash);
        if (it == rt.applied_labels.end()) {
            continue;
        }
        bool cleared = false;
        if (it->second.via_gameui) {
            if (have_gameui) {
                const vise_status_t st = gameui.text_clear(gameui.ctx, hash);
                cleared = (st == VISE_OK || st == VISE_ERR_NOT_FOUND);
            }
        } else if (have_native) {
            vise_native_ctx_v1 nc{};
            nc.arg_count = 1u;
            nc.args[0] = static_cast<uint64_t>(hash);
            const vise_status_t st = rt.host->invoke_native(rt.host->ctx, vise::core::text_label_clear_native_hash, &nc);
            cleared = (st == VISE_OK);
        }
        if (cleared) {
            rt.applied_labels.erase(it);
        } else {
            any_retryable = true;
        }
    }

    for (const pl::MergedLabel& item : ops.to_set) {
        bool applied = false;
        bool via_gameui = false;
        if (have_gameui && item.value.size() <= pl::kGameUiLabelMaxBytes) {
            const vise_status_t st = gameui.text_override(gameui.ctx, item.hash, item.value.c_str());
            if (st == VISE_OK) {
                applied = true;
                via_gameui = true;
            } else if (st == VISE_ERR_UNAVAILABLE) {
                any_retryable = true;
            }
        }
        if (!applied && have_native) {
            vise_native_ctx_v1 nc{};
            nc.arg_count = 2u;
            nc.args[0] = static_cast<uint64_t>(item.hash);
            nc.args[1] = reinterpret_cast<uintptr_t>(item.value.c_str());
            const vise_status_t st = rt.host->invoke_native(rt.host->ctx, vise::core::text_label_set_native_hash, &nc);
            if (st == VISE_OK && nc.return_count >= 1u && nc.returns[0] != 0u) {
                applied = true;
                via_gameui = false;
            } else if (st == VISE_ERR_UNAVAILABLE) {
                any_retryable = true;
            }
        }
        if (applied) {
            rt.applied_labels[item.hash] = VfsRuntime::AppliedLabel{item.value, via_gameui};
        } else {
            ++failed_count;
        }
    }

    if (any_retryable && ++rt.labels_sync_tries < 15u) {
        return;
    }
    rt.labels_sync_needed = false;
    if (failed_count > 0u && !have_gameui && !rt.labels_unavail_logged) {
        rt.labels_unavail_logged = true;
        log_msg(rt.host, VISE_LOG_WARN,
                "[vise-vfs] labels: GameUI text lookup hook unavailable (check game_ui_text in vise.ini); "
                "new package labels cannot be added without it");
    }
    if (!desired.empty() || !ops.to_clear.empty()) {
        const bool warn = merge_report.overlaps > 0u || merge_report.capped > 0u || failed_count > 0u;
        log_msg(rt.host, warn ? VISE_LOG_WARN : VISE_LOG_INFO,
                pl::format_merge_summary(merge_report, rt.applied_labels.size()));
        for (const std::string& message : merge_report.messages) {
            log_msg(rt.host, VISE_LOG_WARN, "[vise-vfs] labels (" + merge_report.language + "): " + message);
        }
        if (merge_report.dropped_messages > 0u) {
            log_msg(rt.host, VISE_LOG_WARN,
                    "[vise-vfs] labels (" + merge_report.language + "): " +
                        std::to_string(merge_report.dropped_messages) + " more line(s) not shown");
        }
        const std::string payload =
            "{\"language\":\"" + merge_report.language + "\",\"applied\":" +
            std::to_string(rt.applied_labels.size()) + ",\"packages\":" +
            std::to_string(merge_report.packages_contributing) + "}";
        emit_vfs_event(rt.host, "vise.vfs.labels_updated", payload);
    }
}

void clear_all_package_labels(VfsRuntime& rt) noexcept {
    if (rt.applied_labels.empty()) {
        return;
    }
    vise_gameui_api_v1 gameui{};
    const bool have_gameui = query_gameui_text_api(gameui);
    if (have_gameui) {
        for (const auto& [hash, entry] : rt.applied_labels) {
            if (entry.via_gameui) {
                (void)gameui.text_clear(gameui.ctx, hash);
            }
        }
    }
    rt.applied_labels.clear();
    rt.label_catalog = {};
    rt.labels_sync_needed = false;
}

constexpr const char* kTitleExeName = "game_scarlett_master.exe";

std::string path_to_utf8(const std::filesystem::path& p) {
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

bool has_title_exe(const std::filesystem::path& dir) {
    std::error_code ec;
    return dir.is_absolute() && std::filesystem::is_regular_file(dir / kTitleExeName, ec);
}

void VISE_TMG_CALL on_table_merge_log(void* user, int32_t level, const char* message_utf8) {
    auto* rt = static_cast<VfsRuntime*>(user);
    if (rt == nullptr || message_utf8 == nullptr) return;
    const vise_log_level_t lv = level >= 2 ? VISE_LOG_ERROR : (level == 1 ? VISE_LOG_WARN : VISE_LOG_INFO);
    log_msg(rt->host, lv, message_utf8);
}

#ifdef _WIN32
vise_table_merge_run_v1_fn resolve_table_merge_helper(VfsRuntime& rt) {
    if (rt.table_merge_run_fn != nullptr) {
        return rt.table_merge_run_fn;
    }
    const std::filesystem::path dll_path = rt.plugin_dir / L"vise_table_merge.dll";
    HMODULE mod = LoadLibraryW(dll_path.c_str());
    if (mod == nullptr) {
        mod = LoadLibraryW(L"vise_table_merge.dll");
    }
    if (mod == nullptr) {
        if (!rt.table_merge_dll_missing_logged) {
            rt.table_merge_dll_missing_logged = true;
            log_msg(rt.host, VISE_LOG_WARN,
                    "[vise-vfs] table merge: helper vise_table_merge.dll not found next to vise-vfs.asi; skipping table merge");
        }
        return nullptr;
    }
    auto fn = reinterpret_cast<vise_table_merge_run_v1_fn>(
        GetProcAddress(mod, "vise_table_merge_run_v1"));
    if (fn == nullptr) {
        FreeLibrary(mod);
        if (!rt.table_merge_dll_missing_logged) {
            rt.table_merge_dll_missing_logged = true;
            log_msg(rt.host, VISE_LOG_WARN,
                    "[vise-vfs] table merge: vise_table_merge.dll missing vise_table_merge_run_v1 export");
        }
        return nullptr;
    }
    rt.table_merge_dll = mod;
    rt.table_merge_run_fn = fn;
    rt.table_merge_run_v2_fn = reinterpret_cast<vise_table_merge_run_v2_fn>(
        GetProcAddress(mod, "vise_table_merge_run_v2"));
    rt.table_merge_run_v3_fn = reinterpret_cast<vise_table_merge_run_v3_fn>(
        GetProcAddress(mod, "vise_table_merge_run_v3"));
    return fn;
}

// One line when the tints are asked for and the helper has no vise_table_merge_run_v3.
void log_no_tints_helper(VfsRuntime& rt) {
    if (rt.config.allow_unsigned_archives && !rt.table_merge_v3_missing_logged) {
        rt.table_merge_v3_missing_logged = true;
        log_msg(rt.host, VISE_LOG_WARN,
                "[vise-vfs] tints: vise_table_merge.dll has no vise_table_merge_run_v3 export (an older helper); "
                "the tints are not served");
    }
}

// Asks vise_core to switch the title's archive signature check off in memory
// (vise_core_archive_signature_check_off_v1): the core finds it by its bytes and
// patches it with its own patcher. `where` gives its RVA, `why` why it stays on.
bool signature_check_off(std::string& why, std::string& where) {
    using CheckOffFn = int(VISE_CALL*)(char* out_detail, uint32_t cap);
    HMODULE core = GetModuleHandleW(L"vise_core.dll");
    FARPROC proc = core != nullptr ? GetProcAddress(core, "vise_core_archive_signature_check_off_v1") : nullptr;
    if (proc == nullptr) {
        why = "vise_core.dll has no vise_core_archive_signature_check_off_v1 export";
        return false;
    }
    CheckOffFn fn = nullptr;
    static_assert(sizeof(fn) == sizeof(proc));
    std::memcpy(&fn, &proc, sizeof(fn));
    char detail[256] = {};
    const bool off = fn(detail, static_cast<uint32_t>(sizeof detail)) != 0;
    (off ? where : why) = detail;
    return off;
}
#endif

// Where the helper writes common.rpf rebuilt with the tints: <root>/g/common.rpf.
std::filesystem::path archives_dir(const VfsRuntime& rt) {
    return rt.mods_dir / ".vise_cache" / "archives";
}

// What the helper does with the packages' tints in this scan (VISE_TABLE_MERGE_TINTS_*):
// common.rpf is rebuilt at the initial scan only; a Rescan builds the list to compare.
int32_t tints_mode(const VfsRuntime& rt, bool initial) {
    if (!rt.config.allow_unsigned_archives) {
        return VISE_TABLE_MERGE_TINTS_SKIP;
    }
    return initial && rt.config.allow_rpf_overrides ? VISE_TABLE_MERGE_TINTS_ARCHIVE : VISE_TABLE_MERGE_TINTS_HASH;
}

// Whether mods/.vise_cache, archives or g (where the rebuilt common.rpf goes) is a link:
// then nothing there is removed.
bool archives_linked(const VfsRuntime& rt) {
    const std::filesystem::path g = archives_dir(rt) / "g";
    return vise::mod_package::is_link_or_reparse_point(g.parent_path().parent_path()) ||
           vise::mod_package::is_link_or_reparse_point(g.parent_path()) ||
           vise::mod_package::is_link_or_reparse_point(g);
}

// After the helper ran: at the initial scan, the rebuilt common.rpf's folder becomes a
// package overrides root (confirm_tints_archive keeps it once the scan indexed it and
// the archive signature check is off); at a Rescan, a log line when the tints changed.
void serve_tints_archive(VfsRuntime& rt, const char* label, bool initial, bool built, bool written,
                         std::uint64_t hash) {
    const std::string tag = std::string("[vise-vfs] tints (") + label + "): ";
    if (!initial) {
        if (hash != rt.archive_tints_hash) {
            log_msg(rt.host, VISE_LOG_WARN,
                    tag + "the tints changed; common.rpf is rebuilt at startup only, so they apply after a restart");
        }
        return;
    }
    const std::filesystem::path file = archives_dir(rt) / "g" / "common.rpf";
    rt.archive_root.clear();
    // The tints seen at startup, served or not: a Rescan warns only when they change.
    rt.archive_tints_hash = hash;
    std::error_code ec;
    // Through a link in mods/.vise_cache/archives/g or above it, nothing is removed.
    const bool linked = archives_linked(rt);
    const auto remove_file = [&] {
        if (!linked) {
            std::filesystem::remove(file, ec);
        }
    };
    const auto not_served = [&](const std::string& why) {
        log_msg(rt.host, VISE_LOG_WARN, tag + why + "; the tints are not served");
        remove_file();
    };
    if (!written) {
        if (built && rt.config.allow_unsigned_archives && !rt.config.allow_rpf_overrides) {
            not_served("allow_rpf_overrides is off, so a rebuilt common.rpf cannot be served");
            return;
        }
        // The helper logged why when it could not write it.
        remove_file();
        return;
    }
    // A loose mods/g/common.rpf (a file, not a link: the scan skips links) comes first in
    // Layer 1, so the title would not load the rebuilt one: the check stays on.
    if (const std::filesystem::path loose = rt.mods_dir / "g" / "common.rpf";
        std::filesystem::is_regular_file(loose, ec) && !vise::mod_package::is_link_or_reparse_point(loose)) {
        not_served("a loose mods/g/common.rpf replaces it");
        return;
    }
#ifdef _WIN32
    rt.archive_root = archives_dir(rt);
#else
    not_served("the archive signature check is switched off on Windows only");
#endif
}

// Merges the packages' shared-table contributions into copies of the stock entries,
// read from the title's own archives via the companion vise_table_merge.dll helper,
// and writes them to mods/.vise_cache/tables/.
// Returns the package stream roots with that folder first when it serves anything, so
// a merged table wins over a package's whole copy and loses to a loose mods/stream/ file.
// Where the merged tables the title opens by path go (a Layer 1 root: <mount>/<path>).
std::filesystem::path table_paths_dir(const VfsRuntime& rt) {
    return rt.mods_dir / ".vise_cache" / "table-paths";
}

// The stream root of the stock entries under new keys; the helper writes addon/ in it.
std::filesystem::path entries_dir(const VfsRuntime& rt) {
    return rt.mods_dir / ".vise_cache" / "entries";
}

// True when `dir` is not below `root`, or `root` or a folder from it down to `dir` is a link or
// a reparse point: nothing is removed through it.
bool linked_folder_below(const std::filesystem::path& root, const std::filesystem::path& dir) {
    const std::filesystem::path rel = dir.lexically_relative(root);
    if (rel.empty() || *rel.begin() == ".." || vise::mod_package::is_link_or_reparse_point(root)) {
        return true;
    }
    std::filesystem::path p = root;
    for (const std::filesystem::path& part : rel) {
        p /= part;
        if (vise::mod_package::is_link_or_reparse_point(p)) {
            return true;
        }
    }
    return false;
}

// The package views of a request; `storage` keeps the UTF-8 paths they point to.
std::vector<vise_table_merge_pkg_v1> package_views(const std::vector<PackageTablesRoot>& roots,
                                                   std::vector<std::string>& storage) {
    storage.clear();
    storage.reserve(roots.size());
    for (const auto& p : roots) {
        storage.push_back(path_to_utf8(p.tables_dir));
    }
    std::vector<vise_table_merge_pkg_v1> views;
    views.reserve(roots.size());
    for (size_t i = 0; i < roots.size(); ++i) {
        views.push_back(vise_table_merge_pkg_v1{roots[i].package_id.c_str(), storage[i].c_str()});
    }
    return views;
}

// The package overrides roots: the rebuilt common.rpf's folder first when it is served,
// then the merged tables' Layer 1 root when it serves any.
std::vector<std::filesystem::path> override_roots(const VfsRuntime& rt,
                                                  const std::vector<std::filesystem::path>& roots) {
    std::vector<std::filesystem::path> out;
    if (!rt.archive_root.empty()) {
        out.push_back(rt.archive_root);
    }
    if (rt.table_paths_served) {
        out.push_back(table_paths_dir(rt));
    }
    out.insert(out.end(), roots.begin(), roots.end());
    return out;
}

std::vector<std::filesystem::path> merge_tables(VfsRuntime& rt, const PackageVfsRoots& roots, const char* label,
                                                bool initial) {
    std::vector<std::filesystem::path> stream = roots.stream;
    const std::filesystem::path out_dir = rt.mods_dir / ".vise_cache" / "tables";
    const std::filesystem::path paths_dir = table_paths_dir(rt);
    const std::filesystem::path entries_out_dir = entries_dir(rt) / "addon";
    const bool had_any = rt.tables_served || rt.table_paths_served;
    const bool want_tables = rt.config.enable_table_merge && !roots.tables.empty();
    const bool want_entries = rt.config.enable_stock_entries && !roots.entries.empty();
    const bool need_helper = want_tables || want_entries || had_any || rt.entries_served;
    if (!need_helper) {
        std::error_code ec;
        const std::filesystem::path cache_dir = rt.mods_dir / ".vise_cache";
        for (const auto& dir : {out_dir, paths_dir, entries_out_dir}) {
            if (std::filesystem::exists(dir, ec) && !linked_folder_below(cache_dir, dir)) {
                std::filesystem::remove_all(dir, ec);
            }
        }
        rt.tables_served = false;
        rt.table_paths_served = false;
        rt.entries_served = false;
        serve_tints_archive(rt, label, initial, false, false, 0u);
        return stream;
    }

    if ((want_tables || want_entries) && rt.title_root.empty()) {
        std::string tried;
        rt.title_root = find_title_root(rt, tried);
        if (rt.title_root.empty()) {
            log_msg(rt.host, VISE_LOG_WARN,
                    std::string("[vise-vfs] ") + (want_tables ? "table merge" : "stock entries") +
                        ": game folder not found; set VISE_GAME_DIR to it; tried:" + tried);
        }
    }

#ifdef _WIN32
    auto run_fn = resolve_table_merge_helper(rt);
    if (run_fn == nullptr) {
        rt.tables_served = false;
        rt.table_paths_served = false;
        rt.entries_served = false;
        serve_tints_archive(rt, label, initial, false, false, 0u);
        return stream;
    }

    const std::string title_root_u8 = path_to_utf8(rt.title_root);
    const std::string out_dir_u8 = path_to_utf8(out_dir);
    const std::string paths_dir_u8 = path_to_utf8(paths_dir);
    std::vector<std::string> dir_storage;
    const std::vector<vise_table_merge_pkg_v1> pkg_views = package_views(roots.tables, dir_storage);

    if (rt.table_merge_run_v2_fn != nullptr) {
        const std::string entries_out_u8 = path_to_utf8(entries_out_dir);
        std::vector<std::string> entry_storage;
        const std::vector<vise_table_merge_pkg_v1> entry_views = package_views(roots.entries, entry_storage);
        const std::string archive_u8 = path_to_utf8(archives_dir(rt) / "g" / "common.rpf");

        // The v2 fields, shared by the v2 and v3 requests (same names, same order).
        const auto fill = [&](auto& req) {
            req.struct_size = sizeof(req);
            req.title_root_utf8 = title_root_u8.c_str();
            req.out_dir_utf8 = out_dir_u8.c_str();
            req.table_paths_dir_utf8 = paths_dir_u8.c_str();
            req.label_utf8 = label;
            req.packages = pkg_views.empty() ? nullptr : pkg_views.data();
            req.package_count = pkg_views.size();
            req.enable_table_merge = rt.config.enable_table_merge ? 1 : 0;
            req.had_tables_served = had_any ? 1 : 0;
            req.log_fn = &on_table_merge_log;
            req.log_user = &rt;
            req.entry_packages = entry_views.empty() ? nullptr : entry_views.data();
            req.entry_package_count = entry_views.size();
            req.entries_out_dir_utf8 = entries_out_u8.c_str();
            req.enable_stock_entries = rt.config.enable_stock_entries ? 1 : 0;
            req.had_entries_served = rt.entries_served ? 1 : 0;
        };
        if (rt.table_merge_run_v3_fn != nullptr) {
            vise_table_merge_request_v3 req{};
            fill(req);
            req.abi_version = VISE_TABLE_MERGE_ABI_VERSION_3;
            req.tints_mode = tints_mode(rt, initial);
            req.tints_archive_utf8 = archive_u8.c_str();

            vise_table_merge_result_v3 res{};
            res.struct_size = sizeof(res);
            const int32_t ok = rt.table_merge_run_v3_fn(&req, &res);
            rt.tables_served = (ok != 0 && res.tables_served != 0);
            rt.table_paths_served = (ok != 0 && res.table_paths_served != 0);
            rt.entries_served = (ok != 0 && res.entries_served != 0);
            serve_tints_archive(rt, label, initial, ok != 0 && res.tints_built != 0,
                                ok != 0 && res.tints_archive_written != 0, ok != 0 ? res.tints_hash : 0u);
        } else {
            log_no_tints_helper(rt);
            vise_table_merge_request_v2 req{};
            fill(req);
            req.abi_version = VISE_TABLE_MERGE_ABI_VERSION_2;

            vise_table_merge_result_v2 res{};
            res.struct_size = sizeof(res);
            const int32_t ok = rt.table_merge_run_v2_fn(&req, &res);
            rt.tables_served = (ok != 0 && res.tables_served != 0);
            rt.table_paths_served = (ok != 0 && res.table_paths_served != 0);
            rt.entries_served = (ok != 0 && res.entries_served != 0);
            serve_tints_archive(rt, label, initial, false, false, 0u);
        }
    } else {
        if (want_entries && !rt.table_merge_v2_missing_logged) {
            rt.table_merge_v2_missing_logged = true;
            log_msg(rt.host, VISE_LOG_WARN,
                    "[vise-vfs] stock entries: vise_table_merge.dll has no vise_table_merge_run_v2 export (an older "
                    "helper); none served");
        }
        log_no_tints_helper(rt);
        vise_table_merge_request_v1 req{};
        req.struct_size = sizeof(req);
        req.abi_version = VISE_TABLE_MERGE_ABI_VERSION;
        req.title_root_utf8 = title_root_u8.c_str();
        req.out_dir_utf8 = out_dir_u8.c_str();
        req.table_paths_dir_utf8 = paths_dir_u8.c_str();
        req.label_utf8 = label;
        req.packages = pkg_views.empty() ? nullptr : pkg_views.data();
        req.package_count = pkg_views.size();
        req.enable_table_merge = rt.config.enable_table_merge ? 1 : 0;
        req.had_tables_served = had_any ? 1 : 0;
        req.log_fn = &on_table_merge_log;
        req.log_user = &rt;

        vise_table_merge_result_v1 res{};
        res.struct_size = sizeof(res);
        const int32_t ok = run_fn(&req, &res);
        rt.tables_served = (ok != 0 && res.tables_served != 0);
        rt.table_paths_served = (ok != 0 && res.table_paths_served != 0);
        rt.entries_served = false;
        serve_tints_archive(rt, label, initial, false, false, 0u);
    }
#else
    rt.tables_served = false;
    rt.table_paths_served = false;
    rt.entries_served = false;
    serve_tints_archive(rt, label, initial, false, false, 0u);
#endif

    // The stock entries under new keys come next: before the packages' own stream folders,
    // after the merged tables (they never share a number with a table).
    if (rt.entries_served) {
        stream.insert(stream.begin(), entries_dir(rt));
    }
    if (rt.tables_served) {
        stream.insert(stream.begin(), out_dir);
    }
    return stream;
}

bool parse_patch_mask_u64(std::string_view raw, std::uint64_t& out) noexcept {
    out = 0u;
    if (raw.empty() || raw.size() > 20u) {
        return false;
    }
    int base = 10;
    if (raw.size() > 2u && raw[0] == '0' && (raw[1] == 'x' || raw[1] == 'X')) {
        base = 16;
        raw.remove_prefix(2u);
    }
    if (raw.empty()) {
        return false;
    }
    std::uint64_t value = 0u;
    for (const char ch : raw) {
        unsigned digit = 0u;
        if (ch >= '0' && ch <= '9') {
            digit = static_cast<unsigned>(ch - '0');
        } else if (base == 16 && ch >= 'a' && ch <= 'f') {
            digit = static_cast<unsigned>(ch - 'a' + 10);
        } else if (base == 16 && ch >= 'A' && ch <= 'F') {
            digit = static_cast<unsigned>(ch - 'A' + 10);
        } else {
            return false;
        }
        if (value > (std::numeric_limits<std::uint64_t>::max() - digit) / static_cast<std::uint64_t>(base)) {
            return false;
        }
        value = value * static_cast<std::uint64_t>(base) + digit;
    }
    out = value;
    return true;
}

void collect_active_patch_files_for_conflicts(
    const std::filesystem::path& root,
    const std::filesystem::path& dir,
    const std::string& prefix,
    std::vector<std::pair<std::string, std::filesystem::path>>& found,
    std::size_t depth = 0u) {
    if (depth > 4u || found.size() >= 256u) {
        return;
    }
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec) || ec) {
        return;
    }
    std::error_code link_ec;
    if (std::filesystem::is_symlink(dir, link_ec) && !link_ec) {
        return;
    }
    std::filesystem::directory_iterator it(dir, std::filesystem::directory_options::skip_permission_denied, ec);
    const std::filesystem::directory_iterator end{};
    for (; !ec && it != end && found.size() < 256u; it.increment(ec)) {
        const auto& entry = *it;
        std::error_code entry_ec;
        if (entry.is_symlink(entry_ec) && !entry_ec) {
            continue;
        }
        if (entry.is_directory(entry_ec) && !entry_ec) {
            const std::string dir_name = vise_vfs::patch_store_detail::ascii_lower_copy(
                vise_vfs::patch_store_detail::path_to_utf8(entry.path().filename()));
            if (dir_name.empty() || dir_name.front() == '.' || dir_name == ".disabled") {
                continue;
            }
            if (vise_vfs::patch_store_detail::within_root(entry.path(), root)) {
                collect_active_patch_files_for_conflicts(root, entry.path(), prefix, found, depth + 1u);
            }
            continue;
        }
        entry_ec.clear();
        if (!entry.is_regular_file(entry_ec) || entry_ec) {
            continue;
        }
        const std::string leaf = vise_vfs::patch_store_detail::ascii_lower_copy(
            vise_vfs::patch_store_detail::path_to_utf8(entry.path().filename()));
        if (leaf.size() < 12u || leaf.compare(leaf.size() - 12u, 12u, ".vpatch.json") != 0) {
            continue;
        }
        if (vise_vfs::patch_store_detail::contains_control(leaf) ||
            vise_vfs::patch_store_detail::has_dotdot(leaf) ||
            !vise_vfs::patch_store_detail::within_root(entry.path(), root)) {
            continue;
        }
        std::error_code rel_ec;
        const std::filesystem::path rel = std::filesystem::relative(entry.path(), root, rel_ec);
        if (rel_ec) {
            continue;
        }
        std::string rel_utf8 = prefix.empty()
            ? vise_vfs::patch_store_detail::path_to_utf8(rel)
            : (prefix + "/" + vise_vfs::patch_store_detail::path_to_generic_utf8(rel));
        if (rel_utf8.empty() || vise_vfs::patch_store_detail::contains_control(rel_utf8) ||
            vise_vfs::patch_store_detail::has_dotdot(rel_utf8)) {
            continue;
        }
        found.emplace_back(std::move(rel_utf8), entry.path());
    }
}

void scan_static_patch_conflicts(VfsRuntime& rt,
                                 const std::vector<vise_vfs::xml_presets::PresetRoot>& extra_roots,
                                 std::size_t files_ok) {
    {
        std::lock_guard lock(rt.patch_telemetry_mutex);
        rt.patch_conflicts.clear();
        rt.patch_conflicts_total = 0u;
        rt.patch_applied_targets.clear();
        rt.patch_binary_skips = 0u;
        rt.patch_runtime_failures = 0u;
    }
    if (files_ok < 2u) {
        return;
    }

    std::error_code ec;
    const std::filesystem::path canon_mods = std::filesystem::weakly_canonical(rt.mods_dir, ec);
    const std::filesystem::path scan_root = ec ? rt.mods_dir : canon_mods;
    ec.clear();

    std::vector<std::pair<std::string, std::filesystem::path>> found;
    const bool mods_is_dir = std::filesystem::is_directory(scan_root, ec) && !ec &&
                             !(std::filesystem::is_symlink(rt.mods_dir, ec) && !ec);
    if (mods_is_dir) {
        collect_active_patch_files_for_conflicts(scan_root, scan_root / "patches", {}, found);
        ec.clear();
        std::filesystem::directory_iterator top(scan_root, std::filesystem::directory_options::skip_permission_denied, ec);
        const std::filesystem::directory_iterator end{};
        for (; !ec && top != end && found.size() < 256u; top.increment(ec)) {
            const auto& entry = *top;
            std::error_code entry_ec;
            if (entry.is_symlink(entry_ec) || entry_ec || !entry.is_directory(entry_ec) || entry_ec) {
                continue;
            }
            const std::string name = vise_vfs::patch_store_detail::ascii_lower_copy(
                vise_vfs::patch_store_detail::path_to_utf8(entry.path().filename()));
            if (name.empty() || name.front() == '.' || name == "patches" || name == "stream" ||
                name == "textures") {
                continue;
            }
            collect_active_patch_files_for_conflicts(scan_root, entry.path() / "patches", {}, found);
        }
    }
    for (const auto& extra : extra_roots) {
        if (extra.dir.empty() || found.size() >= 256u) {
            continue;
        }
        std::error_code extra_ec;
        if ((std::filesystem::is_symlink(extra.dir, extra_ec) && !extra_ec) ||
            !std::filesystem::is_directory(extra.dir, extra_ec) || extra_ec) {
            continue;
        }
        const std::filesystem::path canon_extra = std::filesystem::weakly_canonical(extra.dir, extra_ec);
        const std::filesystem::path extra_root = extra_ec ? extra.dir : canon_extra;
        const std::string norm_prefix = vise_vfs::patch_store_detail::normalize_prefix(extra.prefix);
        if (!norm_prefix.empty() &&
            (vise_vfs::patch_store_detail::contains_control(norm_prefix) ||
             vise_vfs::patch_store_detail::has_dotdot(norm_prefix))) {
            continue;
        }
        collect_active_patch_files_for_conflicts(extra_root, extra_root, norm_prefix, found);
    }
    if (found.size() < 2u) {
        return;
    }

    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    found.erase(std::unique(found.begin(), found.end(),
                            [](const auto& a, const auto& b) { return a.first == b.first; }),
                found.end());

    std::map<std::string, std::vector<vise_vfs::xml_patch::PatchDocument>> by_target;
    for (const auto& item : found) {
        bool enabled_by_preset = true;
        {
            std::lock_guard lock(rt.preset_mutex);
            if (rt.presets_scanned) {
                enabled_by_preset = rt.preset_registry.is_patch_file_enabled(item.first);
            }
        }
        if (!enabled_by_preset) {
            continue;
        }
        std::error_code sz_ec;
        const auto fsize = std::filesystem::file_size(item.second, sz_ec);
        if (sz_ec || fsize > vise_vfs::kMaxPatchFileBytes) {
            continue;
        }
        std::ifstream in(item.second, std::ios::binary);
        if (!in.is_open()) {
            continue;
        }
        std::string raw(static_cast<std::size_t>(fsize), '\0');
        if (fsize > 0u) {
            in.read(raw.data(), static_cast<std::streamsize>(fsize));
            if (in.gcount() != static_cast<std::streamsize>(fsize)) {
                continue;
            }
        }
        if (!vise_vfs::patch_store_detail::top_level_enabled(raw)) {
            continue;
        }
        vise_vfs::xml_patch::PatchDocument doc;
        std::string err;
        if (vise_vfs::xml_patch::parse_patch_document(raw, item.first, doc, err)) {
            by_target[doc.target].push_back(std::move(doc));
        }
    }

    struct BitTouch {
        std::string mod;
        std::uint64_t sets = 0u;
        std::uint64_t clears = 0u;
    };

    std::lock_guard lock(rt.patch_telemetry_mutex);
    for (auto& [target, docs] : by_target) {
        if (docs.size() < 2u) {
            continue;
        }
        vise_vfs::xml_patch::sort_patches(docs);
        std::map<std::pair<std::string, std::string>, std::string> writers;
        std::map<std::string, std::string> removed;
        std::map<std::pair<std::string, std::string>, std::vector<BitTouch>> bits;

        for (const auto& doc : docs) {
            for (const auto& op : doc.ops) {
                const auto rem_it = removed.find(op.path);
                if (rem_it != removed.end() && rem_it->second != doc.mod) {
                    if (op.op == "remove_node") {
                        record_patch_conflict_locked(rt, VfsRuntime::RecordedPatchConflict{
                            target, rem_it->second, doc.mod, "#node", op.path, "remove_node"});
                    }
                    continue;
                }
                if (op.op == "set_attr") {
                    const std::string field = "@" + op.attr;
                    const auto key = std::make_pair(op.path, field);
                    const auto it = writers.find(key);
                    if (it != writers.end() && it->second != doc.mod) {
                        record_patch_conflict_locked(rt, VfsRuntime::RecordedPatchConflict{
                            target, it->second, doc.mod, field, op.path, "set_attr"});
                    }
                    writers[key] = doc.mod;
                } else if (op.op == "set_text") {
                    const std::string field = "#text";
                    const auto key = std::make_pair(op.path, field);
                    const auto it = writers.find(key);
                    if (it != writers.end() && it->second != doc.mod) {
                        record_patch_conflict_locked(rt, VfsRuntime::RecordedPatchConflict{
                            target, it->second, doc.mod, field, op.path, "set_text"});
                    }
                    writers[key] = doc.mod;
                } else if (op.op == "remove_node") {
                    const std::string field = "#node";
                    const auto key = std::make_pair(op.path, field);
                    const auto it = writers.find(key);
                    if (it != writers.end() && it->second != doc.mod) {
                        record_patch_conflict_locked(rt, VfsRuntime::RecordedPatchConflict{
                            target, it->second, doc.mod, field, op.path, "remove_node"});
                    }
                    writers[key] = doc.mod;
                    removed[op.path] = doc.mod;
                } else if (op.op == "bitset_set" || op.op == "bitset_clear") {
                    std::uint64_t mask = 0u;
                    if (!parse_patch_mask_u64(op.mask, mask)) {
                        continue;
                    }
                    const std::string field = (op.has_attr && !op.attr.empty()) ? ("@" + op.attr) : "#text";
                    const bool setting = (op.op == "bitset_set");
                    auto& touches = bits[std::make_pair(op.path, field)];
                    for (const auto& touch : touches) {
                        if (touch.mod == doc.mod) {
                            continue;
                        }
                        const std::uint64_t overlap = setting ? (mask & touch.clears) : (mask & touch.sets);
                        if (overlap != 0u) {
                            record_patch_conflict_locked(rt, VfsRuntime::RecordedPatchConflict{
                                target, touch.mod, doc.mod, field, op.path, "bitset overlap"});
                        }
                    }
                    bool updated = false;
                    for (auto& touch : touches) {
                        if (touch.mod == doc.mod) {
                            if (setting) {
                                touch.sets |= mask;
                            } else {
                                touch.clears |= mask;
                            }
                            updated = true;
                            break;
                        }
                    }
                    if (!updated) {
                        BitTouch created{};
                        created.mod = doc.mod;
                        if (setting) {
                            created.sets = mask;
                        } else {
                            created.clears = mask;
                        }
                        touches.push_back(std::move(created));
                    }
                }
            }
        }
    }
}

void scan_xml_patches(VfsRuntime& rt,
                      const std::vector<vise_vfs::xml_presets::PresetRoot>& extra_roots) {
    rt.patch_store.set_log(&on_patch_log, &rt);
    rt.patch_store.set_log_conflicts(rt.config.log_patch_conflicts);
    if (!rt.config.enable_xml_patches) {
        rt.patch_store.clear();
        {
            std::lock_guard lock(rt.patch_telemetry_mutex);
            rt.patch_conflicts.clear();
            rt.patch_conflicts_total = 0u;
            rt.patch_applied_targets.clear();
            rt.patch_binary_skips = 0u;
            rt.patch_runtime_failures = 0u;
        }
        rt.hook.set_patch_store(nullptr);
        log_msg(rt.host, VISE_LOG_INFO, "[vise-vfs] xml patches disabled");
        return;
    }
    const auto st = rt.patch_store.scan(rt.mods_dir, extra_roots);
    scan_static_patch_conflicts(rt, extra_roots, st.files_ok);
    rt.hook.set_patch_store(&rt.patch_store);
    log_patch_scan(rt, st);
}

#ifdef _WIN32
std::filesystem::path current_module_dir() {
    HMODULE mod = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&current_module_dir),
            &mod) || mod == nullptr) {
        return std::filesystem::current_path();
    }
    wchar_t path_buf[MAX_PATH * 4u]{};
    const DWORD len = GetModuleFileNameW(mod, path_buf, static_cast<DWORD>(std::size(path_buf)));
    if (len == 0u || len >= std::size(path_buf)) {
        return std::filesystem::current_path();
    }
    return std::filesystem::path(path_buf).parent_path();
}
#else
std::filesystem::path current_module_dir() {
    return std::filesystem::current_path();
}
#endif

std::filesystem::path utf8_to_path(std::string_view utf8) {
    return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

std::filesystem::path resolve_base_dir(const std::filesystem::path& plugin_dir) {
    const auto u8_leaf = plugin_dir.filename().u8string();
    const std::string_view leaf(
        reinterpret_cast<const char*>(u8_leaf.data()), u8_leaf.size());
    const std::string lower = vise_vfs::detail::to_lower_ascii(leaf);
    if (lower == "plugins" && plugin_dir.has_parent_path()) {
        return plugin_dir.parent_path();
    }
    return plugin_dir;
}

std::filesystem::path resolve_host_root_or_base(const vise_host_api_v1* host,
                                                const std::filesystem::path& plugin_dir) {
    if (host != nullptr) {
        vise_host_info_v1 hi{};
        hi.size = sizeof(hi);
        if (vise::Host(host).host_info(&hi) == VISE_OK &&
            hi.runner_root.data != nullptr && hi.runner_root.len > 0u) {
            return utf8_to_path(std::string_view(hi.runner_root.data, hi.runner_root.len));
        }
    }
#ifdef _WIN32
    HMODULE core = GetModuleHandleW(L"vise_core.dll");
    FARPROC proc = core != nullptr ? GetProcAddress(core, "vise_core_get_host_info_v1") : nullptr;
    if (proc != nullptr) {
        using HostInfoFn = vise_status_t(VISE_CALL*)(vise_host_info_v1*);
        HostInfoFn fn = nullptr;
        static_assert(sizeof(fn) == sizeof(proc));
        std::memcpy(&fn, &proc, sizeof(fn));
        vise_host_info_v1 hi{};
        hi.size = sizeof(hi);
        if (fn(&hi) == VISE_OK && hi.runner_root.data != nullptr && hi.runner_root.len > 0u) {
            return utf8_to_path(std::string_view(hi.runner_root.data, hi.runner_root.len));
        }
    }
#endif
    return resolve_base_dir(plugin_dir);
}

void configure_runtime_paths(VfsRuntime& rt) {
    rt.plugin_dir = current_module_dir();
    rt.base_dir = resolve_host_root_or_base(rt.host, rt.plugin_dir);

    // Load optional vise-vfs.ini from base_dir or plugin_dir
    bool found_cfg = false;
    rt.config = vise_vfs::load_config_file(rt.base_dir / "vise-vfs.ini", &found_cfg);
    if (!found_cfg) {
        rt.config = vise_vfs::load_config_file(rt.plugin_dir / "vise-vfs.ini", &found_cfg);
    }

    const std::filesystem::path mods_rel = utf8_to_path(rt.config.mods_dir);
    rt.mods_dir = mods_rel.is_absolute() ? mods_rel : (rt.base_dir / mods_rel);

    const std::filesystem::path stream_rel = utf8_to_path(rt.config.stream_dir);
    rt.stream_dir = stream_rel.is_absolute() ? stream_rel : (rt.base_dir / stream_rel);

    const std::filesystem::path packages_rel = utf8_to_path(rt.config.packages_dir);
    rt.packages_dir = packages_rel.is_absolute() ? packages_rel : (rt.base_dir / packages_rel);

    if (!found_cfg && rt.host != nullptr) {
        vise_host_info_v1 hi{};
        hi.size = sizeof(hi);
        if (vise::Host(rt.host).host_info(&hi) == VISE_OK) {
            if (hi.mods_dir.data != nullptr && hi.mods_dir.len > 0u) {
                rt.mods_dir = utf8_to_path(std::string_view(hi.mods_dir.data, hi.mods_dir.len));
                rt.stream_dir = rt.mods_dir / "stream";
            }
            if (hi.packages_dir.data != nullptr && hi.packages_dir.len > 0u) {
                rt.packages_dir = utf8_to_path(std::string_view(hi.packages_dir.data, hi.packages_dir.len));
            }
        }
    }
}

std::vector<std::filesystem::path> collect_package_override_roots(const VfsRuntime& rt) {
    std::vector<std::filesystem::path> overrides;
    if (!rt.config.enable_package_assets || rt.packages_dir.empty()) {
        return overrides;
    }
    const auto scan = vise::mod_package::scan_packages(rt.packages_dir);
    if (!scan.root_error.empty()) {
        return overrides;
    }
    for (const auto& entry : scan.active) {
        if (!entry.valid || entry.disabled) {
            continue;
        }
        if (auto dir = vise::mod_package::package_subdir_if_valid(entry, "overrides"); !dir.empty()) {
            overrides.push_back(std::move(dir));
        }
    }
    return overrides;
}

void publish_stream_awc_overrides(VfsRuntime& rt, const vise_vfs::StreamScanStats& stream_stats) {
    if (rt.config.enable_stream_overrides) {
        rt.index.set_awc_bank_overrides(stream_stats.awc_bank_overrides);
        if (!stream_stats.awc_bank_overrides.empty()) {
            log_msg(rt.host, VISE_LOG_INFO,
                    "[vise-vfs] routed " + std::to_string(stream_stats.awc_bank_overrides.size()) +
                        " loose .awc bank(s) from mods/stream/ to Layer 1 VFS (audio:/sfx/*)");
        }
    } else {
        rt.index.set_awc_bank_overrides({});
    }
}

void VISE_CALL menu_on_toggle_enabled(void* user, int32_t enabled) {
    auto* rt = static_cast<VfsRuntime*>(user);
    if (rt == nullptr) {
        return;
    }
    const bool on = (enabled != 0);
    rt->index.set_enabled(on);
    rt->menu_stats_dirty.store(true, std::memory_order_release);
    log_msg(rt->host, VISE_LOG_INFO,
            std::string("[vise-vfs] loose-file redirection ") + (on ? "ENABLED" : "DISABLED"));
}

void VISE_CALL menu_on_toggle_stream_enabled(void* user, int32_t enabled) {
    auto* rt = static_cast<VfsRuntime*>(user);
    if (rt == nullptr) {
        return;
    }
    const bool on = (enabled != 0);
    rt->stream_index.set_enabled(on);
    rt->index.set_awc_overrides_enabled(on);
    if (on) {
        rt->stream_sync_needed.store(true, std::memory_order_release);
    }
    rt->menu_stats_dirty.store(true, std::memory_order_release);
    log_msg(rt->host, VISE_LOG_INFO,
            std::string("[vise-vfs] stream overrides (mods/stream/) ") + (on ? "ENABLED" : "DISABLED"));
}

void VISE_CALL menu_on_rescan(void* user) {
    auto* rt = static_cast<VfsRuntime*>(user);
    if (rt != nullptr) {
        rt->rescan_requested.store(true, std::memory_order_release);
    }
}

void VISE_CALL menu_on_toggle_verbose(void* user, int32_t enabled) {
    auto* rt = static_cast<VfsRuntime*>(user);
    if (rt == nullptr) {
        return;
    }
    const bool on = (enabled != 0);
    rt->verbose_log.store(on, std::memory_order_release);
    log_msg(rt->host, VISE_LOG_INFO,
            std::string("[vise-vfs] verbose redirect logging ") + (on ? "ON" : "OFF"));
}

void VISE_CALL menu_on_dump_status(void* user) {
    auto* rt = static_cast<VfsRuntime*>(user);
    if (rt != nullptr) {
        rt->status_dump_requested.store(true, std::memory_order_release);
    }
}

void clear_preset_menu_toggles(VfsRuntime& rt) noexcept {
    std::vector<vise_menu_ext_handle_t> handles;
    {
        std::lock_guard lock(rt.preset_mutex);
        for (const auto& slot : rt.preset_toggles) {
            if (slot && slot->handle != 0u) {
                handles.push_back(slot->handle);
            }
        }
        rt.preset_toggles.clear();
    }
    if (rt.menu_ext != nullptr && rt.menu_ext->unregister_item != nullptr) {
        for (const vise_menu_ext_handle_t handle : handles) {
            try {
                (void)rt.menu_ext->unregister_item(handle);
            } catch (...) {
            }
        }
    }
}

void scan_xml_presets(VfsRuntime& rt) {
    bool ok = false;
    std::string error;
    {
        std::lock_guard lock(rt.preset_mutex);
        ok = rt.preset_registry.scan(rt.mods_dir, rt.pkg_patch_roots);
        rt.presets_scanned = ok;
        error = rt.preset_registry.last_error();
    }
    if (!ok) {
        // Missing mods/ with no package patches is normal on clean installs.
        if (error != "mods root is not a directory") {
            log_msg(rt.host, VISE_LOG_WARN,
                    std::string("[vise-vfs] preset discovery skipped") +
                        (error.empty() ? std::string() : (": " + error)));
        }
    } else if (!error.empty()) {
        log_msg(rt.host, VISE_LOG_WARN,
                std::string("[vise-vfs] preset discovery: ") + error);
    }
}

void sync_preset_menu_toggle_states(VfsRuntime& rt, const PresetToggleBinding* skip_slot = nullptr) noexcept {
    if (rt.menu_ext == nullptr || rt.menu_ext->set_toggle_state == nullptr) {
        return;
    }
    std::vector<std::pair<vise_menu_ext_handle_t, int32_t>> updates;
    {
        std::lock_guard lock(rt.preset_mutex);
        for (const auto& other : rt.preset_toggles) {
            if (!other || other.get() == skip_slot || other->handle == 0u) {
                continue;
            }
            bool other_on = false;
            for (const auto& preset : rt.preset_registry.presets()) {
                if (preset.id == other->id) {
                    other_on = preset.enabled;
                    break;
                }
            }
            updates.emplace_back(other->handle, other_on ? 1 : 0);
        }
    }
    for (const auto& [handle, val] : updates) {
        try {
            (void)rt.menu_ext->set_toggle_state(handle, val);
        } catch (...) {
        }
    }
}

bool apply_preset_toggle(VfsRuntime& rt,
                         std::string_view id,
                         bool on,
                         std::string& out_error,
                         const PresetToggleBinding* skip_menu_slot = nullptr) {
    out_error.clear();
    {
        std::lock_guard lock(rt.preset_mutex);
        if (!rt.presets_scanned) {
            rt.presets_scanned = rt.preset_registry.scan(rt.mods_dir, rt.pkg_patch_roots);
        }
        if (!rt.preset_registry.toggle_preset(id, on)) {
            out_error = rt.preset_registry.last_error().empty()
                ? std::string("unknown preset")
                : rt.preset_registry.last_error();
            return false;
        }
        if (!rt.preset_registry.save_state(rt.mods_dir)) {
            out_error = "failed to write mods/.vise_presets.json";
            return false;
        }
    }
    sync_preset_menu_toggle_states(rt, skip_menu_slot);
    return true;
}

void VISE_CALL menu_on_toggle_preset(void* user, int32_t enabled) {
    auto* slot = static_cast<PresetToggleBinding*>(user);
    if (slot == nullptr || slot->rt == nullptr) {
        return;
    }
    VfsRuntime* rt = slot->rt;
    const bool on = enabled != 0;
    std::string error;
    if (!apply_preset_toggle(*rt, slot->id, on, error, slot)) {
        log_msg(rt->host, VISE_LOG_WARN, std::string("[vise-vfs] preset toggle failed: ") + error);
        return;
    }
    {
        std::lock_guard lock(rt->broadcast_mutex);
        rt->pending_rescan_broadcast.pending = true;
        rt->pending_rescan_broadcast.ok = true;
        rt->pending_rescan_broadcast.reply_console = false;
        rt->pending_rescan_broadcast.reason = "preset_set";
        rt->pending_rescan_broadcast.view = "status";
        rt->pending_rescan_broadcast.request_id.clear();
        rt->pending_rescan_broadcast.error.clear();
        rt->pending_rescan_broadcast.preset_id = slot->id;
        rt->pending_rescan_broadcast.preset_enabled = on;
    }
    rt->rescan_requested.store(true, std::memory_order_release);
    log_msg(rt->host, VISE_LOG_INFO,
            std::string("[vise-vfs] preset ") + slot->id + (on ? " ENABLED" : " DISABLED"));
}

void register_preset_menu_toggles(VfsRuntime& rt) {
    if (rt.menu_ext == nullptr || rt.menu_ext->register_toggle == nullptr) {
        return;
    }
    clear_preset_menu_toggles(rt);
    std::vector<vise_vfs::xml_presets::PresetManifest> snapshot;
    {
        std::lock_guard lock(rt.preset_mutex);
        if (!rt.presets_scanned) {
            rt.presets_scanned = rt.preset_registry.scan(rt.mods_dir, rt.pkg_patch_roots);
        }
        snapshot = rt.preset_registry.presets();
    }
    std::vector<std::unique_ptr<PresetToggleBinding>> registered;
    registered.reserve(snapshot.size());
    for (const auto& preset : snapshot) {
        auto slot = std::make_unique<PresetToggleBinding>();
        slot->rt = &rt;
        slot->id = preset.id;
        slot->label = preset.title;
        slot->description = preset.description.empty() ? std::string("XML tuning preset.") : preset.description;
        PresetToggleBinding* raw = slot.get();
        const vise_status_t status = rt.menu_ext->register_toggle(
            kMenuPageId,
            raw->label.c_str(),
            raw->description.c_str(),
            preset.enabled ? 1 : 0,
            &menu_on_toggle_preset,
            raw,
            &raw->handle);
        if (status != VISE_OK || raw->handle == 0u) {
            continue;
        }
        registered.push_back(std::move(slot));
    }
    std::lock_guard lock(rt.preset_mutex);
    rt.preset_toggles = std::move(registered);
}

struct VfsStateEmitOptions {
    bool ok = true;
    bool reply_console = false;
    bool rescan_pending = false;
    std::string reason{"query"};
    std::string view{"status"};
    std::string request_id{};
    std::string error{};
    std::string preset_id{};
    bool preset_enabled = false;
};

const char* hook_state_label(bool installed, bool failed) noexcept {
    return installed ? "active" : (failed ? "failed" : "deferred");
}

std::string build_vfs_state_json(VfsRuntime& rt, const VfsStateEmitOptions& opts, bool compact_strings = false) {
    using vise_vfs::xml_presets::detail::append_json_string;

    const auto l1_st = rt.index.stats();
    const auto l1_cnt = rt.index.counters();
    const auto l2_st = rt.stream_index.stats();
    const auto l2_sc = rt.stream_index.state_counts();
    const auto l2_cnt = rt.stream_index.counters();
    const auto anim_cnt = g_anim_catalog.counts();
    const auto patch_st = rt.patch_store.stats();

    std::vector<vise_vfs::xml_presets::PresetManifest> presets;
    {
        std::lock_guard lock(rt.preset_mutex);
        presets = rt.preset_registry.presets();
    }
    std::size_t presets_enabled = 0u;
    for (const auto& preset : presets) {
        if (preset.enabled) {
            ++presets_enabled;
        }
    }

    std::vector<VfsRuntime::RecordedPatchConflict> conflicts;
    std::size_t conflict_count = 0u;
    std::size_t applied_targets = 0u;
    std::size_t binary_skips = 0u;
    std::size_t runtime_failures = 0u;
    {
        std::lock_guard lock(rt.patch_telemetry_mutex);
        conflicts = rt.patch_conflicts;
        conflict_count = rt.patch_conflicts_total;
        applied_targets = rt.patch_applied_targets.size();
        binary_skips = rt.patch_binary_skips;
        runtime_failures = rt.patch_runtime_failures;
    }

    const std::size_t override_collisions = l1_st.skipped_case_collisions + l2_st.skipped_stem_collisions;
    const std::size_t total_conflicts = conflict_count + override_collisions;
    const std::size_t max_mounts = compact_strings ? 16u : 64u;
    const std::size_t max_conflicts = compact_strings ? 8u : 32u;
    const std::size_t max_messages = compact_strings ? 4u : 16u;
    const std::size_t max_presets = compact_strings ? 64u : 128u;

    std::string out;
    out.reserve(2048u);
    out += "{\"schema\":\"vise.vfs.state.v1\",\"ok\":";
    out += opts.ok ? "true" : "false";
    out += ",\"reason\":";
    append_json_string(out, opts.reason.empty() ? std::string_view("query") : std::string_view(opts.reason));
    if (!opts.request_id.empty()) {
        out += ",\"request_id\":";
        append_json_string(out, opts.request_id);
    }
    out += ",\"error\":";
    append_json_string(out, opts.error);
    out += ",\"generation\":";
    out += std::to_string(rt.vfs_state_generation.load(std::memory_order_acquire));
    out += ",\"rescan_pending\":";
    out += opts.rescan_pending ? "true" : "false";

    // Layer 1 (loose file overrides)
    out += ",\"layer1\":{\"hook\":\"";
    out += hook_state_label(rt.hook.installed(), rt.hook_permanently_failed.load(std::memory_order_acquire));
    out += "\",\"enabled\":";
    out += rt.index.enabled() ? "true" : "false";
    out += ",\"files\":";
    out += std::to_string(l1_st.file_count);
    out += ",\"mounts_count\":";
    out += std::to_string(l1_st.mount_count);
    out += ",\"mounts\":[";
    const std::size_t mount_limit = std::min(l1_st.mounts.size(), max_mounts);
    for (std::size_t i = 0u; i < mount_limit; ++i) {
        if (i != 0u) {
            out.push_back(',');
        }
        append_json_string(out, l1_st.mounts[i]);
    }
    out += "],\"total_bytes\":";
    out += std::to_string(static_cast<unsigned long long>(l1_st.total_bytes));
    out += ",\"lookups\":";
    out += std::to_string(static_cast<unsigned long long>(l1_cnt.lookups_total));
    out += ",\"hits\":";
    out += std::to_string(static_cast<unsigned long long>(l1_cnt.redirect_hits));
    out += ",\"rewrites\":";
    out += std::to_string(static_cast<unsigned long long>(l1_cnt.device_calls_rewritten));
    out += ",\"awc_banks\":";
    out += std::to_string(l1_st.awc_bank_count);
    out += ",\"case_collisions\":";
    out += std::to_string(l1_st.skipped_case_collisions);
    out += ",\"skipped_long_paths\":";
    out += std::to_string(l1_st.skipped_long_paths);
    out += ",\"skipped_symlinks\":";
    out += std::to_string(l1_st.skipped_symlinks);
    out += "}";

    // Layer 2 (RawStreamer single streaming assets)
    out += ",\"layer2\":{\"hook\":\"";
    out += hook_state_label(rt.stream_hook.installed(),
                            rt.stream_hook_permanently_failed.load(std::memory_order_acquire));
    out += "\",\"enabled\":";
    out += rt.stream_index.enabled() ? "true" : "false";
    out += ",\"files\":";
    out += std::to_string(l2_st.file_count);
    out += ",\"bound\":";
    out += std::to_string(l2_sc.active_bound());
    out += ",\"pending\":";
    out += std::to_string(l2_sc.pending);
    out += ",\"failed\":";
    out += std::to_string(l2_sc.failed);
    out += ",\"mount_intercepts\":";
    out += std::to_string(static_cast<unsigned long long>(l2_cnt.mount_intercepts));
    out += ",\"addons\":";
    out += std::to_string(static_cast<unsigned long long>(l2_cnt.addons_registered));
    out += ",\"late_replacements\":";
    out += std::to_string(static_cast<unsigned long long>(l2_cnt.late_replacements));
    out += ",\"skipped_loaded\":";
    out += std::to_string(static_cast<unsigned long long>(l2_cnt.skipped_loaded));
    out += ",\"stem_collisions\":";
    out += std::to_string(l2_st.skipped_stem_collisions);
    out += ",\"anim_clip_dicts\":";
    out += std::to_string(anim_cnt.clip_dicts);
    out += ",\"anim_network_defs\":";
    out += std::to_string(anim_cnt.network_defs);
    out += ",\"anim_frame_filters\":";
    out += std::to_string(anim_cnt.frame_filters);
    out += "}";

    // Declarative XML patches & conflicts
    out += ",\"patches\":{\"enabled\":";
    out += rt.config.enable_xml_patches ? "true" : "false";
    out += ",\"generation\":";
    out += std::to_string(static_cast<unsigned long long>(rt.patch_store.generation()));
    out += ",\"files_seen\":";
    out += std::to_string(patch_st.files_seen);
    out += ",\"files_ok\":";
    out += std::to_string(patch_st.files_ok);
    out += ",\"targets\":";
    out += std::to_string(patch_st.targets);
    out += ",\"warnings\":";
    out += std::to_string(patch_st.warnings);
    out += ",\"errors\":";
    out += std::to_string(patch_st.errors);
    out += ",\"skipped\":";
    out += std::to_string(patch_st.skipped);
    out += ",\"applied_targets\":";
    out += std::to_string(applied_targets);
    out += ",\"binary_skips\":";
    out += std::to_string(binary_skips);
    out += ",\"runtime_failures\":";
    out += std::to_string(runtime_failures);
    out += ",\"conflict_count\":";
    out += std::to_string(conflict_count);
    out += ",\"conflicts\":[";
    const std::size_t conflict_limit = std::min(conflicts.size(), max_conflicts);
    for (std::size_t i = 0u; i < conflict_limit; ++i) {
        if (i != 0u) {
            out.push_back(',');
        }
        const auto& c = conflicts[i];
        out += "{\"target\":";
        append_json_string(out, c.target);
        out += ",\"mod_a\":";
        append_json_string(out, c.mod_a);
        out += ",\"mod_b\":";
        append_json_string(out, c.mod_b);
        out += ",\"field\":";
        append_json_string(out, c.field);
        out += ",\"path\":";
        append_json_string(out, c.path);
        out += ",\"detail\":";
        append_json_string(out, c.detail);
        out.push_back('}');
    }
    out += "],\"messages\":[";
    const std::size_t msg_limit = std::min(patch_st.messages.size(), max_messages);
    for (std::size_t i = 0u; i < msg_limit; ++i) {
        if (i != 0u) {
            out.push_back(',');
        }
        append_json_string(out, patch_st.messages[i]);
    }
    out += "]}";

    // XML tuning presets
    out += ",\"presets\":[";
    const std::size_t preset_limit = std::min(presets.size(), max_presets);
    for (std::size_t i = 0u; i < preset_limit; ++i) {
        if (i != 0u) {
            out.push_back(',');
        }
        const auto& p = presets[i];
        out += "{\"id\":";
        append_json_string(out, p.id);
        out += ",\"title\":";
        append_json_string(out, p.title);
        out += ",\"description\":";
        append_json_string(out, compact_strings ? std::string_view{} : std::string_view(p.description));
        out += ",\"group\":";
        append_json_string(out, p.group);
        out += ",\"enabled\":";
        out += p.enabled ? "true" : "false";
        out += ",\"default_enabled\":";
        out += p.default_enabled ? "true" : "false";
        out += ",\"mod_relative\":";
        append_json_string(out, p.mod_relative);
        out += ",\"patch_count\":";
        out += std::to_string(p.patch_files.size());
        out += ",\"patches\":[";
        if (!compact_strings) {
            for (std::size_t j = 0u; j < p.patch_files.size(); ++j) {
                if (j != 0u) {
                    out.push_back(',');
                }
                append_json_string(out, p.patch_files[j]);
            }
        }
        out += "]}";
    }
    out += "]";

    // Top-level summary counters
    out += ",\"counts\":{\"overrides\":";
    out += std::to_string(l1_st.file_count);
    out += ",\"stream_files\":";
    out += std::to_string(l2_st.file_count);
    out += ",\"patches_ok\":";
    out += std::to_string(patch_st.files_ok);
    out += ",\"patch_targets\":";
    out += std::to_string(patch_st.targets);
    out += ",\"presets_total\":";
    out += std::to_string(presets.size());
    out += ",\"presets_enabled\":";
    out += std::to_string(presets_enabled);
    out += ",\"patch_conflicts\":";
    out += std::to_string(conflict_count);
    out += ",\"override_collisions\":";
    out += std::to_string(override_collisions);
    out += ",\"conflicts\":";
    out += std::to_string(total_conflicts);
    out += ",\"warnings\":";
    out += std::to_string(patch_st.warnings);
    out += ",\"errors\":";
    out += std::to_string(patch_st.errors);
    out += "}}";

    if (!compact_strings && out.size() > VISE_EVENT_MAX_PAYLOAD_BYTES) {
        return build_vfs_state_json(rt, opts, true);
    }
    return out;
}

void emit_vfs_console_reply(VfsRuntime& rt, const VfsStateEmitOptions& opts) {
    if (!opts.reply_console || !host_can_emit_event(rt.host)) {
        return;
    }
    if (!opts.ok) {
        emit_console_print_line(rt.host, "! [vfs] " + (opts.error.empty() ? std::string("operation failed") : opts.error));
        return;
    }

    const auto l1_st = rt.index.stats();
    const auto l1_cnt = rt.index.counters();
    const auto l2_st = rt.stream_index.stats();
    const auto l2_sc = rt.stream_index.state_counts();
    const auto patch_st = rt.patch_store.stats();

    std::vector<vise_vfs::xml_presets::PresetManifest> presets;
    {
        std::lock_guard lock(rt.preset_mutex);
        presets = rt.preset_registry.presets();
    }
    std::size_t presets_enabled = 0u;
    for (const auto& preset : presets) {
        if (preset.enabled) {
            ++presets_enabled;
        }
    }

    std::vector<VfsRuntime::RecordedPatchConflict> conflicts;
    std::size_t conflict_count = 0u;
    std::size_t applied_targets = 0u;
    {
        std::lock_guard lock(rt.patch_telemetry_mutex);
        conflicts = rt.patch_conflicts;
        conflict_count = rt.patch_conflicts_total;
        applied_targets = rt.patch_applied_targets.size();
    }

    if (opts.reason == "preset_set" && !opts.preset_id.empty()) {
        char buf[320]{};
        std::snprintf(buf, sizeof(buf),
                      "= [vfs] preset %s -> %s (presets=%zu/%zu, patches=%zu file(s) / %zu target(s), conflicts=%zu)",
                      opts.preset_id.c_str(),
                      opts.preset_enabled ? "ON" : "OFF",
                      presets_enabled,
                      presets.size(),
                      patch_st.files_ok,
                      patch_st.targets,
                      conflict_count);
        emit_console_print_line(rt.host, buf);
        return;
    }

    if (opts.reason == "rescan") {
        char buf[320]{};
        std::snprintf(buf, sizeof(buf),
                      "= [vfs] rescan complete: L1=%zu overrides (%zu mounts), L2=%zu stream, patches=%zu (%zu targets, %zu conflicts), presets=%zu/%zu",
                      l1_st.file_count,
                      l1_st.mount_count,
                      l2_st.file_count,
                      patch_st.files_ok,
                      patch_st.targets,
                      conflict_count,
                      presets_enabled,
                      presets.size());
        emit_console_print_line(rt.host, buf);
        return;
    }

    if (opts.view == "presets") {
        emit_console_print_line(rt.host,
                                "= [vfs] presets (" + std::to_string(presets_enabled) + "/" +
                                    std::to_string(presets.size()) + " enabled):");
        if (presets.empty()) {
            emit_console_print_line(rt.host, "  (no XML tuning presets discovered)");
            return;
        }
        const std::size_t shown = std::min<std::size_t>(presets.size(), 32u);
        for (std::size_t i = 0u; i < shown; ++i) {
            const auto& p = presets[i];
            std::string row = p.enabled ? "  [ON ] " : "  [OFF] ";
            row += p.id;
            if (!p.title.empty()) {
                row += "  \"";
                row += p.title;
                row += "\"";
            }
            if (!p.group.empty()) {
                row += "  group=";
                row += p.group;
            }
            row += "  (";
            row += std::to_string(p.patch_files.size());
            row += " patch(es))";
            emit_console_print_line(rt.host, row);
        }
        if (presets.size() > shown) {
            emit_console_print_line(rt.host, "  ... (" + std::to_string(presets.size() - shown) + " more)");
        }
        return;
    }

    char line1[320]{};
    std::snprintf(line1, sizeof(line1),
                  "= [vfs] L1: %s (%s) files=%zu mounts=%zu hits=%llu/%llu | L2: %s (%s) files=%zu bound=%zu failed=%zu",
                  hook_state_label(rt.hook.installed(), rt.hook_permanently_failed.load(std::memory_order_acquire)),
                  rt.index.enabled() ? "on" : "off",
                  l1_st.file_count,
                  l1_st.mount_count,
                  static_cast<unsigned long long>(l1_cnt.redirect_hits),
                  static_cast<unsigned long long>(l1_cnt.lookups_total),
                  hook_state_label(rt.stream_hook.installed(),
                                   rt.stream_hook_permanently_failed.load(std::memory_order_acquire)),
                  rt.stream_index.enabled() ? "on" : "off",
                  l2_st.file_count,
                  l2_sc.active_bound(),
                  l2_sc.failed);
    emit_console_print_line(rt.host, line1);

    char line2[320]{};
    std::snprintf(line2, sizeof(line2),
                  "= [vfs] patches: %s files=%zu/%zu targets=%zu applied=%zu presets=%zu/%zu conflicts=%zu warn=%zu err=%zu",
                  rt.config.enable_xml_patches ? "on" : "off",
                  patch_st.files_ok,
                  patch_st.files_seen,
                  patch_st.targets,
                  applied_targets,
                  presets_enabled,
                  presets.size(),
                  conflict_count,
                  patch_st.warnings,
                  patch_st.errors);
    emit_console_print_line(rt.host, line2);

    const std::size_t shown_conflicts = std::min<std::size_t>(conflicts.size(), 6u);
    for (std::size_t i = 0u; i < shown_conflicts; ++i) {
        const auto& c = conflicts[i];
        emit_console_print_line(rt.host,
                                "  conflict: " + c.mod_a + " vs " + c.mod_b + " on " + c.target +
                                    " (" + c.path + " " + c.field + ")");
    }
}

void emit_vfs_state_snapshot(VfsRuntime& rt, const VfsStateEmitOptions& opts) noexcept {
    try {
        const std::string payload = build_vfs_state_json(rt, opts);
        emit_vfs_event(rt.host, "vise.vfs.state", payload);
        emit_vfs_console_reply(rt, opts);
    } catch (...) {
    }
}

void parse_common_vfs_event_fields(const vise::mod_package::detail::JsonValue& root,
                                   std::string& request_id,
                                   bool& reply_console,
                                   std::string* out_view = nullptr) {
    using Type = vise::mod_package::detail::JsonValue::Type;
    if (const auto* req = vise::mod_package::detail::member(root, "request_id")) {
        if (req->type == Type::string || req->type == Type::number) {
            request_id = req->text;
        }
    }
    if (const auto* rc = vise::mod_package::detail::member(root, "reply_console")) {
        if (rc->type == Type::boolean) {
            reply_console = rc->boolean;
        }
    }
    if (!reply_console) {
        if (const auto* src = vise::mod_package::detail::member(root, "source");
            src != nullptr && src->type == Type::string && src->text == "console") {
            reply_console = true;
        }
    }
    if (out_view != nullptr) {
        if (const auto* view = vise::mod_package::detail::member(root, "view");
            view != nullptr && view->type == Type::string && !view->text.empty()) {
            *out_view = view->text;
        }
    }
}

void VISE_CALL on_event_vfs_query(void* user, vise_str_view_t /*name*/, vise_str_view_t payload) noexcept {
    auto* rt = static_cast<VfsRuntime*>(user);
    if (rt == nullptr) {
        return;
    }
    try {
        VfsStateEmitOptions opts{};
        opts.ok = true;
        opts.reason = "query";
        opts.view = "status";
        opts.rescan_pending = rt->rescan_requested.load(std::memory_order_acquire) || rt->stream_rescan_pending;

        const std::string_view raw = vise::view(payload);
        if (!raw.empty()) {
            vise::mod_package::detail::JsonValue root;
            vise::mod_package::detail::JsonReader reader(raw);
            if (reader.parse(root) && root.type == vise::mod_package::detail::JsonValue::Type::object) {
                parse_common_vfs_event_fields(root, opts.request_id, opts.reply_console, &opts.view);
            }
        }
        emit_vfs_state_snapshot(*rt, opts);
    } catch (...) {
    }
}

void VISE_CALL on_event_vfs_rescan(void* user, vise_str_view_t /*name*/, vise_str_view_t payload) noexcept {
    auto* rt = static_cast<VfsRuntime*>(user);
    if (rt == nullptr) {
        return;
    }
    try {
        std::string request_id;
        bool reply_console = false;
        const std::string_view raw = vise::view(payload);
        if (!raw.empty()) {
            vise::mod_package::detail::JsonValue root;
            vise::mod_package::detail::JsonReader reader(raw);
            if (reader.parse(root) && root.type == vise::mod_package::detail::JsonValue::Type::object) {
                parse_common_vfs_event_fields(root, request_id, reply_console);
            }
        }
        {
            std::lock_guard lock(rt->broadcast_mutex);
            rt->pending_rescan_broadcast.pending = true;
            rt->pending_rescan_broadcast.ok = true;
            rt->pending_rescan_broadcast.reply_console = reply_console;
            rt->pending_rescan_broadcast.reason = "rescan";
            rt->pending_rescan_broadcast.view = "status";
            rt->pending_rescan_broadcast.request_id = std::move(request_id);
            rt->pending_rescan_broadcast.error.clear();
            rt->pending_rescan_broadcast.preset_id.clear();
        }
        rt->rescan_requested.store(true, std::memory_order_release);
    } catch (...) {
    }
}

void VISE_CALL on_event_vfs_preset_set(void* user, vise_str_view_t /*name*/, vise_str_view_t payload) noexcept {
    auto* rt = static_cast<VfsRuntime*>(user);
    if (rt == nullptr) {
        return;
    }
    try {
        using Type = vise::mod_package::detail::JsonValue::Type;
        VfsStateEmitOptions opts{};
        opts.reason = "preset_set";
        opts.view = "presets";

        const std::string_view raw = vise::view(payload);
        vise::mod_package::detail::JsonValue root;
        vise::mod_package::detail::JsonReader reader(raw);
        if (raw.empty() || !reader.parse(root) || root.type != Type::object) {
            opts.ok = false;
            opts.error = "vise.vfs.preset.set requires a JSON object payload";
            log_msg(rt->host, VISE_LOG_WARN, "[vise-vfs] " + opts.error);
            emit_vfs_state_snapshot(*rt, opts);
            return;
        }

        parse_common_vfs_event_fields(root, opts.request_id, opts.reply_console);

        const auto* id_val = vise::mod_package::detail::member(root, "id");
        const auto* en_val = vise::mod_package::detail::member(root, "enabled");
        if (id_val == nullptr || id_val->type != Type::string ||
            !vise_vfs::xml_presets::detail::is_slug(id_val->text)) {
            opts.ok = false;
            opts.error = "invalid or missing preset id";
            log_msg(rt->host, VISE_LOG_WARN, "[vise-vfs] vise.vfs.preset.set: " + opts.error);
            emit_vfs_state_snapshot(*rt, opts);
            return;
        }
        if (en_val == nullptr || en_val->type != Type::boolean) {
            opts.ok = false;
            opts.error = "invalid or missing boolean 'enabled' field";
            log_msg(rt->host, VISE_LOG_WARN, "[vise-vfs] vise.vfs.preset.set: " + opts.error);
            emit_vfs_state_snapshot(*rt, opts);
            return;
        }

        bool trigger_rescan = true;
        if (const auto* rescan_val = vise::mod_package::detail::member(root, "rescan");
            rescan_val != nullptr && rescan_val->type == Type::boolean) {
            trigger_rescan = rescan_val->boolean;
        }

        const std::string preset_id = id_val->text;
        const bool enabled = en_val->boolean;
        std::string toggle_err;
        if (!apply_preset_toggle(*rt, preset_id, enabled, toggle_err)) {
            opts.ok = false;
            opts.error = toggle_err;
            opts.preset_id = preset_id;
            opts.preset_enabled = enabled;
            log_msg(rt->host, VISE_LOG_WARN, "[vise-vfs] preset toggle failed (" + preset_id + "): " + toggle_err);
            emit_vfs_state_snapshot(*rt, opts);
            return;
        }

        log_msg(rt->host, VISE_LOG_INFO,
                std::string("[vise-vfs] preset ") + preset_id + (enabled ? " ENABLED" : " DISABLED") +
                    " (via event bus)");

        if (trigger_rescan) {
            {
                std::lock_guard lock(rt->broadcast_mutex);
                rt->pending_rescan_broadcast.pending = true;
                rt->pending_rescan_broadcast.ok = true;
                rt->pending_rescan_broadcast.reply_console = opts.reply_console;
                rt->pending_rescan_broadcast.reason = "preset_set";
                rt->pending_rescan_broadcast.view = "presets";
                rt->pending_rescan_broadcast.request_id = opts.request_id;
                rt->pending_rescan_broadcast.error.clear();
                rt->pending_rescan_broadcast.preset_id = preset_id;
                rt->pending_rescan_broadcast.preset_enabled = enabled;
            }
            rt->rescan_requested.store(true, std::memory_order_release);
            return;
        }

        rt->vfs_state_generation.fetch_add(1u, std::memory_order_acq_rel);
        opts.ok = true;
        opts.preset_id = preset_id;
        opts.preset_enabled = enabled;
        emit_vfs_state_snapshot(*rt, opts);
    } catch (...) {
    }
}

void register_vfs_event_handlers(VfsRuntime& rt) noexcept {
    if (!host_can_subscribe_event(rt.host)) {
        return;
    }
    const vise::Host api(rt.host);
    (void)api.subscribe_event("vise.vfs.preset.set", &on_event_vfs_preset_set, &rt, &rt.ev_preset_set_handle);
    (void)api.subscribe_event("vise.vfs.rescan", &on_event_vfs_rescan, &rt, &rt.ev_rescan_handle);
    (void)api.subscribe_event("vise.vfs.query", &on_event_vfs_query, &rt, &rt.ev_query_handle);
}

void unregister_vfs_event_handlers(VfsRuntime& rt, const vise_host_api_v1* host) noexcept {
    if (!host_can_subscribe_event(host)) {
        rt.ev_preset_set_handle = {};
        rt.ev_rescan_handle = {};
        rt.ev_query_handle = {};
        return;
    }
    const vise::Host api(host);
    if (vise_handle_valid(rt.ev_query_handle)) {
        (void)api.unsubscribe_event(rt.ev_query_handle);
        rt.ev_query_handle = {};
    }
    if (vise_handle_valid(rt.ev_rescan_handle)) {
        (void)api.unsubscribe_event(rt.ev_rescan_handle);
        rt.ev_rescan_handle = {};
    }
    if (vise_handle_valid(rt.ev_preset_set_handle)) {
        (void)api.unsubscribe_event(rt.ev_preset_set_handle);
        rt.ev_preset_set_handle = {};
    }
}

void refresh_vise_menu_stats(VfsRuntime& rt, bool force = false) {
    if (rt.menu_ext == nullptr) {
        return;
    }
    const auto st = rt.index.stats();
    const auto cnt = rt.index.counters();
    const auto stream_st = rt.stream_index.stats();
    const auto stream_sc = rt.stream_index.state_counts();
    const auto stream_cnt = rt.stream_index.counters();

    const std::string l1_label = vise_vfs::format_layer1_menu_status(
        st, cnt, rt.hook.installed(), rt.hook_permanently_failed, rt.index.enabled());
    const auto anim_counts = g_anim_catalog.counts();
    const std::string l2_label = vise_vfs::format_layer2_menu_status(
        stream_st, stream_sc, rt.stream_hook.installed(),
        rt.stream_hook_permanently_failed.load(std::memory_order_acquire),
        rt.stream_index.enabled(),
        anim_counts.clip_dicts,
        anim_counts.network_defs);

    const auto patch_stats = rt.patch_store.stats();
    const std::string xml_label = vise_vfs::format_xml_patch_menu_status(
        rt.config.enable_xml_patches, patch_stats.files_ok, patch_stats.targets, patch_stats.warnings);

    if (!force &&
        l1_label == rt.last_l1_stats_label &&
        l2_label == rt.last_l2_stats_label &&
        xml_label == rt.last_xml_stats_label) {
        return;
    }

    if (rt.l1_stats_handle != 0u) {
        (void)rt.menu_ext->unregister_item(rt.l1_stats_handle);
        rt.l1_stats_handle = 0u;
    }
    if (rt.l2_stats_handle != 0u) {
        (void)rt.menu_ext->unregister_item(rt.l2_stats_handle);
        rt.l2_stats_handle = 0u;
    }
    if (rt.xml_stats_handle != 0u) {
        (void)rt.menu_ext->unregister_item(rt.xml_stats_handle);
        rt.xml_stats_handle = 0u;
    }

    char l1_desc[240]{};
    std::snprintf(l1_desc, sizeof(l1_desc),
                  "Layer 1 fiDevice VFS (mods/): %zu loose mount(s), %zu override file(s), "
                  "%llu lookup(s), %llu hit(s). Press Enter to log full stats.",
                  st.mount_count,
                  st.file_count,
                  static_cast<unsigned long long>(cnt.lookups_total),
                  static_cast<unsigned long long>(cnt.redirect_hits));

    char l2_desc[240]{};
    std::snprintf(l2_desc, sizeof(l2_desc),
                  "Layer 2 RawStreamer (mods/stream/): %zu bound, %zu failed, %llu mount intercept(s), "
                  "%llu add-on(s), %llu late replace(s). Press Enter to log full stats.",
                  stream_sc.active_bound(),
                  stream_sc.failed,
                  static_cast<unsigned long long>(stream_cnt.mount_intercepts),
                  static_cast<unsigned long long>(stream_cnt.addons_registered),
                  static_cast<unsigned long long>(stream_cnt.late_replacements));

    (void)rt.menu_ext->register_action(
        kMenuPageId,
        l1_label.c_str(),
        l1_desc,
        &menu_on_dump_status,
        &rt,
        &rt.l1_stats_handle);

    (void)rt.menu_ext->register_action(
        kMenuPageId,
        l2_label.c_str(),
        l2_desc,
        &menu_on_dump_status,
        &rt,
        &rt.l2_stats_handle);

    char xml_desc[240]{};
    std::snprintf(xml_desc, sizeof(xml_desc),
                  "Declarative XML patches (.vpatch.json). %zu loaded, %zu target(s), %zu warning(s), %zu error(s). "
                  "Merged files land in mods/.vise_cache/.",
                  patch_stats.files_ok, patch_stats.targets, patch_stats.warnings, patch_stats.errors);
    (void)rt.menu_ext->register_action(
        kMenuPageId,
        xml_label.c_str(),
        xml_desc,
        &menu_on_dump_status,
        &rt,
        &rt.xml_stats_handle);

    rt.last_l1_stats_label = l1_label;
    rt.last_l2_stats_label = l2_label;
    rt.last_xml_stats_label = xml_label;
}

void try_attach_vise_menu(VfsRuntime& rt) {
    if (rt.menu_ext != nullptr) {
        return;
    }
#ifdef _WIN32
    HMODULE menu_mod = GetModuleHandleW(L"vise-menu.asi");
    if (menu_mod == nullptr) {
        return;
    }
    auto getter = reinterpret_cast<vise_menu_get_ext_v1_fn>(
        GetProcAddress(menu_mod, "vise_menu_get_ext_v1"));
    if (getter == nullptr) {
        return;
    }
    const vise_menu_ext_v1* ext = getter();
    if (!menu_ext_compatible(ext)) {
        return;
    }

    if (ext->register_submenu(
            kMenuPageId,
            "VISE VFS (mods/ & stream/)",
            "Layer 1 loose mount overrides (mods/) and Layer 2 single streaming assets (mods/stream/) with zero RPF edits.",
            &rt.submenu_handle) != VISE_OK) {
        return;
    }

    (void)ext->register_toggle(
        kMenuPageId,
        "Enable Loose-File Redirection",
        "Toggle live mods/ loose-file overrides on or off without restarting.",
        rt.index.enabled() ? 1 : 0,
        &menu_on_toggle_enabled,
        &rt,
        &rt.enable_toggle_handle);

    (void)ext->register_toggle(
        kMenuPageId,
        "Enable Stream Overrides (mods/stream/)",
        "Toggle Layer 2 mods/stream/ single-file streaming overrides and add-on assets.",
        rt.stream_index.enabled() ? 1 : 0,
        &menu_on_toggle_stream_enabled,
        &rt,
        &rt.stream_enable_toggle_handle);

    (void)ext->register_action(
        kMenuPageId,
        "Rescan mods/ & mods/stream/",
        "Hot-reload both mods/ loose overrides and mods/stream/ streaming assets.",
        &menu_on_rescan,
        &rt,
        &rt.rescan_action_handle);

    (void)ext->register_toggle(
        kMenuPageId,
        "Verbose Redirect Logging",
        "Log every redirected VFS file open and Layer 2 stream event to vise.log.",
        rt.verbose_log.load(std::memory_order_relaxed) ? 1 : 0,
        &menu_on_toggle_verbose,
        &rt,
        &rt.verbose_toggle_handle);

    (void)ext->register_action(
        kMenuPageId,
        "Log VFS Status & Hit Stats",
        "Write active mounts, loose overrides, stream asset stats, and hit counters to vise.log.",
        &menu_on_dump_status,
        &rt,
        &rt.status_action_handle);

    rt.menu_ext = ext;
    register_preset_menu_toggles(rt);
    refresh_vise_menu_stats(rt, true);
    log_msg(rt.host, VISE_LOG_INFO, "[vise-vfs] registered submenu inside vise-menu Extensions");
#else
    (void)rt;
#endif
}

void detach_vise_menu(VfsRuntime& rt) noexcept {
    if (rt.menu_ext == nullptr) {
        return;
    }
    try {
        if (rt.l1_stats_handle != 0u) {
            (void)rt.menu_ext->unregister_item(rt.l1_stats_handle);
        }
        if (rt.l2_stats_handle != 0u) {
            (void)rt.menu_ext->unregister_item(rt.l2_stats_handle);
        }
        if (rt.xml_stats_handle != 0u) {
            (void)rt.menu_ext->unregister_item(rt.xml_stats_handle);
        }
        if (rt.enable_toggle_handle != 0u) {
            (void)rt.menu_ext->unregister_item(rt.enable_toggle_handle);
        }
        if (rt.stream_enable_toggle_handle != 0u) {
            (void)rt.menu_ext->unregister_item(rt.stream_enable_toggle_handle);
        }
        if (rt.rescan_action_handle != 0u) {
            (void)rt.menu_ext->unregister_item(rt.rescan_action_handle);
        }
        if (rt.verbose_toggle_handle != 0u) {
            (void)rt.menu_ext->unregister_item(rt.verbose_toggle_handle);
        }
        if (rt.status_action_handle != 0u) {
            (void)rt.menu_ext->unregister_item(rt.status_action_handle);
        }
        for (const auto& slot : rt.preset_toggles) {
            if (slot && slot->handle != 0u) {
                (void)rt.menu_ext->unregister_item(slot->handle);
            }
        }
        if (rt.submenu_handle != 0u) {
            (void)rt.menu_ext->unregister_submenu(rt.submenu_handle);
        }
    } catch (...) {
    }
    rt.l1_stats_handle = 0u;
    rt.l2_stats_handle = 0u;
    rt.xml_stats_handle = 0u;
    rt.last_l1_stats_label.clear();
    rt.last_l2_stats_label.clear();
    rt.last_xml_stats_label.clear();
    rt.enable_toggle_handle = 0u;
    rt.stream_enable_toggle_handle = 0u;
    rt.rescan_action_handle = 0u;
    rt.verbose_toggle_handle = 0u;
    rt.status_action_handle = 0u;
    rt.submenu_handle = 0u;
    rt.preset_toggles.clear();
    rt.menu_ext = nullptr;
}

void on_meta_path(const char* filename, void* user) noexcept {
    auto* rt = static_cast<VfsRuntime*>(user);
    if (rt == nullptr) {
        return;
    }
    try {
        rt->meta_tracer.observe(filename);
    } catch (...) {
    }
}

bool device_hook_wanted(const VfsRuntime& rt) {
    return rt.config.log_meta_paths || rt.index.size() > 0u || rt.patch_store.has_patches();
}

void give_up(VfsRuntime& rt, std::atomic<bool>& failed, const char* hook, const char* reason) {
    failed.store(true, std::memory_order_release);
    rt.menu_stats_dirty.store(true, std::memory_order_release);
    log_hook_event(rt, VISE_LOG_WARN, std::string("[vise-vfs] giving up on ") + hook + " after " +
                   std::to_string(vise_vfs::AttachRetry::limit) + " retries (" + reason + ")");
}

// Return true only while a startup singleton is pending. Image misses and
// patch contention must wait for the bounded tick retries.
bool try_install_hook(VfsRuntime& rt, bool is_init, uint64_t retry_tick = 0) {
    std::lock_guard lock(rt.hook_install_mutex);
    if (rt.hook.installed() || rt.hook_permanently_failed.load(std::memory_order_acquire)) {
        return false;
    }
    std::string detail;
    const auto res = rt.hook.install(title_base(rt), &rt.index, &on_redirect_hit, &rt, &detail);
    const std::string readiness = std::string(vise_vfs::hook_result_name(res)) + ": " + detail;
    if (rt.last_readiness != readiness) {
        rt.last_readiness = readiness;
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - rt.startup)
                            .count();
        log_hook_event(rt, VISE_LOG_INFO,
                       "[vise-vfs] startup_ms=" + std::to_string(ms) +
                           " tick=" + std::to_string(rt.tick_counter.load()) + " device check " + readiness);
    }
    if (res == vise_vfs::HookInstallResult::Installed) {
        rt.menu_stats_dirty.store(true, std::memory_order_release);
        log_hook_event(rt, VISE_LOG_INFO, "[vise-vfs] " + detail);
    } else if (res == vise_vfs::HookInstallResult::PrologueMismatch ||
               res == vise_vfs::HookInstallResult::ProtectFailed ||
               res == vise_vfs::HookInstallResult::UnsupportedPlatform) {
        rt.hook_permanently_failed.store(true, std::memory_order_release);
        rt.menu_stats_dirty.store(true, std::memory_order_release);
        log_hook_event(rt, VISE_LOG_WARN,
                       std::string("[vise-vfs] hook inactive (") +
                           vise_vfs::hook_result_name(res) + "): " + detail);
    } else if (retry_tick && rt.device_retry.failed(retry_tick)) {
        give_up(rt, rt.hook_permanently_failed, "fiDevice hook", vise_vfs::hook_result_name(res));
    } else if (is_init) {
        log_hook_event(rt, VISE_LOG_INFO,
                       std::string("[vise-vfs] deferring fiDevice hook (") +
                           vise_vfs::hook_result_name(res) + "); waiting for fiDeviceLocal");
    }
    return res == vise_vfs::HookInstallResult::LocalDeviceNotReady;
}

bool try_install_stream_hook(VfsRuntime& rt, bool is_init, uint64_t retry_tick = 0);

// Polls for the game's local file device and RawStreamer from a background thread and attaches
// Layer 1 (GetDevice) and/or Layer 2 (RegisterStreamingFile) as soon as each exists, so startup
// common.rpf data and early RPF stream mounts are intercepted as soon as possible.
// Only poll while waiting for startup singletons in a known image. Once script
// ticks begin, the bounded tick schedule owns all further automatic attempts.
constexpr auto kAttachWatchPoll = std::chrono::milliseconds(1);
constexpr auto kAttachWatchLimit = std::chrono::minutes(10);

void attach_watcher_main(VfsRuntime* rt, bool wait_device, bool wait_stream) noexcept {
    try {
        const auto started = std::chrono::steady_clock::now();
        while (!rt->attach_watcher_stop.load(std::memory_order_acquire) &&
               rt->tick_counter.load(std::memory_order_relaxed) == 0u) {
            if (wait_device) {
                wait_device = try_install_hook(*rt, false);
                if (rt->hook.installed()) {
                    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - started).count();
                    log_hook_event(*rt, VISE_LOG_INFO,
                                   "[vise-vfs] early-attach watcher: fiDevice hook attached " +
                                       std::to_string(ms) + " ms after plugin load");
                }
            }
            if (wait_stream) {
                wait_stream = try_install_stream_hook(*rt, false);
                if (rt->stream_hook.installed()) {
                    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - started).count();
                    log_hook_event(*rt, VISE_LOG_INFO,
                                   "[vise-vfs] early-attach watcher: stream hook attached " +
                                       std::to_string(ms) + " ms after plugin load");
                }
            }
            if (!wait_device && !wait_stream) {
                break;
            }
            if (std::chrono::steady_clock::now() - started > kAttachWatchLimit) {
                log_hook_event(*rt, VISE_LOG_WARN,
                               "[vise-vfs] early-attach watcher timed out, deferring to script ticks");
                break;
            }
            std::this_thread::sleep_for(kAttachWatchPoll);
        }
    } catch (...) {
    }
    rt->attach_watcher_active.store(false, std::memory_order_release);
}

// An antivirus scan keeps one core busy per helper, and the game is starting up meanwhile.
unsigned stream_check_helpers() noexcept {
    return std::clamp(std::thread::hardware_concurrency() / 2u, 1u, 8u);
}

void start_attach_watcher(VfsRuntime& rt, bool wait_device, bool wait_stream) noexcept {
    try {
        if ((!wait_device && !wait_stream) || rt.attach_watcher.joinable()) {
            return;
        }
        rt.attach_watcher_stop.store(false, std::memory_order_release);
        rt.attach_watcher_active.store(true, std::memory_order_release);
        rt.attach_watcher = std::thread(&attach_watcher_main, &rt, wait_device, wait_stream);
        log_hook_event(rt, VISE_LOG_INFO,
                       "[vise-vfs] early-attach watcher started (polls every 1 ms for fiDeviceLocal / RawStreamer)");
    } catch (...) {
        rt.attach_watcher_active.store(false, std::memory_order_release);
        log_hook_event(rt, VISE_LOG_WARN,
                       "[vise-vfs] early-attach watcher unavailable; falling back to script ticks");
    }
}

void stop_attach_watcher(VfsRuntime& rt) noexcept {
    rt.attach_watcher_stop.store(true, std::memory_order_release);
    if (rt.attach_watcher.joinable()) {
        try {
            rt.attach_watcher.join();
        } catch (...) {
        }
    }
    rt.attach_watcher_active.store(false, std::memory_order_release);
}

bool try_install_stream_hook(VfsRuntime& rt, bool is_init, uint64_t retry_tick) {
    std::lock_guard lock(rt.hook_install_mutex);
    if (rt.stream_hook.installed() || rt.stream_hook_permanently_failed.load(std::memory_order_acquire)) {
        return false;
    }
    std::string detail;
    const auto res = rt.stream_hook.install(
        title_base(rt), &rt.stream_index, &on_stream_event, &rt, &detail);
    if (res == vise_vfs::StreamHookInstallResult::Installed) {
        rt.stream_sync_needed.store(true, std::memory_order_release);
        rt.menu_stats_dirty.store(true, std::memory_order_release);
        log_hook_event(rt, VISE_LOG_INFO, "[vise-vfs] [stream] " + detail);
    } else if (res == vise_vfs::StreamHookInstallResult::PrologueMismatch ||
               res == vise_vfs::StreamHookInstallResult::TrampolineAllocFailed ||
               res == vise_vfs::StreamHookInstallResult::ProtectFailed ||
               res == vise_vfs::StreamHookInstallResult::UnsupportedPlatform) {
        rt.stream_hook_permanently_failed.store(true, std::memory_order_release);
        rt.menu_stats_dirty.store(true, std::memory_order_release);
        log_hook_event(rt, VISE_LOG_WARN,
                       std::string("[vise-vfs] stream hook inactive (") +
                           vise_vfs::stream_hook_result_name(res) + "): " + detail);
    } else if (retry_tick && rt.stream_retry.failed(retry_tick)) {
        give_up(rt, rt.stream_hook_permanently_failed, "stream hook", vise_vfs::stream_hook_result_name(res));
    } else if (is_init) {
        log_hook_event(rt, VISE_LOG_INFO,
                       std::string("[vise-vfs] deferring stream hook (") +
                           vise_vfs::stream_hook_result_name(res) + "); waiting for RawStreamer");
    }
    return res == vise_vfs::StreamHookInstallResult::RawStreamerNotReady;
}

#ifdef _WIN32
// Private mount / settings probes. A matching control file consumes tick 1 so
// the title thread can publish the relative device before later retries.
bool consume_private_startup_controls(VfsRuntime& rt, uint64_t tick) {
    if (tick != 1u) {
        return false;
    }
    wchar_t source[1024]{};
    auto n = GetEnvironmentVariableW(L"VISE_PRIVATE_XML_CONTROL", source, 1024);
    const bool shared = n != 0;
    if (!shared) {
        n = GetEnvironmentVariableW(L"VISE_PRIVATE_MOUNT_CONTROL", source, 1024);
    }
    if (n > 0u && n < 1024u) {
        using namespace vise_vfs;
        try {
            std::ifstream input(std::filesystem::path(source), std::ios::binary);
            char bytes[1896]{};
            input.read(bytes, sizeof bytes);
            auto image = title_base(rt);
            ProviderSession guard;
            if (image && input.eof() && input.gcount() == (shared ? 1895 : 48) &&
                guard.begin_publication()) {
                NativeProbe1021 backend(image, nullptr);
                Phase2Probe<NativeProbe1021> probe{
                    guard, backend, std::string(bytes, static_cast<std::size_t>(input.gcount()))};
                log_msg(rt.host, VISE_LOG_INFO,
                        "mount control script tick, constructing relative device");
                auto error = backend.publish_control(shared);
                guard.finish_publication(error == nullptr);
                auto result = error != nullptr ? ProbeResult::unavailable
                                                : (shared ? probe.xml_control() : probe.published_control());
                if (shared && result == ProbeResult::passed) {
                    auto lease = guard.acquire();
                    const auto root = std::filesystem::path(source).parent_path().parent_path();
                    for (const char* name : {"forge_kestrel.zft", "forge_kestrel_hi.zft", "forge_kestrel_mid.zft"}) {
                        const auto ref = root / "sdk_example" / name;
                        const auto path = std::string("common:/sdk_example/") + name;
                        std::ifstream input_zft(ref, std::ios::binary);
                        char header[16]{};
                        std::error_code ec;
                        const auto size = std::filesystem::file_size(ref, ec);
                        const bool match = lease && !ec && input_zft.read(header, sizeof header) &&
                                           backend.resource_matches(path.c_str(), header,
                                                                    static_cast<std::uint64_t>(size));
                        const auto msg = path + (match ? " native descriptor matches " : " descriptor failed ") +
                                         std::to_string(size);
                        log_msg(rt.host, match ? VISE_LOG_INFO : VISE_LOG_WARN, msg);
                    }
                }
                guard.stop_acquisitions();
                char line[180]{};
                std::snprintf(line, sizeof line,
                              "%s mount=%s device=%p thread=%lu result=%d expected=%d drained=%d",
                              shared ? "common XML" : "visetest",
                              error != nullptr ? error : "published", backend.provider(),
                              static_cast<unsigned long>(GetCurrentThreadId()),
                              static_cast<int>(result), static_cast<int>(input.gcount()),
                              static_cast<int>(guard.adapter_drained()));
                log_msg(rt.host, VISE_LOG_INFO, line);
            } else {
                log_msg(rt.host, VISE_LOG_WARN,
                        "mount control requires verified image and matching reference size");
            }
        } catch (...) {
            log_msg(rt.host, VISE_LOG_WARN, "visetest control failed");
        }
        return true;
    }

    // Borrow the title-owned settings mount only during a live script tick.
    n = GetEnvironmentVariableW(L"VISE_SETTINGS_CONTROL", source, 1024);
    if (n > 0u && n < 1024u) {
        try {
            using namespace vise_vfs;
            std::ifstream input(std::filesystem::path(source), std::ios::binary);
            char bytes[129]{};
            input.read(bytes, sizeof bytes);
            const auto count = input.gcount();
            auto image = title_base(rt);
            ProviderSession guard;
            if (image && input.eof() && count > 0 && guard.begin_publication()) {
                NativeProbe1021 backend(image, reinterpret_cast<void*>(image + 0x74533e0u));
                Phase2Probe<NativeProbe1021> probe{
                    guard, backend, std::string(bytes, static_cast<std::size_t>(count))};
                guard.finish_publication(true);
                auto result = probe.settings_control();
                if (result == ProbeResult::passed) {
                    auto lease = guard.acquire();
                    auto ref = std::filesystem::path(source).parent_path() / "forge_kestrel.zft";
                    std::ifstream zft(ref, std::ios::binary);
                    char header[16]{};
                    if (lease && zft.read(header, 16)) {
                        std::error_code ec;
                        const auto size = std::filesystem::file_size(ref, ec);
                        log_msg(rt.host, VISE_LOG_INFO,
                                !ec && backend.settings_resource(header, static_cast<std::uint64_t>(size))
                                    ? "settings ZFT header/version/length match"
                                    : "settings ZFT mismatch");
                    }
                }
                guard.stop_acquisitions();
                char msg[128]{};
                std::snprintf(msg, sizeof msg, "settings control result=%d expected=%d drained=%d",
                              static_cast<int>(result), static_cast<int>(count),
                              static_cast<int>(guard.adapter_drained()));
                log_msg(rt.host, VISE_LOG_INFO, msg);
            } else {
                log_msg(rt.host, VISE_LOG_WARN, "settings control unavailable");
            }
        } catch (...) {
            log_msg(rt.host, VISE_LOG_WARN, "settings control failed");
        }
    }
    return false;
}
#endif

void VISE_CALL on_tick(void* user, double /*dt_seconds*/) {
    auto* rt = static_cast<VfsRuntime*>(user);
    if (rt == nullptr) {
        return;
    }
    const uint64_t tick = rt->tick_counter.fetch_add(1u, std::memory_order_relaxed) + 1u;

#ifdef _WIN32
    if (consume_private_startup_controls(*rt, tick)) {
        return;
    }
#endif

    if (!rt->attach_watcher_active.load(std::memory_order_acquire)) {
        const bool device = !rt->hook.installed() && !rt->hook_permanently_failed &&
                            rt->device_retry.due(tick) && device_hook_wanted(*rt);
        const bool stream = !rt->stream_hook.installed() && !rt->stream_hook_permanently_failed &&
                            rt->stream_retry.due(tick) && rt->stream_index.size() > 0u;
        if ((device || stream) && !title_base(*rt)) {
            // Core may have matched since startup. Never repeat a failed walk.
            cache_host_image(*rt);
        }
        if (device) {
            try_install_hook(*rt, false, tick);
        }
        if (stream) {
            try_install_stream_hook(*rt, false, tick);
        }
    }

    if (rt->ranges && !rt->ranges->empty() && (tick % 60u) == 0u && rt->range_hook_tries < 30u &&
        !(vise_vfs::range_reads::file_hooks_installed() && vise_vfs::range_reads::ds_hooks_installed())) {
        ++rt->range_hook_tries;
        install_range_hooks(*rt);
    }

    if (!rt->menu_ext && rt->menu_retry.due(tick)) {
        try_attach_vise_menu(*rt);
        if (!rt->menu_ext && rt->menu_retry.failed(tick)) {
            log_msg(rt->host, VISE_LOG_INFO, "[vise-vfs] optional vise-menu extension unavailable, stopping retries");
        }
    }

    bool did_l1_rescan = false;
    if (rt->rescan_requested.exchange(false, std::memory_order_acq_rel)) {
        did_l1_rescan = true;
        {
            std::lock_guard lock(rt->logged_hits_mutex);
            rt->logged_first_hits.clear();
            rt->logged_map_types_hits.clear();
        }
        rt->last_map_types_not_ready.clear();
        const auto pkg_roots = collect_package_vfs_roots(*rt);
        rt->pkg_patch_roots = pkg_roots.patches;
        rt->pkg_stream_roots = merge_tables(*rt, pkg_roots, "hot-rescan", false);
        const auto st = rt->index.scan(
            rt->mods_dir, rt->config.max_files, rt->config.allow_rpf_overrides, override_roots(*rt, pkg_roots.overrides));
        format_scan_summary(*rt, st, "hot-rescan");
        scan_xml_presets(*rt);
        scan_xml_patches(*rt, rt->pkg_patch_roots);
        scan_byte_ranges(*rt, pkg_roots.ranges, "hot-rescan");
        scan_package_labels(*rt, pkg_roots.labels, "hot-rescan");
        register_preset_menu_toggles(*rt);
        if (device_hook_wanted(*rt) && !rt->hook.installed() &&
            !rt->hook_permanently_failed.load(std::memory_order_acquire) &&
            !rt->attach_watcher_active.load(std::memory_order_acquire)) {
            try_install_hook(*rt, false);
        }

        rt->stream_rescan_pending = true;
        rt->menu_stats_dirty.store(true, std::memory_order_release);
    }

    // Defer a rescan if the mount thread is using this generation for native
    // registration. The mount thread never waits for filesystem scanning.
    bool did_stream_rescan = false;
    if (rt->stream_rescan_pending) {
        const auto sync = rt->stream_index.try_sync();
        if (sync) {
            did_stream_rescan = true;
            g_anim_catalog.reset();
            const auto stream_st = rt->stream_index.scan(
                rt->stream_dir, rt->config.max_files, rt->pkg_stream_roots);
            format_stream_scan_summary(*rt, stream_st, "hot-rescan stream");
            publish_stream_awc_overrides(*rt, stream_st);
            load_stream_needs(*rt, stream_st);
            load_stream_like(*rt, stream_st);
            load_stream_textures(*rt, stream_st);
            if (device_hook_wanted(*rt) && !rt->hook.installed() &&
                !rt->hook_permanently_failed.load(std::memory_order_acquire) &&
                !rt->attach_watcher_active.load(std::memory_order_acquire)) {
                try_install_hook(*rt, false);
            }
            if (stream_st.file_count > 0u && !rt->stream_hook.installed() &&
                !rt->stream_hook_permanently_failed.load(std::memory_order_acquire) &&
                !rt->attach_watcher_active.load(std::memory_order_acquire)) {
                try_install_stream_hook(*rt, false);
            }
            rt->stream_rescan_pending = false;
            rt->stream_sync_needed.store(true, std::memory_order_release);
            rt->menu_stats_dirty.store(true, std::memory_order_release);
        }
    }

    if (did_l1_rescan || did_stream_rescan) {
        rt->vfs_state_generation.fetch_add(1u, std::memory_order_acq_rel);
        VfsStateEmitOptions emit_opts{};
        emit_opts.ok = true;
        emit_opts.reason = "rescan";
        emit_opts.view = "status";
        emit_opts.rescan_pending = rt->stream_rescan_pending;
        {
            std::lock_guard lock(rt->broadcast_mutex);
            if (rt->pending_rescan_broadcast.pending) {
                emit_opts.ok = rt->pending_rescan_broadcast.ok;
                emit_opts.reply_console = rt->pending_rescan_broadcast.reply_console;
                if (!rt->pending_rescan_broadcast.reason.empty()) {
                    emit_opts.reason = rt->pending_rescan_broadcast.reason;
                }
                if (!rt->pending_rescan_broadcast.view.empty()) {
                    emit_opts.view = rt->pending_rescan_broadcast.view;
                }
                emit_opts.request_id = rt->pending_rescan_broadcast.request_id;
                emit_opts.error = rt->pending_rescan_broadcast.error;
                emit_opts.preset_id = rt->pending_rescan_broadcast.preset_id;
                emit_opts.preset_enabled = rt->pending_rescan_broadcast.preset_enabled;
                if (!rt->stream_rescan_pending) {
                    rt->pending_rescan_broadcast = {};
                } else {
                    // Console reply emitted once; follow-up state event fires when stream scan finishes.
                    rt->pending_rescan_broadcast.reply_console = false;
                }
            }
        }
        emit_vfs_state_snapshot(*rt, emit_opts);
    }

    // Reconcile pending/bound Layer 2 stream overrides & add-ons safely on the title thread
    if (rt->stream_hook.installed() && rt->stream_index.enabled()) {
        const bool forced_sync = rt->stream_sync_needed.exchange(false, std::memory_order_acq_rel);
        const bool map_types_retry = !rt->last_map_types_not_ready.empty() && ((tick % 15u) == 0u);
        const bool periodic_sync = ((tick % 60u) == 0u);
        if (forced_sync || map_types_retry || periodic_sync) {
            const auto sc = rt->stream_index.state_counts();
            if (sc.pending > 0u || sc.bound_to_raw > 0u || sc.pending_map_types > 0u ||
                rt->stream_index.has_deferred_donors()) {
                const auto sync_res = rt->stream_hook.sync_pending_on_main_thread();
                if (sync_res.contended) {
                    // A mount thread held the sync guard; retry on the very next title tick.
                    rt->stream_sync_needed.store(true, std::memory_order_release);
                } else {
                    log_stream_sync_summary(*rt, sync_res);
                    const auto after = rt->stream_index.state_counts();
                    if (sync_res.not_ready > 0u && after.pending_map_types > 0u) {
                        const std::string reason =
                            (sync_res.map_types_not_ready_reason != nullptr &&
                             sync_res.map_types_not_ready_reason[0] != '\0')
                                ? std::string(sync_res.map_types_not_ready_reason)
                                : std::string("MapTypesStore / CStreaming not ready yet");
                        if (rt->last_map_types_not_ready != reason) {
                            rt->last_map_types_not_ready = reason;
                            log_msg(rt->host, VISE_LOG_INFO,
                                    "[vise-vfs] [stream] MapTypesStore request deferred (" +
                                        reason + "; pending=" +
                                        std::to_string(after.pending_map_types) + "), retrying");
                        }
                    } else if (after.pending_map_types == 0u) {
                        rt->last_map_types_not_ready.clear();
                    }
                    rt->menu_stats_dirty.store(true, std::memory_order_release);
                }
            } else {
                rt->last_map_types_not_ready.clear();
            }
        }
    }

    // Textures of `.needs` lists follow their stream files' slots, four times a second at 60 fps.
    if (rt->needs.lists() > 0u && rt->stream_hook.installed() && (tick % 15u) == 0u) {
        std::vector<std::string> lines;
        rt->stream_hook.update_needed_textures(rt->needs, lines);
        for (const auto& line : lines) {
            log_msg(rt->host, VISE_LOG_INFO, "[vise-vfs] [needs] " + line);
        }
    }

    // Per-language package text labels: sync immediately on first tick / after Rescan,
    // retry boundedly while text hook settles, and check language every ~2 seconds.
    if ((!rt->label_catalog.empty() || !rt->applied_labels.empty()) &&
        ((rt->labels_sync_needed && (rt->labels_sync_tries == 0u || (tick % 60u) == 0u)) ||
         (tick == 1u) || ((tick % 120u) == 0u))) {
        sync_package_labels_on_tick(*rt, tick == 1u || (tick % 120u) == 0u);
    }

    if (rt->menu_ext != nullptr &&
        (rt->menu_stats_dirty.exchange(false, std::memory_order_acq_rel) || (tick % 60u) == 0u)) {
        refresh_vise_menu_stats(*rt, false);
    }

    if (rt->status_dump_requested.exchange(false, std::memory_order_acq_rel)) {
        log_status_snapshot(*rt);
    }
    if (rt->config.log_meta_paths) {
        try {
            rt->meta_tracer.flush_if_due(false);
        } catch (...) {
        }
    }
    log_streaming_pool_headroom_once(*rt);
    publish_anim_catalog(*rt);
}

// After the initial scan: the rebuilt common.rpf is served only when the scan indexed it
// as g:/common.rpf (the VFS on, max_files not reached) and the archive signature check
// is then off. Otherwise its root is dropped, with one line; returns true when the scan
// had indexed it, so the caller scans again without it.
bool confirm_tints_archive(VfsRuntime& rt, const char* label) {
    if (rt.archive_root.empty()) {
        return false;
    }
    const std::string tag = std::string("[vise-vfs] tints (") + label + "): ";
    const std::filesystem::path file = rt.archive_root / "g" / "common.rpf";
    std::error_code ec;
    std::string local;
    const bool indexed = rt.index.resolve("g:/common.rpf", local) &&
                         std::filesystem::equivalent(file, utf8_to_path(local), ec) && !ec;
    std::string why;
    if (!indexed) {
        why = "the scan did not index it as g:/common.rpf (the VFS is off or max_files was reached)";
    } else {
#ifdef _WIN32
        std::string where;
        if (signature_check_off(why, where)) {
            log_msg(rt.host, VISE_LOG_WARN,
                    tag + "common.rpf served as g:/common.rpf; archive signature check off in memory (" + where + ")");
            return false;
        }
        why = "the archive signature check could not be switched off (" + why + ")";
#else
        why = "the archive signature check is switched off on Windows only";
#endif
    }
    log_msg(rt.host, VISE_LOG_WARN, tag + why + "; the tints are not served");
    rt.archive_root.clear();
    if (!archives_linked(rt)) {
        std::filesystem::remove(file, ec);
    }
    return indexed;
}

bool stop_runtime(std::unique_ptr<VfsRuntime> rt, const vise_host_api_v1* host,
                  bool log_status = false) noexcept {
    return vise_vfs::shutdown_runtime(std::move(rt), [host, log_status](VfsRuntime& runtime) {
        stop_attach_watcher(runtime);
        runtime.stream_index.stop_check_ahead();
        runtime.hook.set_meta_path_observer(false, nullptr, nullptr);
        g_anim_catalog.reset();
        {
            std::lock_guard lock(runtime.hook_log_mutex);
            runtime.hook_log_enabled = false;
        }
        detach_vise_menu(runtime);
        unregister_vfs_event_handlers(runtime, host);
        if (host != nullptr && vise_handle_valid(runtime.tick_handle)) {
            vise::Host(host).unregister_tick(runtime.tick_handle);
            runtime.tick_handle = {};
        }
#ifdef _WIN32
        runtime.table_merge_run_fn = nullptr;
        if (runtime.table_merge_dll != nullptr) {
            FreeLibrary(runtime.table_merge_dll);
            runtime.table_merge_dll = nullptr;
        }
#endif
        if (log_status && (runtime.hook.installed() || runtime.stream_hook.installed())) {
            try {
                log_status_snapshot(runtime);
            } catch (...) {
            }
        }
        const bool ranges_drained = vise_vfs::range_reads::remove();
        clear_all_package_labels(runtime);
        {
            std::vector<std::string> lines;
            runtime.stream_hook.release_needed_textures(runtime.needs, lines);
            for (const auto& line : lines) {
                log_msg(host, VISE_LOG_WARN, "[vise-vfs] [needs] " + line);
            }
        }
        const bool stream_drained = runtime.stream_hook.uninstall();
        const bool device_drained = runtime.hook.uninstall();
        if (runtime.config.log_meta_paths) {
            try {
                runtime.meta_tracer.flush_if_due(true);
            } catch (...) {
            }
        }
        if (ranges_drained) {
            vise_vfs::range_reads::set_log(nullptr, nullptr);
        }
        return ranges_drained && stream_drained && device_drained;
    });
}

} // namespace

// Early startup hook (#779): build the Layer 1 overrides/ index and install the
// fiDevice::GetDevice hook before the game reads early startup files (such as
// audio:/config/*.rel). Layer 1 only: table merge, XML patches, byte ranges, and
// Layer 2 RawStreamer stay in vise_plugin_init. No host table exists yet; early
// status and redirect hits are buffered and flushed when vise_plugin_init runs.
VISE_PLUGIN_START_EARLY(const vise_target_image_info_v1* image) {
    try {
        if (image == nullptr || image->base_address == 0u) {
            return;
        }
        {
            std::lock_guard lifetime(lifecycle_mutex);
            if (g_rt != nullptr || g_early_rt != nullptr) {
                return;
            }
        }

        auto rt = std::make_unique<VfsRuntime>();
        rt->early_started = true;
        rt->image.set_host(image->base_address, image->image_size, image->coff_timestamp);
        configure_runtime_paths(*rt);

        rt->index.set_enabled(rt->config.enabled);
        rt->stream_index.set_enabled(rt->config.enable_stream_overrides);
        rt->index.set_awc_overrides_enabled(rt->config.enable_stream_overrides);
        rt->verbose_log.store(rt->config.log_redirects, std::memory_order_relaxed);
        rt->log_first_hits.store(rt->config.log_first_hits, std::memory_order_relaxed);

        if (rt->config.log_meta_paths) {
            rt->meta_tracer.set_output(rt->base_dir / "vise-vfs-paths.txt");
            rt->hook.set_meta_path_observer(true, &on_meta_path, rt.get());
        }

        if (!rt->config.enabled && !rt->config.log_meta_paths) {
            return;
        }

        const auto pkg_overrides = collect_package_override_roots(*rt);
        const auto scan_stats = rt->index.scan(
            rt->mods_dir, rt->config.max_files, rt->config.allow_rpf_overrides, pkg_overrides);
        rt->early_scan_files = scan_stats.file_count;
        rt->early_scan_mounts = scan_stats.mount_count;

        if (!device_hook_wanted(*rt)) {
            rt->hook.set_meta_path_observer(false, nullptr, nullptr);
            return;
        }

        const bool wait_device = try_install_hook(*rt, false);
        if (!rt->hook.installed() && !wait_device) {
            rt->hook.set_meta_path_observer(false, nullptr, nullptr);
            return;
        }

        {
            std::lock_guard lifetime(lifecycle_mutex);
            if (g_rt != nullptr || g_early_rt != nullptr) {
                (void)stop_runtime(std::move(rt), nullptr);
                return;
            }
            g_early_rt = rt.release();
            if (wait_device) {
                start_attach_watcher(*g_early_rt, true, false);
            }
        }
    } catch (...) {
    }
}

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    std::unique_ptr<VfsRuntime> rt;
    try {
        {
            std::lock_guard lifetime(lifecycle_mutex);
            if (g_rt != nullptr) {
                return VISE_ERR_ALREADY_REGISTERED;
            }
        }
        vise::Host api(host);
        if (const auto st = api.check(); st != VISE_OK) {
            return st;
        }
        if (const auto st = vise::fill_info(info, "vise-vfs", "0.1.0", "VISE"); st != VISE_OK) {
            return st;
        }

        bool adopted_early = false;
        {
            std::lock_guard lifetime(lifecycle_mutex);
            if (g_rt != nullptr) {
                return VISE_ERR_ALREADY_REGISTERED;
            }
            if (g_early_rt != nullptr) {
                rt.reset(std::exchange(g_early_rt, nullptr));
                adopted_early = true;
            }
        }

        if (adopted_early) {
            attach_host_and_flush_early_logs(*rt, host);
            const auto early_cnt = rt->index.counters();
            char early_buf[256];
            std::snprintf(
                early_buf, sizeof(early_buf),
                "[vise-vfs] start_early handoff: fiDevice hook %s (%zu file(s), %zu mount(s), %llu early hit(s))",
                rt->hook.installed() ? "already active" : "watching for fiDeviceLocal",
                rt->early_scan_files,
                rt->early_scan_mounts,
                static_cast<unsigned long long>(early_cnt.redirect_hits));
            log_msg(rt->host, VISE_LOG_INFO, early_buf);
            if (rt->config.log_meta_paths) {
                log_msg(rt->host, VISE_LOG_INFO,
                        "[vise-vfs] tuning-path tracer on; unique virtual paths -> vise-vfs-paths.txt");
            }
        } else {
            rt = std::make_unique<VfsRuntime>();
            rt->host = host;
            cache_host_image(*rt);
            configure_runtime_paths(*rt);

            rt->index.set_enabled(rt->config.enabled);
            rt->stream_index.set_enabled(rt->config.enable_stream_overrides);
            rt->index.set_awc_overrides_enabled(rt->config.enable_stream_overrides);
            rt->verbose_log.store(rt->config.log_redirects, std::memory_order_relaxed);
            rt->log_first_hits.store(rt->config.log_first_hits, std::memory_order_relaxed);
            if (rt->config.log_meta_paths) {
                rt->meta_tracer.set_output(rt->base_dir / "vise-vfs-paths.txt");
                rt->hook.set_meta_path_observer(true, &on_meta_path, rt.get());
                log_msg(rt->host, VISE_LOG_INFO,
                        "[vise-vfs] tuning-path tracer on; unique virtual paths -> vise-vfs-paths.txt");
            }
        }

        const auto pkg_roots = collect_package_vfs_roots(*rt);
        rt->pkg_patch_roots = pkg_roots.patches;
        rt->pkg_stream_roots = merge_tables(*rt, pkg_roots, "initial scan", true);

        auto scan_stats = rt->index.scan(
            rt->mods_dir, rt->config.max_files, rt->config.allow_rpf_overrides, override_roots(*rt, pkg_roots.overrides));
        if (confirm_tints_archive(*rt, "initial scan")) {
            scan_stats = rt->index.scan(rt->mods_dir, rt->config.max_files, rt->config.allow_rpf_overrides,
                                        override_roots(*rt, pkg_roots.overrides));
        }
        format_scan_summary(*rt, scan_stats, "initial scan");
        scan_xml_presets(*rt);
        scan_xml_patches(*rt, rt->pkg_patch_roots);
        vise_vfs::range_reads::set_log(&on_range_log, rt.get());
        scan_byte_ranges(*rt, pkg_roots.ranges, "initial scan");
        scan_package_labels(*rt, pkg_roots.labels, "initial scan");

        const auto stream_stats = rt->stream_index.scan(
            rt->stream_dir, rt->config.max_files, rt->pkg_stream_roots);
        format_stream_scan_summary(*rt, stream_stats, "initial stream scan");
        publish_stream_awc_overrides(*rt, stream_stats);
        load_stream_needs(*rt, stream_stats);
        load_stream_like(*rt, stream_stats);
        load_stream_textures(*rt, stream_stats);
        if (rt->config.enable_stream_overrides && stream_stats.file_count > 0u) {
            rt->stream_index.check_ahead(stream_check_helpers());
        }

        bool wait_device = false;
        bool wait_stream = false;
        if (rt->hook.installed()) {
            wait_device = false;
        } else if (device_hook_wanted(*rt)) {
            wait_device = rt->attach_watcher_active.load(std::memory_order_acquire)
                              ? true
                              : try_install_hook(*rt, true);
        } else {
            log_msg(rt->host, VISE_LOG_INFO,
                    "[vise-vfs] standby: 0 loose overrides (fiDevice hook stays unpatched for zero I/O overhead until Rescan)");
        }
        if (stream_stats.file_count > 0u) {
            rt->stream_hook.register_addons_at_next_mount();
            wait_stream = try_install_stream_hook(*rt, true);
        } else {
            log_msg(rt->host, VISE_LOG_INFO,
                    "[vise-vfs] standby: 0 stream assets (RawStreamer hook stays unpatched until Rescan)");
        }
        try_attach_vise_menu(*rt);

        const auto tick_status = api.register_tick(&on_tick, rt.get(), &rt->tick_handle);
        if (tick_status != VISE_OK) {
            (void)stop_runtime(std::move(rt), host);
            return tick_status;
        }
        register_vfs_event_handlers(*rt);
        rt->vfs_state_generation.store(1u, std::memory_order_release);
        {
            VfsStateEmitOptions init_opts{};
            init_opts.ok = true;
            init_opts.reason = "init";
            init_opts.view = "status";
            emit_vfs_state_snapshot(*rt, init_opts);
        }

        if (rt->attach_watcher.joinable()) {
            if (!rt->attach_watcher_active.load(std::memory_order_acquire)) {
                rt->attach_watcher.join();
            } else if (wait_stream || !wait_device) {
                stop_attach_watcher(*rt);
                wait_device = !rt->hook.installed() &&
                              !rt->hook_permanently_failed.load(std::memory_order_acquire) &&
                              device_hook_wanted(*rt);
            }
        }

        {
            std::lock_guard lifetime(lifecycle_mutex);
            if (g_rt != nullptr) {
                (void)stop_runtime(std::move(rt), host);
                return VISE_ERR_ALREADY_REGISTERED;
            }
            g_rt = rt.release();
            start_attach_watcher(*g_rt, wait_device, wait_stream);
        }
        return VISE_OK;
    } catch (...) {
        (void)stop_runtime(std::move(rt), host);
        return VISE_ERR_INTERNAL;
    }
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host) {
    try {
        std::unique_ptr<VfsRuntime> rt;
        std::unique_ptr<VfsRuntime> early_rt;
        const vise_host_api_v1* active_host = host;
        {
            std::lock_guard lifetime(lifecycle_mutex);
            early_rt.reset(std::exchange(g_early_rt, nullptr));
            if (g_rt == nullptr) {
                if (early_rt != nullptr) {
                    (void)stop_runtime(std::move(early_rt), nullptr);
                }
                return;
            }
            if (active_host == nullptr) {
                active_host = g_rt->host;
            }
            rt.reset(std::exchange(g_rt, nullptr));
        }
        if (early_rt != nullptr) {
            (void)stop_runtime(std::move(early_rt), nullptr);
        }
        const bool freed = stop_runtime(std::move(rt), active_host, true);
        if (freed) {
            log_msg(active_host, VISE_LOG_INFO, "[vise-vfs] unloaded cleanly");
        } else {
            log_msg(active_host, VISE_LOG_WARN,
                    "[vise-vfs] hook retirement did not complete; runtime kept alive");
        }
    } catch (...) {
    }
}

// Private 1.0.2.1 development entry. Independent of the public v1 global
// resolver barrier. Called under the core startup lease, before script ticks.
// No override installation, file readback, script callbacks or VISE logging.
extern "C" VISE_PLUGIN_EXPORT int VISE_CALL
vise_vfs_private_mount_1021(std::uintptr_t image) noexcept {
    if (image == 0u) {
        return 0;
    }
    vise_vfs::NativeProbe1021 native(image, nullptr);
    if (native.publish_control(true) != nullptr) {
        return 0;
    }
    wchar_t opt[2]{};
    if (GetEnvironmentVariableW(L"VISE_PRIVATE_EARLY_FRAGMENTS", opt, 2) == 1 && opt[0] == L'1') {
        const bool registered = vise_vfs::register_startup_fragments_1021(image, native.provider());
        std::fprintf(stderr, "VISE_EARLY_FRAGMENTS complete=%d\n", static_cast<int>(registered));
    }
    return 1;
}

extern "C" VISE_PLUGIN_EXPORT vise_vfs_startup_result VISE_CALL
vise_vfs_on_filesystem_ready_v1(void) {
    try {
        std::lock_guard lifetime(lifecycle_mutex);
        if (g_rt == nullptr) {
            return VISE_VFS_NO_RUNTIME;
        }
        if (!g_rt->index.has_active_overrides()) {
            return VISE_VFS_NO_OVERRIDES;
        }
        try_install_hook(*g_rt, false);
        return g_rt->hook.installed() ? VISE_VFS_ACTIVE : VISE_VFS_UNAVAILABLE;
    } catch (...) {
        return VISE_VFS_UNAVAILABLE;
    }
}

extern "C" VISE_PLUGIN_EXPORT const vise_vfs_startup_api_v1* VISE_CALL
vise_vfs_query_startup_v1(void) {
    static const vise_vfs_startup_api_v1 api{
        sizeof(vise_vfs_startup_api_v1), 1u, &vise_vfs_on_filesystem_ready_v1};
    return &api;
}
