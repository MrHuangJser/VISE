//! Clean-room runner detection, loose-file push, and DevBridge client.
//!
//! Mirrors VISE Manager auto-detection and the in-process DevBridge on
//! `127.0.0.1:19660` without linking the game or the manager.

mod conflicts;
mod devbridge;
mod install;
mod runners;
mod watch;

pub use conflicts::{
    analyze_package_conflicts, check_conflicts, normalize_package_path, normalize_virtual_target,
    PackageConflictEntry, StagedConflictReport,
};
pub use devbridge::{
    dev_bridge_settings_from_ini, eval_luau, health, perf, reload, screenshot_png, DevBridgeSettings,
};
pub use install::push_loose_file;
pub use runners::{detect_runners, inspect_runner_dir};
pub use vise_project;
pub use vise_studio_api::{self as api, StudioError, StudioResult};
pub use watch::{poll_blender_bridge, BlenderSyncEvent};
