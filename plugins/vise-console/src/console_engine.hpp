#pragma once

#include <vise.hpp>

#include <atomic>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace vise::console {

class Engine;

struct Native {
    uint64_t hash;
    std::string hint;
};

class Catalog {
public:
    Catalog();
    bool load(const std::filesystem::path& profile);
    size_t size() const { return entries_.size(); }
    bool contains(std::string_view qualified) const;
    Native resolve(std::string_view name) const;
    std::vector<std::string> complete(std::string_view prefix) const;

private:
    void seed_vise_builtins();
    std::map<std::string, Native> entries_;
    std::map<std::string, std::vector<std::string>> aliases_;
};

struct Completion {
    std::vector<std::string> matches;
    size_t next = 0;
    size_t token_start = 0;
    bool cycled = false;

    void update(const Catalog& catalog, std::string_view text);
    void update(const Engine& engine, std::string_view text);
    void cycle(std::string& input, int direction = 1);
};

struct FilterState {
    std::optional<vise_log_level_t> min_level;
    bool exact_level = false;
    std::string tag; // Lowercased source/tag substring.
    bool invert_tag = false;
    bool logs_only = false;

    bool active() const noexcept { return min_level.has_value() || !tag.empty() || logs_only; }
    std::string describe() const;
};

struct SearchState {
    std::string query;
    bool case_sensitive = false;
    bool filter_mode = false;

    bool active() const noexcept { return !query.empty(); }
    std::string describe() const;
};

struct OutputMatch {
    size_t index = 0; // 1-based line index in the current output buffer.
    std::string text;
};

struct VfsPresetSummary {
    std::string id;
    std::string title;
    std::string description;
    std::string group;
    bool enabled = false;
    bool default_enabled = true;
    std::string mod_relative;
    size_t patch_count = 0;
    std::vector<std::string> patches;
};

struct VfsConflictSummary {
    std::string target;
    std::string mod_a;
    std::string mod_b;
    std::string field;
    std::string path;
    std::string detail;
};

struct VfsStateSnapshot {
    std::string schema;
    bool ok = false;
    std::string reason;
    std::string request_id;
    std::string error;
    uint64_t generation = 0;
    bool rescan_pending = false;

    std::string l1_hook;
    bool l1_enabled = false;
    size_t l1_files = 0;
    size_t l1_mounts_count = 0;
    std::vector<std::string> l1_mounts;
    uint64_t l1_lookups = 0;
    uint64_t l1_hits = 0;
    uint64_t l1_rewrites = 0;
    size_t l1_case_collisions = 0;

    std::string l2_hook;
    bool l2_enabled = false;
    size_t l2_files = 0;
    size_t l2_bound = 0;
    size_t l2_pending = 0;
    size_t l2_failed = 0;
    uint64_t l2_mount_intercepts = 0;
    uint64_t l2_addons = 0;
    uint64_t l2_late_replacements = 0;
    size_t l2_stem_collisions = 0;

    bool patches_enabled = false;
    uint64_t patches_generation = 0;
    size_t patches_seen = 0;
    size_t patches_ok = 0;
    size_t patch_targets = 0;
    size_t patch_warnings = 0;
    size_t patch_errors = 0;
    size_t patch_skipped = 0;
    size_t patch_applied_targets = 0;
    size_t patch_binary_skips = 0;
    size_t patch_runtime_failures = 0;
    size_t patch_conflict_count = 0;
    std::vector<VfsConflictSummary> conflicts;
    std::vector<std::string> patch_messages;

    std::vector<VfsPresetSummary> presets;
    size_t presets_enabled = 0;
    size_t total_conflicts = 0;
};

struct VfsQueryPayload {
    std::string view{"status"};
    bool reply_console = false;
    std::string request_id;
};

struct VfsPresetSetPayload {
    std::string id;
    bool enabled = false;
    bool rescan = true;
    bool reply_console = false;
    std::string request_id;
};

bool is_valid_vfs_preset_id(std::string_view id) noexcept;
std::string build_vfs_query_json(std::string_view view = "status",
                                 bool reply_console = true,
                                 std::string_view request_id = {});
std::string build_vfs_rescan_json(bool reply_console = true,
                                  std::string_view request_id = {});
std::string build_vfs_preset_set_json(std::string_view id,
                                      bool enabled,
                                      bool rescan = true,
                                      bool reply_console = true,
                                      std::string_view request_id = {});
std::optional<VfsQueryPayload> parse_vfs_query_json(std::string_view json);
std::optional<VfsPresetSetPayload> parse_vfs_preset_set_json(std::string_view json);
std::optional<VfsStateSnapshot> parse_vfs_state_json(std::string_view json);
std::vector<std::string> format_vfs_state_lines(const VfsStateSnapshot& state,
                                                std::string_view view = "status");

struct Diagnostics {
    std::function<std::vector<std::string>(std::string_view args)> packages;
    std::function<std::vector<std::string>(std::string_view args)> plugins;
    std::function<std::vector<std::string>(std::string_view args)> perf;
    std::function<std::vector<std::string>(std::string_view args)> reload;
    std::function<std::vector<std::string>(std::string_view args)> scripts;
    std::function<std::vector<std::string>(std::string_view code, uint32_t timeout_ms)> eval_luau;
    std::function<std::vector<std::string>()> status;
    std::function<vise_status_t(std::string_view name, std::string_view payload_json)> emit_event;
    std::function<std::vector<std::string>()> complete_plugins;
    std::function<std::vector<std::string>()> complete_vfs_presets;
};

using Invoke = std::function<vise_status_t(uint64_t, NativeCall&)>;
using Reader = std::function<bool(uint64_t, std::span<uint8_t>)>;
using Module = std::function<uint64_t(const std::string&)>;

class Engine {
public:
    explicit Engine(Invoke invoke, Reader read = {}, Module module = {}, size_t limit = 256);
    Catalog catalog; // Populated once, before publishing the engine to callbacks.

    bool open_log(const std::filesystem::path& file);
    void submit(std::string line);
    void drain(); // Single script thread only.
    std::string navigate(int direction, const std::string& current);
    void scroll(int lines);
    void scroll_to_top();
    void scroll_to_bottom();
    std::vector<std::string> visible(size_t rows = 256) const;

    // Shows one host log line as "[LEVEL] text". Any thread; not written to vise_console.log.
    void log(vise_log_level_t level, std::string_view message);
    void show_log(bool on) { show_log_ = on; }
    bool showing_log() const { return show_log_; }

    // Thread-safe output append for async bridges (e.g. Luau eval worker or event bus).
    void post_line(std::string text);
    void clear_output();

    // Command history persistence & search.
    void set_history_limit(size_t limit);
    size_t history_limit() const;
    bool load_history(const std::filesystem::path& file);
    bool save_history(const std::filesystem::path& file) const;
    bool bind_history_file(const std::filesystem::path& file);
    void flush_history() const;
    void clear_history();
    std::vector<std::string> history_entries() const;
    std::vector<std::string> search_history(std::string_view query) const;

    // Command aliases.
    bool register_alias(std::string name, std::string expansion, std::string* error = nullptr);
    bool unregister_alias(std::string_view name);
    std::map<std::string, std::string> aliases() const;

    // Context-aware completion for commands, flags, aliases, variables, and natives.
    std::vector<std::string> complete(std::string_view text, size_t* out_token_start = nullptr) const;

    // Live log level / source filtering.
    void set_filter(FilterState filter);
    void clear_filter();
    FilterState filter() const;
    std::vector<std::string> known_tags() const;
    size_t total_output_lines() const;
    size_t filtered_output_lines() const;

    // Output search & highlighting.
    std::vector<OutputMatch> find_in_output(std::string_view query, bool case_sensitive = false) const;
    void set_search(SearchState search);
    void clear_search();
    SearchState search() const;
    bool matches_search(std::string_view line) const;

    // Diagnostics & cross-plugin bridge callbacks.
    void set_diagnostics(Diagnostics diag);
    std::vector<std::string> recent_hitch_logs(size_t max_count = 8) const;

    // Runtime VFS state bridge (`vise.vfs.state`) for live preset tab-completion & inspection.
    bool ingest_vfs_state_json(std::string_view payload_json);
    std::vector<std::string> known_vfs_presets() const;
    std::optional<VfsStateSnapshot> last_vfs_state() const;

private:
    struct OutputEntry {
        std::string text;
        bool is_log = false;
        vise_log_level_t level = VISE_LOG_INFO;
        std::string tag; // Extracted source tag (lowercased), if any.
    };

    using Value = std::variant<uint64_t, float, std::string, Vec3, NativeHandle>;
    static std::string display(const Value& value);
    static std::string extract_tag(std::string_view message);
    bool matches_entry_locked(const OutputEntry& entry) const;
    size_t filtered_count_locked() const;
    bool save_history_locked(const std::filesystem::path& file) const;

    Value expression(const std::string& token);
    NativeCall call(const std::string& name, NativeCall args, bool implicit);
    void execute(const std::string& line, size_t alias_depth = 0);
    void execute_filter(const std::vector<std::string>& words);
    void execute_search(std::string_view rest);
    void execute_history(const std::vector<std::string>& words, std::string_view rest);
    void execute_alias(std::string_view rest);
    void execute_eval(std::string_view rest);
    void execute_emit(std::string_view rest);
    void execute_vfs(const std::vector<std::string>& words);
    void execute_help(std::string_view topic);
    void peek(const std::vector<std::string>& words);
    void print(const std::string& text);
    void print_lines(const std::vector<std::string>& lines);
    void append(OutputEntry entry);

    Invoke invoke_;
    Reader read_;
    Module module_;
    Diagnostics diag_;
    std::ofstream log_;
    std::map<std::string, Value> vars_;
    std::optional<Value> me_;
    uint64_t last_ = 0;

    mutable std::mutex mutex_;
    std::deque<std::string> queue_, history_;
    std::deque<OutputEntry> output_;
    std::map<std::string, std::string> aliases_;
    std::filesystem::path history_path_;
    mutable bool history_dirty_ = false;
    std::string draft_;
    size_t index_ = 0, offset_ = 0, limit_, history_limit_ = 64;
    FilterState filter_;
    SearchState search_;
    std::optional<VfsStateSnapshot> last_vfs_state_;
    std::vector<std::string> vfs_presets_;
    std::atomic<bool> show_log_{true};
};

} // namespace vise::console
