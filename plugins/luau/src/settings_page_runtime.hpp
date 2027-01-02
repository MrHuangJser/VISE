#pragma once

// Native Settings Pages (`vise.gameui.settings_page.*`) and extended Wardrobe
// (`vise.wardrobe.*`) Luau runtime bindings for VISE.
//
// Decoupled from `plugins/luau/src/plugin.cpp`'s private `Script` definition so
// wiring takes 3 calls in `plugin.cpp` with zero merge conflicts:
//   1. In `Script`: add member `vise::luau::SettingsPageRuntimeState settings_page_runtime_{};`
//   2. In `Script::install_api(vm)` (with `vise` at stack top):
//        vise::luau::register_settings_page_and_wardrobe_api(vm, -1, self.settings_page_runtime_, hooks);
//   3. In `Script::tick(dt)` (next to `pump_gameui_settings()`):
//        vise::luau::pump_settings_page_events(vm_.get(), settings_page_runtime_);
//      And in `Script::detach_gameui()`:
//        vise::luau::release_settings_page_runtime(vm_.get(), settings_page_runtime_);

#include <vise.hpp>
#include <vise/game_ui.hpp>

#include <lua.h>

#include <cstdint>
#include <mutex>
#include <vector>

namespace vise::luau {

// Host hooks bridging `settings_page_runtime` to `Script` (or a mock in unit tests).
struct SettingsPageHostHooks {
    void* user = nullptr;
    const vise_gameui_api_v1* (*get_gameui)(void* user) noexcept = nullptr;
    vise::Host* (*get_host)(void* user) noexcept = nullptr;
    bool (*is_outside_tick)(void* user) noexcept = nullptr;
    void (*prepare_callback)(void* user) noexcept = nullptr;
    void (*set_in_tick_event)(void* user, bool active) noexcept = nullptr;
    void (*report_error)(void* user, lua_State* vm, const char* context) noexcept = nullptr;
};

// Per-script ownership and callback state for Native Settings Pages.
// Non-copyable and non-movable once registered because native UI-thread close
// trampolines store a pointer to this object until unregistered.
struct SettingsPageRuntimeState {
    SettingsPageRuntimeState() = default;
    ~SettingsPageRuntimeState() noexcept;

    SettingsPageRuntimeState(const SettingsPageRuntimeState&) = delete;
    SettingsPageRuntimeState& operator=(const SettingsPageRuntimeState&) = delete;
    SettingsPageRuntimeState(SettingsPageRuntimeState&&) = delete;
    SettingsPageRuntimeState& operator=(SettingsPageRuntimeState&&) = delete;

    struct OwnedPage {
        uint32_t id = 0u;
        int close_cb_ref = LUA_NOREF;
        bool native_close_hooked = false;
    };

    struct OwnedTab {
        uint32_t page_id = 0u;
        uint32_t tab_id = 0u;
    };

    struct OwnedSection {
        uint32_t page_id = 0u;
        uint32_t tab_id = 0u;
        uint32_t section_id = 0u;
    };

    struct OwnedRow {
        uint32_t page_id = 0u;
        uint32_t tab_id = 0u;
        uint32_t section_id = 0u;
        uint32_t row_id = 0u;
        int32_t kind = VISE_SETTINGS_ROW_BOOL;
        int callback_ref = LUA_NOREF;
    };

    SettingsPageHostHooks hooks{};
    std::vector<OwnedPage> pages;
    std::vector<OwnedTab> tabs;
    std::vector<OwnedSection> sections;
    std::vector<OwnedRow> rows;

    // UI-thread -> script-tick queue for `on_settings_page_closed` callbacks.
    // The core fires close callbacks synchronously on the UI thread; never touch
    // `lua_State*` there. `pump_settings_page_events` drains this queue on tick.
    std::mutex closed_mutex;
    std::vector<uint32_t> pending_closed_pages;

    // Bridge on which `on_settings_page_closed` hooks were installed, kept so
    // teardown can always unregister before releasing state.
    const vise_gameui_api_v1* hooked_bridge = nullptr;
};

// Registers:
//   - `vise.gameui.settings_page` (create, destroy, tab_add, section_add, row_add,
//     row_set, row_set_range, row_set_help, row_set_visible_when, row_poll, open,
//     is_open, get_focused_row, select_tab, on_close)
//   - `vise.wardrobe` additions (grant, slot_of, set_content_tag, is_content_tag_on,
//     item_content_tag, load_collection, collection_item, request_model_outfit)
//
// `vise_table_idx` is the stack index of the `vise` table (or `0` to read global
// `"vise"`). Temporarily unlocks readonly flags on `vise.gameui` / `vise.wardrobe`
// if already sealed and restores them on exit. Leaves the Lua stack balanced.
bool register_settings_page_and_wardrobe_api(lua_State* vm,
                                             int vise_table_idx,
                                             SettingsPageRuntimeState& state,
                                             const SettingsPageHostHooks& hooks);

// Polls tracked settings-page rows with `on_change` callbacks and drains queued
// UI-thread `on_close` notifications on the script tick thread.
void pump_settings_page_events(lua_State* vm, SettingsPageRuntimeState& state);

// Unregisters all native close callbacks (waiting for any in-flight UI-thread
// call per `vise_gameui_api_v1::on_settings_page_closed`), destroys owned pages,
// and unrefs every Luau callback. Safe to call multiple times or with `vm == nullptr`.
void release_settings_page_runtime(lua_State* vm, SettingsPageRuntimeState& state) noexcept;

} // namespace vise::luau
