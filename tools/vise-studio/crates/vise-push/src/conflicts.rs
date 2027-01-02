//! Full-path multi-mod & loose-asset conflict engine using VISE VFS priority.
//!
//! Covers all VISE 1.4/1.5 conflict-prone roots across installed `packages/`,
//! loose `mods/`, and runner `plugins/`:
//! - `stream/` (RAGE9 RawStreamer leaf stems & `addon/` priority)
//! - `overrides/` (Layer 1 virtual mount overrides vs loose `mods/<mount>/`)
//! - `patches/` (`.vpatch.json` target XML/meta virtual path + op overlap)
//! - `textures/` (`.dgtex` 64-bit DGTX keys and relative paths)
//! - `labels/` (language JSON files with per-key overlap detection)
//! - `audio/` (banks, loops, and `audio/engine_aliases.json` per-model keys)
//! - `modshop/` (`.modshop.json` filenames, manifest ids, and item/part ids)
//! - `boot_storage.json` / `vehicle/boot_storage.json` (per-model keys)
//! - `engine_aliases.json` (root or `audio/engine_aliases.json`)
//! - `plugins/*.asi` (duplicate plugins and known DirectStorage hook conflicts)

use std::collections::{BTreeMap, BTreeSet};
use std::fs;
use std::path::Path;

use serde::{Deserialize, Serialize};
use serde_json::Value;
use vise_studio_api::ConflictStatus;

use crate::runners::is_reparse_point;

const MAX_NORMALIZED_PATH_LEN: usize = 512;
const MAX_INSPECT_JSON_BYTES: u64 = 2 * 1024 * 1024;
const MAX_WALK_DEPTH: usize = 12;

/// Where an enabled copy of a legacy stem/asset lives.
#[derive(Clone, Copy, PartialEq, Eq)]
enum Layer {
    Addon,
    Stream,
    Texture,
    Override,
    Patch,
    Package,
    Plugin,
}

/// One detected conflict or overlap between a staged package and an installed mod or loose file.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct PackageConflictEntry {
    pub category: String,
    /// `"conflict"` (direct overwrite/collision), `"warning"` (stackable/cross-layer), or `"info"`.
    pub severity: String,
    pub staged_path: String,
    pub conflict_key: String,
    pub other_mod: String,
    pub other_path: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub other_load_order: Option<i64>,
    pub winner: String,
    pub reason: String,
}

/// Complete pre-ship conflict report for a staged VISE package against a runner directory.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct StagedConflictReport {
    pub package_id: String,
    pub runner_path: String,
    pub scanned_packages: usize,
    pub scanned_loose_files: usize,
    pub conflict_count: usize,
    pub warning_count: usize,
    pub conflicts: Vec<PackageConflictEntry>,
    pub rejected_paths: Vec<String>,
}

/// Normalize and validate a package-relative path.
///
/// Converts `\` to `/`, rejects empty strings, NUL/control characters, drive
/// letters/colons, leading or trailing slashes (absolute/UNC paths), empty
/// segments (`//`), `.` and `..` traversal segments, and overly long paths.
pub fn normalize_package_path(raw: &str) -> Option<String> {
    let trimmed = raw.trim();
    if trimmed.is_empty() || trimmed.len() > MAX_NORMALIZED_PATH_LEN {
        return None;
    }
    if trimmed
        .bytes()
        .any(|b| b == 0 || b < 0x20 || b == 0x7F || b == b':')
    {
        return None;
    }
    if trimmed.starts_with('/') || trimmed.starts_with('\\') || trimmed.ends_with('/') || trimmed.ends_with('\\') {
        return None;
    }
    let normalized = trimmed.replace('\\', "/");
    for seg in normalized.split('/') {
        if seg.is_empty() || seg == "." || seg == ".." {
            return None;
        }
    }
    Some(normalized)
}

/// Normalize a RAGE virtual target path such as `common:/data/handling.meta`
/// into a canonical lowercase relative key `common/data/handling.meta`.
pub fn normalize_virtual_target(raw: &str) -> Option<String> {
    let trimmed = raw.trim();
    if trimmed.is_empty() || trimmed.len() > MAX_NORMALIZED_PATH_LEN {
        return None;
    }
    if trimmed.bytes().any(|b| b == 0 || b < 0x20 || b == 0x7F) {
        return None;
    }
    let replaced = trimmed.replace('\\', "/").replace(":/", "/");
    let stripped = replaced.trim_start_matches('/').trim_end_matches('/');
    if stripped.is_empty() || stripped.contains(':') {
        return None;
    }
    let mut parts = Vec::new();
    for seg in stripped.split('/') {
        if seg.is_empty() || seg == "." || seg == ".." {
            return None;
        }
        parts.push(seg.to_ascii_lowercase());
    }
    if parts.is_empty() {
        None
    } else {
        Some(parts.join("/"))
    }
}

/// Report how an asset stem or full package-relative path resolves inside `runner_root`.
///
/// Accepts both bare stems (`"adder"`) and normalized full package-relative paths
/// (`"stream/cars/adder.zdr"`, `"overrides/common/data/handling.meta"`,
/// `"patches/handling.vpatch.json"`, `"textures/comet.dgtex"`, `"labels/american.json"`,
/// `"audio/engine_aliases.json"`, `"vehicle/boot_storage.json"`, `"modshop/kit.modshop.json"`,
/// `"plugins/custom.asi"`). Traversal (`..`), absolute paths, colons, and NUL bytes
/// are safely rejected as `ConflictStatus::Clean`.
///
/// * `Added` — winning enabled file is under `addon/` and nothing else enabled claims it.
/// * `Modified` — a single enabled layer claims the asset/path.
/// * `Conflict` — two or more enabled layers/packages claim the same asset/path.
/// * `Removed` — the asset/path exists only under `.disabled`.
/// * `Clean` — no loose/package override; stock (or absence) stands.
pub fn check_conflicts(runner_root: &Path, asset_or_path: &str) -> ConflictStatus {
    let trimmed = asset_or_path.trim();
    if trimmed.is_empty()
        || trimmed
            .bytes()
            .any(|b| b == 0 || b < 0x20 || b == 0x7F || b == b':')
    {
        return ConflictStatus::Clean;
    }
    if !trimmed.contains(['/', '\\', '.']) {
        return check_legacy_stem_conflicts(runner_root, trimmed);
    }
    let Some(norm) = normalize_package_path(trimmed) else {
        return ConflictStatus::Clean;
    };
    check_full_path_conflicts(runner_root, &norm)
}

fn check_legacy_stem_conflicts(runner_root: &Path, stem: &str) -> ConflictStatus {
    let stem_l = stem.to_ascii_lowercase();

    let mut addon = false;
    let mut stream = false;
    let mut texture = false;
    let mut disabled_only = false;

    let stream_root = runner_root.join("mods").join("stream");
    walk(&stream_root, &stem_l, false, &mut |layer, disabled| {
        if disabled {
            disabled_only = true;
        } else {
            match layer {
                Layer::Addon => addon = true,
                Layer::Stream => stream = true,
                _ => {}
            }
        }
    });

    let tex_root = runner_root.join("mods").join("textures");
    walk(&tex_root, &stem_l, true, &mut |layer, disabled| {
        if disabled {
            disabled_only = true;
        } else if layer == Layer::Texture {
            texture = true;
        }
    });

    let enabled = [addon, stream, texture].iter().filter(|v| **v).count();
    if enabled >= 2 {
        return ConflictStatus::Conflict;
    }
    if addon {
        return ConflictStatus::Added;
    }
    if stream || texture {
        return ConflictStatus::Modified;
    }
    if disabled_only {
        return ConflictStatus::Removed;
    }
    ConflictStatus::Clean
}

#[derive(Default)]
struct FullPathAcc {
    enabled_hits: usize,
    addon_only: bool,
    disabled_only: bool,
}

impl FullPathAcc {
    fn record(&mut self, layer: Layer, disabled: bool) {
        if disabled {
            self.disabled_only = true;
        } else {
            self.enabled_hits += 1;
            if self.enabled_hits == 1 && layer == Layer::Addon {
                self.addon_only = true;
            } else {
                self.addon_only = false;
            }
        }
    }

    fn finish(self) -> ConflictStatus {
        if self.enabled_hits >= 2 {
            ConflictStatus::Conflict
        } else if self.addon_only {
            ConflictStatus::Added
        } else if self.enabled_hits == 1 {
            ConflictStatus::Modified
        } else if self.disabled_only {
            ConflictStatus::Removed
        } else {
            ConflictStatus::Clean
        }
    }
}

fn check_full_path_conflicts(runner_root: &Path, norm_rel: &str) -> ConflictStatus {
    let low = norm_rel.to_ascii_lowercase();
    let mut acc = FullPathAcc::default();

    if low.starts_with("stream/") {
        let leaf = low.rsplit('/').next().unwrap_or("");
        if is_ignored_stream_doc(leaf) {
            return ConflictStatus::Clean;
        }
        let mut addon = false;
        let mut loose_stream = false;
        let stream_root = runner_root.join("mods").join("stream");
        walk_exact_leaf(&stream_root, leaf, &mut |is_addon, disabled| {
            if disabled {
                acc.disabled_only = true;
            } else if is_addon {
                addon = true;
            } else {
                loose_stream = true;
            }
        });
        if addon {
            acc.record(Layer::Addon, false);
        }
        if loose_stream {
            acc.record(Layer::Stream, false);
        }
        for (pkg_dir, pkg_disabled) in list_package_dirs(runner_root) {
            let mut found = false;
            let mut found_addon = false;
            walk_exact_leaf(&pkg_dir.join("stream"), leaf, &mut |is_addon, file_disabled| {
                if !file_disabled {
                    found = true;
                    found_addon |= is_addon;
                }
            });
            if found {
                acc.record(if found_addon { Layer::Addon } else { Layer::Package }, pkg_disabled);
            }
        }
    } else if let Some(rest) = low.strip_prefix("overrides/") {
        // Check loose Layer 1 override (`mods/<mount>/<rest>`)
        if let Some((mount, _)) = rest.split_once('/') {
            if !matches!(mount, "stream" | "textures" | "patches" | "modshop") {
                let loose = join_rel(&runner_root.join("mods"), rest);
                if loose.is_file() && !is_reparse_point(&loose) {
                    acc.record(Layer::Override, false);
                }
                let loose_dis = join_rel(&runner_root.join("mods").join(".disabled"), rest);
                if loose_dis.is_file() && !is_reparse_point(&loose_dis) {
                    acc.record(Layer::Override, true);
                }
            }
        }
        for (pkg_dir, pkg_disabled) in list_package_dirs(runner_root) {
            let cand = join_rel(&pkg_dir.join("overrides"), rest);
            if cand.is_file() && !is_reparse_point(&cand) {
                acc.record(Layer::Package, pkg_disabled);
            }
        }
    } else if let Some(rest) = low.strip_prefix("textures/") {
        let leaf = low.rsplit('/').next().unwrap_or("");
        if is_ignored_doc_file(leaf) {
            return ConflictStatus::Clean;
        }
        let mut loose_tex = false;
        let tex_root = runner_root.join("mods").join("textures");
        walk_exact_leaf(&tex_root, leaf, &mut |_, disabled| {
            if disabled {
                acc.disabled_only = true;
            } else {
                loose_tex = true;
            }
        });
        if loose_tex {
            acc.record(Layer::Texture, false);
        }
        for (pkg_dir, pkg_disabled) in list_package_dirs(runner_root) {
            let exact = join_rel(&pkg_dir.join("textures"), rest);
            let mut found = exact.is_file() && !is_reparse_point(&exact);
            if !found {
                walk_exact_leaf(&pkg_dir.join("textures"), leaf, &mut |_, file_disabled| {
                    if !file_disabled {
                        found = true;
                    }
                });
            }
            if found {
                acc.record(Layer::Package, pkg_disabled);
            }
        }
    } else if let Some(rest) = low.strip_prefix("patches/") {
        // Check loose `mods/patches/` and `packages/*/patches/`
        let loose_patches = runner_root.join("mods").join("patches");
        let leaf = low.rsplit('/').next().unwrap_or("");
        let mut loose_found = false;
        walk_exact_leaf(&loose_patches, leaf, &mut |_, disabled| {
            if disabled {
                acc.disabled_only = true;
            } else {
                loose_found = true;
            }
        });
        if loose_found {
            acc.record(Layer::Patch, false);
        }
        for (pkg_dir, pkg_disabled) in list_package_dirs(runner_root) {
            let exact = join_rel(&pkg_dir.join("patches"), rest);
            if exact.is_file() && !is_reparse_point(&exact) {
                acc.record(Layer::Package, pkg_disabled);
            }
        }
    } else if let Some(rest) = low.strip_prefix("labels/") {
        for (pkg_dir, pkg_disabled) in list_package_dirs(runner_root) {
            let cand = join_rel(&pkg_dir.join("labels"), rest);
            if cand.is_file() && !is_reparse_point(&cand) {
                acc.record(Layer::Package, pkg_disabled);
            }
        }
    } else if low == "engine_aliases.json" || low == "audio/engine_aliases.json" {
        for (pkg_dir, pkg_disabled) in list_package_dirs(runner_root) {
            let a = pkg_dir.join("audio").join("engine_aliases.json");
            let b = pkg_dir.join("engine_aliases.json");
            if (a.is_file() && !is_reparse_point(&a)) || (b.is_file() && !is_reparse_point(&b)) {
                acc.record(Layer::Package, pkg_disabled);
            }
        }
    } else if low == "boot_storage.json" || low == "vehicle/boot_storage.json" {
        for (pkg_dir, pkg_disabled) in list_package_dirs(runner_root) {
            let a = pkg_dir.join("vehicle").join("boot_storage.json");
            let b = pkg_dir.join("boot_storage.json");
            if (a.is_file() && !is_reparse_point(&a)) || (b.is_file() && !is_reparse_point(&b)) {
                acc.record(Layer::Package, pkg_disabled);
            }
        }
    } else if let Some(rest) = low.strip_prefix("audio/") {
        let leaf = low.rsplit('/').next().unwrap_or("");
        if is_ignored_doc_file(leaf) {
            return ConflictStatus::Clean;
        }
        if leaf.ends_with(".awc") || leaf.ends_with(".dat151") {
            let mut loose_found = false;
            walk_exact_leaf(&runner_root.join("mods").join("stream"), leaf, &mut |_, disabled| {
                if disabled {
                    acc.disabled_only = true;
                } else {
                    loose_found = true;
                }
            });
            if loose_found {
                acc.record(Layer::Stream, false);
            }
        }
        for (pkg_dir, pkg_disabled) in list_package_dirs(runner_root) {
            let cand = join_rel(&pkg_dir.join("audio"), rest);
            if cand.is_file() && !is_reparse_point(&cand) {
                acc.record(Layer::Package, pkg_disabled);
            }
        }
    } else if low.ends_with(".modshop.json") {
        let leaf = low.rsplit('/').next().unwrap_or("");
        let mut loose_ms = false;
        walk_exact_leaf(&runner_root.join("mods").join("modshop"), leaf, &mut |_, disabled| {
            if disabled {
                acc.disabled_only = true;
            } else {
                loose_ms = true;
            }
        });
        if loose_ms {
            acc.record(Layer::Override, false);
        }
        for (pkg_dir, pkg_disabled) in list_package_dirs(runner_root) {
            let mut found = false;
            walk_exact_leaf(&pkg_dir.join("modshop"), leaf, &mut |_, file_disabled| {
                if !file_disabled {
                    found = true;
                }
            });
            let root_cand = pkg_dir.join(leaf);
            if root_cand.is_file() && !is_reparse_point(&root_cand) {
                found = true;
            }
            if found {
                acc.record(Layer::Package, pkg_disabled);
            }
        }
    } else if let Some(rest) = low.strip_prefix("plugins/") {
        if rest.ends_with(".asi") {
            let leaf = rest.rsplit('/').next().unwrap_or(rest);
            let runner_plugin = runner_root.join("plugins").join(leaf);
            if runner_plugin.is_file() && !is_reparse_point(&runner_plugin) {
                acc.record(Layer::Plugin, false);
            }
            let dis_plugin = runner_root.join("plugins").join(format!("{leaf}.disabled"));
            if dis_plugin.is_file() && !is_reparse_point(&dis_plugin) {
                acc.record(Layer::Plugin, true);
            }
            for (pkg_dir, pkg_disabled) in list_package_dirs(runner_root) {
                let cand = pkg_dir.join("plugins").join(leaf);
                if cand.is_file() && !is_reparse_point(&cand) {
                    acc.record(Layer::Package, pkg_disabled);
                }
            }
        }
    }

    acc.finish()
}

/// Analyze a staged package's full file map against all enabled packages, loose
/// `mods/` layers, and runner `plugins/` inside `runner_root`.
pub fn analyze_package_conflicts(
    runner_root: &Path,
    package_id: &str,
    staged_load_order: i64,
    staged_files: &BTreeMap<String, Vec<u8>>,
) -> StagedConflictReport {
    let mut rejected_paths = Vec::new();
    let mut staged_claims = PackageClaims::default();

    for (raw_rel, bytes) in staged_files {
        match normalize_package_path(raw_rel) {
            Some(norm) => collect_file_claims(&norm, bytes, &mut staged_claims),
            None => rejected_paths.push(raw_rel.clone()),
        }
    }

    let mut conflicts = Vec::new();
    let mut scanned_packages = 0usize;
    let mut scanned_loose_files = 0usize;

    // 1. Compare against installed enabled packages under `<runner>/packages/`.
    let packages_dir = runner_root.join("packages");
    if packages_dir.is_dir() && !is_reparse_point(&packages_dir) {
        if let Ok(rd) = fs::read_dir(&packages_dir) {
            let mut pkg_paths: Vec<_> = rd.flatten().map(|e| e.path()).collect();
            pkg_paths.sort();
            for pkg_dir in pkg_paths {
                if !pkg_dir.is_dir() || is_reparse_point(&pkg_dir) {
                    continue;
                }
                let Some(dir_name) = pkg_dir.file_name().and_then(|s| s.to_str()) else {
                    continue;
                };
                if dir_name.starts_with('.') {
                    continue;
                }
                // Updating/reinstalling the same package id is not a cross-mod conflict.
                if dir_name.eq_ignore_ascii_case(package_id) {
                    continue;
                }
                scanned_packages += 1;
                let other_load_order = read_package_load_order(&pkg_dir).unwrap_or(0);
                let mut other_claims = PackageClaims::default();
                collect_package_dir_claims(&pkg_dir, &pkg_dir, 0, &mut other_claims);
                compare_claims(
                    package_id,
                    staged_load_order,
                    &staged_claims,
                    dir_name,
                    Some(other_load_order),
                    false,
                    &other_claims,
                    &mut conflicts,
                );
            }
        }
    }

    // 2. Compare against loose `<runner>/mods/` layers and `<runner>/plugins/*.asi`.
    let mut loose_claims = PackageClaims::default();
    scanned_loose_files += collect_loose_runner_claims(runner_root, &mut loose_claims);
    if scanned_loose_files > 0 {
        compare_claims(
            package_id,
            staged_load_order,
            &staged_claims,
            "loose:mods/",
            None,
            true,
            &loose_claims,
            &mut conflicts,
        );
    }

    // 3. Compare staged `plugins/*.asi` against `<runner>/plugins/*.asi`.
    let mut runner_plugin_claims = PackageClaims::default();
    let runner_plugins_count = collect_runner_plugin_claims(runner_root, &mut runner_plugin_claims);
    if runner_plugins_count > 0 {
        compare_claims(
            package_id,
            staged_load_order,
            &staged_claims,
            "runner:plugins/",
            None,
            true,
            &runner_plugin_claims,
            &mut conflicts,
        );
    }

    // Deterministic sort and deduplication.
    conflicts.sort_by(|a, b| {
        severity_rank(&a.severity)
            .cmp(&severity_rank(&b.severity))
            .then_with(|| a.category.cmp(&b.category))
            .then_with(|| a.staged_path.cmp(&b.staged_path))
            .then_with(|| a.other_mod.cmp(&b.other_mod))
            .then_with(|| a.conflict_key.cmp(&b.conflict_key))
            .then_with(|| a.other_path.cmp(&b.other_path))
    });
    conflicts.dedup_by(|a, b| {
        a.category == b.category
            && a.staged_path == b.staged_path
            && a.conflict_key == b.conflict_key
            && a.other_mod == b.other_mod
            && a.other_path == b.other_path
    });

    let conflict_count = conflicts.iter().filter(|c| c.severity == "conflict").count();
    let warning_count = conflicts.iter().filter(|c| c.severity == "warning").count();

    StagedConflictReport {
        package_id: package_id.to_string(),
        runner_path: runner_root.display().to_string(),
        scanned_packages,
        scanned_loose_files,
        conflict_count,
        warning_count,
        conflicts,
        rejected_paths,
    }
}

fn severity_rank(s: &str) -> u8 {
    match s {
        "conflict" => 0,
        "warning" => 1,
        _ => 2,
    }
}

#[derive(Debug, Clone)]
struct StreamClaim {
    rel_path: String,
    is_addon: bool,
}

#[derive(Debug, Clone)]
struct VpatchClaim {
    rel_path: String,
    target_norm: String,
    priority: i64,
    op_targets: BTreeSet<String>,
    parsed_ok: bool,
}

#[derive(Debug, Clone)]
struct TextureClaim {
    rel_path: String,
    dgtx_key: Option<u64>,
}

#[derive(Debug, Clone)]
struct LabelClaim {
    rel_path: String,
    keys: Option<BTreeSet<String>>,
}

#[derive(Debug, Clone)]
struct KeyMapClaim {
    rel_path: String,
    keys: Option<BTreeSet<String>>,
}

#[derive(Debug, Clone)]
struct ModshopClaim {
    rel_path: String,
    leaf_lower: String,
    manifest_id: Option<String>,
    item_keys: BTreeSet<String>,
}

#[derive(Default)]
struct PackageClaims {
    /// lowercase leaf filename (`adder.zft`) -> claims
    stream: BTreeMap<String, Vec<StreamClaim>>,
    /// normalized virtual path (`common/data/handling.meta`) -> rel_paths
    overrides: BTreeMap<String, Vec<String>>,
    /// `.vpatch.json` entries
    vpatches: Vec<VpatchClaim>,
    /// texture claims
    textures: Vec<TextureClaim>,
    /// lowercase language stem (`american`) -> claims
    labels: BTreeMap<String, Vec<LabelClaim>>,
    /// lowercase normalized path under `audio/` (excluding engine_aliases.json) -> rel_path
    audio_files: BTreeMap<String, String>,
    /// `audio/engine_aliases.json` or `engine_aliases.json`
    engine_aliases: Vec<KeyMapClaim>,
    /// `vehicle/boot_storage.json` or `boot_storage.json`
    boot_storage: Vec<KeyMapClaim>,
    /// `*.modshop.json`
    modshop: Vec<ModshopClaim>,
    /// lowercase plugin filename (`foo.asi`) -> rel_path
    plugins: BTreeMap<String, String>,
}

fn is_ignored_doc_file(leaf_lower: &str) -> bool {
    leaf_lower == "readme"
        || leaf_lower.ends_with(".txt")
        || leaf_lower.ends_with(".md")
        || leaf_lower.ends_with(".ini")
        || leaf_lower.starts_with('.')
}

fn is_ignored_stream_doc(leaf_lower: &str) -> bool {
    is_ignored_doc_file(leaf_lower)
}

fn parse_dgtx_key(bytes: &[u8]) -> Option<u64> {
    if bytes.len() >= 0x18 && &bytes[..4] == b"DGTX" {
        let key = u64::from_le_bytes(bytes[0x10..0x18].try_into().ok()?);
        if key != 0 {
            return Some(key);
        }
    }
    None
}

fn parse_vpatch_claim(rel_path: &str, bytes: &[u8]) -> Option<VpatchClaim> {
    let text = std::str::from_utf8(bytes).ok()?;
    let val = serde_json::from_str::<Value>(text).ok()?;
    let obj = val.as_object()?;
    if obj.get("enabled").and_then(Value::as_bool) == Some(false) {
        return None;
    }
    let raw_target = obj.get("target").and_then(Value::as_str)?;
    let target_norm = normalize_virtual_target(raw_target)?;
    let priority = obj.get("priority").and_then(Value::as_i64).unwrap_or(0);
    let mut op_targets = BTreeSet::new();
    if let Some(ops) = obj.get("ops").and_then(Value::as_array) {
        for op in ops {
            let Some(op_obj) = op.as_object() else { continue };
            let kind = op_obj.get("op").and_then(Value::as_str).unwrap_or("");
            let xpath = op_obj
                .get("xpath")
                .and_then(Value::as_str)
                .unwrap_or("")
                .trim();
            if xpath.is_empty() {
                continue;
            }
            let target_sig = match kind {
                "set_attr" | "add_attr" | "scale_attr" => {
                    let attr = op_obj.get("attr").and_then(Value::as_str).unwrap_or("*");
                    format!("{xpath}@{attr}")
                }
                "bitset_set" | "bitset_clear" => {
                    let attr = op_obj.get("attr").and_then(Value::as_str).unwrap_or("*");
                    let bit = op_obj.get("bit").and_then(Value::as_i64).unwrap_or(-1);
                    format!("{xpath}@{attr}#bit{bit}")
                }
                "set_text" => format!("{xpath}#text"),
                "remove_node" => format!("{xpath}#remove"),
                "upsert_item" => {
                    let ka = op_obj.get("key_attr").and_then(Value::as_str).unwrap_or("");
                    let kv = op_obj.get("key").and_then(Value::as_str).unwrap_or("");
                    format!("{xpath}[{ka}={kv}]")
                }
                "append_child" => format!("{xpath}#append"),
                _ => format!("{xpath}#{kind}"),
            };
            op_targets.insert(target_sig);
        }
    }
    Some(VpatchClaim {
        rel_path: rel_path.to_string(),
        target_norm,
        priority,
        op_targets,
        parsed_ok: true,
    })
}

fn parse_flat_json_keys(bytes: &[u8], sub_object: Option<&str>) -> Option<BTreeSet<String>> {
    let text = std::str::from_utf8(bytes).ok()?;
    let val = serde_json::from_str::<Value>(text).ok()?;
    let obj = match sub_object {
        Some(field) => val.get(field)?.as_object()?,
        None => val.as_object()?,
    };
    let mut keys = BTreeSet::new();
    for k in obj.keys() {
        let trimmed = k.trim();
        if !trimmed.is_empty() {
            keys.insert(trimmed.to_ascii_lowercase());
        }
    }
    Some(keys)
}

fn parse_modshop_claim(rel_path: &str, leaf_lower: &str, bytes: &[u8]) -> ModshopClaim {
    let mut manifest_id = None;
    let mut item_keys = BTreeSet::new();
    if let Ok(text) = std::str::from_utf8(bytes) {
        if let Ok(Value::Object(root)) = serde_json::from_str::<Value>(text) {
            if let Some(id) = root.get("id").and_then(Value::as_str).map(str::trim).filter(|s| !s.is_empty()) {
                manifest_id = Some(id.to_ascii_lowercase());
            }
            if let Some(items) = root.get("items").and_then(Value::as_array) {
                for item in items {
                    if let Some(v) = item.get("item").and_then(Value::as_str).map(str::trim).filter(|s| !s.is_empty()) {
                        item_keys.insert(v.to_ascii_lowercase());
                    } else if let Some(n) = item.get("item").and_then(Value::as_u64) {
                        item_keys.insert(format!("0x{n:08x}"));
                    }
                }
            }
            if let Some(parts) = root.get("parts").and_then(Value::as_array) {
                for part in parts {
                    if let Some(v) = part
                        .get("id")
                        .or_else(|| part.get("item"))
                        .and_then(Value::as_str)
                        .map(str::trim)
                        .filter(|s| !s.is_empty())
                    {
                        item_keys.insert(v.to_ascii_lowercase());
                    }
                }
            }
        }
    }
    ModshopClaim {
        rel_path: rel_path.to_string(),
        leaf_lower: leaf_lower.to_string(),
        manifest_id,
        item_keys,
    }
}

fn collect_file_claims(norm_rel: &str, bytes: &[u8], out: &mut PackageClaims) {
    let low = norm_rel.to_ascii_lowercase();
    let leaf_lower = low.rsplit('/').next().unwrap_or(&low);

    if low.starts_with("stream/") {
        if is_ignored_stream_doc(leaf_lower) {
            return;
        }
        let is_addon = low
            .split('/')
            .skip(1)
            .any(|seg| seg == "addon");
        out.stream
            .entry(leaf_lower.to_string())
            .or_default()
            .push(StreamClaim {
                rel_path: norm_rel.to_string(),
                is_addon,
            });
    } else if let Some(rest) = low.strip_prefix("overrides/") {
        if !rest.is_empty() && !is_ignored_doc_file(leaf_lower) {
            out.overrides
                .entry(rest.to_string())
                .or_default()
                .push(norm_rel.to_string());
        }
    } else if low.starts_with("patches/") && low.ends_with(".vpatch.json") {
        if let Some(vp) = parse_vpatch_claim(norm_rel, bytes) {
            out.vpatches.push(vp);
        } else {
            // Only skip if explicitly disabled; if malformed JSON, track by rel_path.
            let explicitly_disabled = std::str::from_utf8(bytes)
                .ok()
                .and_then(|s| serde_json::from_str::<Value>(s).ok())
                .and_then(|v| v.get("enabled").and_then(Value::as_bool))
                == Some(false);
            if !explicitly_disabled {
                out.vpatches.push(VpatchClaim {
                    rel_path: norm_rel.to_string(),
                    target_norm: low.clone(),
                    priority: 0,
                    op_targets: BTreeSet::new(),
                    parsed_ok: false,
                });
            }
        }
    } else if low.starts_with("textures/") {
        if is_ignored_doc_file(leaf_lower) {
            return;
        }
        out.textures.push(TextureClaim {
            rel_path: norm_rel.to_string(),
            dgtx_key: parse_dgtx_key(bytes),
        });
    } else if low.starts_with("labels/") && low.ends_with(".json") {
        let lang = leaf_lower.trim_end_matches(".json").to_string();
        if !lang.is_empty() {
            out.labels.entry(lang).or_default().push(LabelClaim {
                rel_path: norm_rel.to_string(),
                keys: parse_flat_json_keys(bytes, None),
            });
        }
    } else if low == "engine_aliases.json" || low == "audio/engine_aliases.json" {
        out.engine_aliases.push(KeyMapClaim {
            rel_path: norm_rel.to_string(),
            keys: parse_flat_json_keys(bytes, Some("aliases")),
        });
    } else if low == "boot_storage.json" || low == "vehicle/boot_storage.json" {
        out.boot_storage.push(KeyMapClaim {
            rel_path: norm_rel.to_string(),
            keys: parse_flat_json_keys(bytes, Some("models")),
        });
    } else if low.starts_with("audio/") {
        if is_ignored_doc_file(leaf_lower) {
            return;
        }
        out.audio_files.insert(low.clone(), norm_rel.to_string());
        if leaf_lower.ends_with(".awc") || leaf_lower.ends_with(".dat151") {
            out.stream
                .entry(leaf_lower.to_string())
                .or_default()
                .push(StreamClaim {
                    rel_path: norm_rel.to_string(),
                    is_addon: false,
                });
        }
    } else if low.ends_with(".modshop.json") {
        out.modshop
            .push(parse_modshop_claim(norm_rel, leaf_lower, bytes));
    } else if low.starts_with("plugins/") && low.ends_with(".asi") {
        out.plugins
            .insert(leaf_lower.to_string(), norm_rel.to_string());
    }
}

fn read_small_or_header(path: &Path, norm_lower: &str) -> Vec<u8> {
    let Ok(meta) = fs::metadata(path) else {
        return Vec::new();
    };
    let need_json = norm_lower.ends_with(".json");
    if need_json && meta.len() <= MAX_INSPECT_JSON_BYTES {
        return fs::read(path).unwrap_or_default();
    }
    if norm_lower.ends_with(".dgtex") {
        use std::io::Read;
        let Ok(mut f) = fs::File::open(path) else {
            return Vec::new();
        };
        let mut head = vec![0u8; 64.min(meta.len() as usize)];
        let _ = f.read(&mut head);
        return head;
    }
    Vec::new()
}

fn collect_package_dir_claims(
    pkg_root: &Path,
    dir: &Path,
    depth: usize,
    out: &mut PackageClaims,
) {
    if depth > MAX_WALK_DEPTH || is_reparse_point(dir) {
        return;
    }
    let Ok(rd) = fs::read_dir(dir) else {
        return;
    };
    let mut entries: Vec<_> = rd.flatten().map(|e| e.path()).collect();
    entries.sort();
    for path in entries {
        if is_reparse_point(&path) {
            continue;
        }
        let Some(name) = path.file_name().and_then(|s| s.to_str()) else {
            continue;
        };
        if name.starts_with('.') {
            continue;
        }
        if path.is_dir() {
            collect_package_dir_claims(pkg_root, &path, depth + 1, out);
        } else if path.is_file() {
            if name.to_ascii_lowercase().ends_with(".disabled") {
                continue;
            }
            let Ok(rel) = path.strip_prefix(pkg_root) else {
                continue;
            };
            let rel_str = rel.to_string_lossy().replace('\\', "/");
            let Some(norm) = normalize_package_path(&rel_str) else {
                continue;
            };
            let low = norm.to_ascii_lowercase();
            let bytes = read_small_or_header(&path, &low);
            collect_file_claims(&norm, &bytes, out);
        }
    }
}

fn collect_loose_runner_claims(runner_root: &Path, out: &mut PackageClaims) -> usize {
    let mods_dir = runner_root.join("mods");
    if !mods_dir.is_dir() || is_reparse_point(&mods_dir) {
        return 0;
    }
    let mut count = 0usize;
    let Ok(rd) = fs::read_dir(&mods_dir) else {
        return 0;
    };
    let mut top_entries: Vec<_> = rd.flatten().map(|e| e.path()).collect();
    top_entries.sort();
    for entry in top_entries {
        if !entry.is_dir() || is_reparse_point(&entry) {
            continue;
        }
        let Some(name) = entry.file_name().and_then(|s| s.to_str()) else {
            continue;
        };
        if name.starts_with('.') {
            continue;
        }
        let low_name = name.to_ascii_lowercase();
        match low_name.as_str() {
            "stream" => {
                count += walk_loose_subdir(&entry, "stream", 0, out);
            }
            "textures" => {
                count += walk_loose_subdir(&entry, "textures", 0, out);
            }
            "patches" => {
                count += walk_loose_subdir(&entry, "patches", 0, out);
            }
            "modshop" => {
                count += walk_loose_subdir(&entry, "modshop", 0, out);
            }
            _ => {
                // Layer 1 mount overrides (`mods/<mount>/...`) AND legacy `mods/<mod>/patches/*.vpatch.json`.
                count += walk_loose_mount(&mods_dir, &entry, 0, out);
            }
        }
    }
    count
}

fn walk_loose_subdir(dir: &Path, prefix: &str, depth: usize, out: &mut PackageClaims) -> usize {
    if depth > MAX_WALK_DEPTH || is_reparse_point(dir) {
        return 0;
    }
    let Ok(rd) = fs::read_dir(dir) else {
        return 0;
    };
    let mut count = 0usize;
    let mut entries: Vec<_> = rd.flatten().map(|e| e.path()).collect();
    entries.sort();
    for path in entries {
        if is_reparse_point(&path) {
            continue;
        }
        let Some(name) = path.file_name().and_then(|s| s.to_str()) else {
            continue;
        };
        if name.starts_with('.') || name.to_ascii_lowercase().ends_with(".disabled") {
            continue;
        }
        let rel = format!("{prefix}/{name}");
        if path.is_dir() {
            count += walk_loose_subdir(&path, &rel, depth + 1, out);
        } else if path.is_file() {
            if let Some(norm) = normalize_package_path(&rel) {
                let low = norm.to_ascii_lowercase();
                let bytes = read_small_or_header(&path, &low);
                collect_file_claims(&norm, &bytes, out);
                count += 1;
            }
        }
    }
    count
}

fn walk_loose_mount(mods_root: &Path, dir: &Path, depth: usize, out: &mut PackageClaims) -> usize {
    if depth > MAX_WALK_DEPTH || is_reparse_point(dir) {
        return 0;
    }
    let Ok(rd) = fs::read_dir(dir) else {
        return 0;
    };
    let mut count = 0usize;
    let mut entries: Vec<_> = rd.flatten().map(|e| e.path()).collect();
    entries.sort();
    for path in entries {
        if is_reparse_point(&path) {
            continue;
        }
        let Some(name) = path.file_name().and_then(|s| s.to_str()) else {
            continue;
        };
        if name.starts_with('.') || name.to_ascii_lowercase().ends_with(".disabled") {
            continue;
        }
        if path.is_dir() {
            count += walk_loose_mount(mods_root, &path, depth + 1, out);
        } else if path.is_file() {
            let Ok(rel) = path.strip_prefix(mods_root) else {
                continue;
            };
            let rel_str = rel.to_string_lossy().replace('\\', "/");
            let low = rel_str.to_ascii_lowercase();
            // Detect `<mods>/<mod>/patches/*.vpatch.json`
            let mapped = if low.ends_with(".vpatch.json") && low.contains("/patches/") {
                let tail = rel_str.split_once("/patches/").map(|(_, t)| t).unwrap_or(&rel_str);
                format!("patches/{tail}")
            } else {
                format!("overrides/{rel_str}")
            };
            if let Some(norm) = normalize_package_path(&mapped) {
                let norm_low = norm.to_ascii_lowercase();
                let bytes = read_small_or_header(&path, &norm_low);
                collect_file_claims(&norm, &bytes, out);
                count += 1;
            }
        }
    }
    count
}

fn collect_runner_plugin_claims(runner_root: &Path, out: &mut PackageClaims) -> usize {
    let plugins_dir = runner_root.join("plugins");
    if !plugins_dir.is_dir() || is_reparse_point(&plugins_dir) {
        return 0;
    }
    let Ok(rd) = fs::read_dir(&plugins_dir) else {
        return 0;
    };
    let mut count = 0usize;
    for entry in rd.flatten() {
        let path = entry.path();
        if !path.is_file() || is_reparse_point(&path) {
            continue;
        }
        let Some(name) = path.file_name().and_then(|s| s.to_str()) else {
            continue;
        };
        let low = name.to_ascii_lowercase();
        if low.ends_with(".asi") {
            out.plugins.insert(low, format!("plugins/{name}"));
            count += 1;
        }
    }
    count
}

fn read_package_load_order(pkg_dir: &Path) -> Option<i64> {
    let manifest = pkg_dir.join("vise.mod.json");
    if !manifest.is_file() || is_reparse_point(&manifest) {
        return None;
    }
    let raw = fs::read_to_string(manifest).ok()?;
    let val = serde_json::from_str::<Value>(&raw).ok()?;
    val.get("load_order").and_then(Value::as_i64)
}

fn pkg_winner_last(
    staged_id: &str,
    staged_lo: i64,
    other_mod: &str,
    other_lo: Option<i64>,
    other_is_loose: bool,
) -> String {
    if other_is_loose {
        return format!("{other_mod} (loose priority)");
    }
    let o_lo = other_lo.unwrap_or(0);
    if (staged_lo, staged_id.to_ascii_lowercase()) >= (o_lo, other_mod.to_ascii_lowercase()) {
        format!("{staged_id} (staged)")
    } else {
        other_mod.to_string()
    }
}

fn pkg_winner_first(
    staged_id: &str,
    staged_lo: i64,
    other_mod: &str,
    other_lo: Option<i64>,
) -> String {
    let o_lo = other_lo.unwrap_or(0);
    if (staged_lo, staged_id.to_ascii_lowercase()) <= (o_lo, other_mod.to_ascii_lowercase()) {
        format!("{staged_id} (staged)")
    } else {
        other_mod.to_string()
    }
}

fn format_key_preview(keys: &BTreeSet<String>) -> String {
    let shown: Vec<&str> = keys.iter().take(4).map(String::as_str).collect();
    if keys.len() > 4 {
        format!("{} (+{} more)", shown.join(", "), keys.len() - 4)
    } else {
        shown.join(", ")
    }
}

#[allow(clippy::too_many_arguments)]
fn compare_claims(
    staged_id: &str,
    staged_lo: i64,
    staged: &PackageClaims,
    other_mod: &str,
    other_lo: Option<i64>,
    other_is_loose: bool,
    other: &PackageClaims,
    out: &mut Vec<PackageConflictEntry>,
) {
    // 1. stream/
    for (leaf, s_list) in &staged.stream {
        if let Some(o_list) = other.stream.get(leaf) {
            for s in s_list {
                for o in o_list {
                    let winner = if s.is_addon && !o.is_addon {
                        format!("{staged_id} (staged addon/)")
                    } else if o.is_addon && !s.is_addon {
                        format!("{other_mod} (addon/)")
                    } else {
                        pkg_winner_last(staged_id, staged_lo, other_mod, other_lo, other_is_loose)
                    };
                    out.push(PackageConflictEntry {
                        category: "stream".into(),
                        severity: "conflict".into(),
                        staged_path: s.rel_path.clone(),
                        conflict_key: format!("stream/{leaf}"),
                        other_mod: other_mod.into(),
                        other_path: o.rel_path.clone(),
                        other_load_order: other_lo,
                        winner,
                        reason: format!(
                            "Both mods claim RAGE9 streaming asset '{leaf}'."
                        ),
                    });
                }
            }
        }
    }

    // 2. overrides/
    for (vpath, s_paths) in &staged.overrides {
        if let Some(o_paths) = other.overrides.get(vpath) {
            for sp in s_paths {
                for op in o_paths {
                    out.push(PackageConflictEntry {
                        category: "overrides".into(),
                        severity: "conflict".into(),
                        staged_path: sp.clone(),
                        conflict_key: format_virtual_display(vpath),
                        other_mod: other_mod.into(),
                        other_path: op.clone(),
                        other_load_order: other_lo,
                        winner: pkg_winner_last(staged_id, staged_lo, other_mod, other_lo, other_is_loose),
                        reason: format!(
                            "Full virtual-mount override replaces the same file ({}). Prefer a .vpatch.json patch when only editing a few XML fields.",
                            format_virtual_display(vpath)
                        ),
                    });
                }
            }
        }
        // Cross-check staged full override vs installed `.vpatch.json` targeting the same virtual file.
        for ovp in &other.vpatches {
            if ovp.target_norm == *vpath {
                for sp in s_paths {
                    out.push(PackageConflictEntry {
                        category: "patches".into(),
                        severity: "warning".into(),
                        staged_path: sp.clone(),
                        conflict_key: format_virtual_display(vpath),
                        other_mod: other_mod.into(),
                        other_path: ovp.rel_path.clone(),
                        other_load_order: other_lo,
                        winner: format!("{other_mod} (.vpatch.json applies on top)"),
                        reason: format!(
                            "Staged full override serves as base while '{other_mod}' applies .vpatch.json edits to the same target."
                        ),
                    });
                }
            }
        }
    }

    // 3. patches/ (`.vpatch.json` target XML/meta path + op overlap)
    for svp in &staged.vpatches {
        for ovp in &other.vpatches {
            if svp.target_norm == ovp.target_norm {
                let overlap: BTreeSet<String> = svp
                    .op_targets
                    .intersection(&ovp.op_targets)
                    .cloned()
                    .collect();
                let is_hard = !overlap.is_empty() || !svp.parsed_ok || !ovp.parsed_ok;
                let winner = if svp.priority > ovp.priority {
                    format!("{staged_id} (priority {})", svp.priority)
                } else if ovp.priority > svp.priority {
                    format!("{other_mod} (priority {})", ovp.priority)
                } else {
                    pkg_winner_last(staged_id, staged_lo, other_mod, other_lo, other_is_loose)
                };
                let reason = if !overlap.is_empty() {
                    format!(
                        "Both .vpatch.json files modify the same XML target & attribute(s): {}.",
                        format_key_preview(&overlap)
                    )
                } else if !svp.parsed_ok || !ovp.parsed_ok {
                    "Duplicate .vpatch.json path (unparsed JSON).".into()
                } else {
                    format!(
                        "Both .vpatch.json files patch {} on different fields (stackable by priority: staged {} vs {}).",
                        format_virtual_display(&svp.target_norm),
                        svp.priority,
                        ovp.priority
                    )
                };
                out.push(PackageConflictEntry {
                    category: "patches".into(),
                    severity: if is_hard { "conflict" } else { "warning" }.into(),
                    staged_path: svp.rel_path.clone(),
                    conflict_key: format_virtual_display(&svp.target_norm),
                    other_mod: other_mod.into(),
                    other_path: ovp.rel_path.clone(),
                    other_load_order: other_lo,
                    winner,
                    reason,
                });
            }
        }
        // Cross-check staged `.vpatch.json` vs installed full override on the same virtual target.
        if let Some(o_paths) = other.overrides.get(&svp.target_norm) {
            for op in o_paths {
                out.push(PackageConflictEntry {
                    category: "patches".into(),
                    severity: "warning".into(),
                    staged_path: svp.rel_path.clone(),
                    conflict_key: format_virtual_display(&svp.target_norm),
                    other_mod: other_mod.into(),
                    other_path: op.clone(),
                    other_load_order: other_lo,
                    winner: format!("{staged_id} (.vpatch.json applies on top)"),
                    reason: format!(
                        "'{other_mod}' ships a full override for {}; this .vpatch.json will apply on top of that override.",
                        format_virtual_display(&svp.target_norm)
                    ),
                });
            }
        }
    }

    // 4. textures/ (match by 64-bit DGTX key first, then relative path / leaf filename)
    for st in &staged.textures {
        let st_low = st.rel_path.to_ascii_lowercase();
        let st_leaf = st_low.rsplit('/').next().unwrap_or(&st_low);
        for ot in &other.textures {
            let ot_low = ot.rel_path.to_ascii_lowercase();
            let ot_leaf = ot_low.rsplit('/').next().unwrap_or(&ot_low);
            let same_key = st.dgtx_key.is_some() && st.dgtx_key == ot.dgtx_key;
            let same_path = st_low == ot_low;
            let same_dgtex_leaf =
                st_leaf.ends_with(".dgtex") && st_leaf == ot_leaf && st.dgtx_key.is_none() && ot.dgtx_key.is_none();
            if same_key || same_path || same_dgtex_leaf {
                let key_str = match st.dgtx_key {
                    Some(k) if same_key => format!("dgtex:0x{k:016X}"),
                    _ => st_low.clone(),
                };
                let reason = if same_key {
                    format!(
                        "Both .dgtex textures target the same 64-bit texture pool key (0x{:016X}).",
                        st.dgtx_key.unwrap()
                    )
                } else {
                    format!("Both mods ship texture path '{st_low}'.")
                };
                out.push(PackageConflictEntry {
                    category: "textures".into(),
                    severity: "conflict".into(),
                    staged_path: st.rel_path.clone(),
                    conflict_key: key_str,
                    other_mod: other_mod.into(),
                    other_path: ot.rel_path.clone(),
                    other_load_order: other_lo,
                    winner: pkg_winner_last(staged_id, staged_lo, other_mod, other_lo, other_is_loose),
                    reason,
                });
            }
        }
    }

    // 5. labels/ (per-language key overlap)
    for (lang, s_list) in &staged.labels {
        if let Some(o_list) = other.labels.get(lang) {
            for sl in s_list {
                for ol in o_list {
                    match (&sl.keys, &ol.keys) {
                        (Some(sk), Some(ok)) => {
                            let overlap: BTreeSet<String> = sk.intersection(ok).cloned().collect();
                            if !overlap.is_empty() {
                                out.push(PackageConflictEntry {
                                    category: "labels".into(),
                                    severity: "conflict".into(),
                                    staged_path: sl.rel_path.clone(),
                                    conflict_key: format!("labels/{lang}.json"),
                                    other_mod: other_mod.into(),
                                    other_path: ol.rel_path.clone(),
                                    other_load_order: other_lo,
                                    winner: pkg_winner_last(
                                        staged_id,
                                        staged_lo,
                                        other_mod,
                                        other_lo,
                                        other_is_loose,
                                    ),
                                    reason: format!(
                                        "Overlapping text label key(s) in labels/{lang}.json: {}.",
                                        format_key_preview(&overlap)
                                    ),
                                });
                            }
                        }
                        _ => {
                            out.push(PackageConflictEntry {
                                category: "labels".into(),
                                severity: "warning".into(),
                                staged_path: sl.rel_path.clone(),
                                conflict_key: format!("labels/{lang}.json"),
                                other_mod: other_mod.into(),
                                other_path: ol.rel_path.clone(),
                                other_load_order: other_lo,
                                winner: pkg_winner_last(
                                    staged_id,
                                    staged_lo,
                                    other_mod,
                                    other_lo,
                                    other_is_loose,
                                ),
                                reason: format!(
                                    "Both mods ship labels/{lang}.json (unable to parse keys for fine-grained diff)."
                                ),
                            });
                        }
                    }
                }
            }
        }
    }

    // 6. audio/ files
    for (audio_low, sp) in &staged.audio_files {
        if let Some(op) = other.audio_files.get(audio_low) {
            out.push(PackageConflictEntry {
                category: "audio".into(),
                severity: "conflict".into(),
                staged_path: sp.clone(),
                conflict_key: audio_low.clone(),
                other_mod: other_mod.into(),
                other_path: op.clone(),
                other_load_order: other_lo,
                winner: pkg_winner_last(staged_id, staged_lo, other_mod, other_lo, other_is_loose),
                reason: format!("Both mods ship audio asset '{audio_low}'."),
            });
        }
    }

    // 7. engine_aliases.json (first package in (load_order, id) wins per model)
    compare_key_map_claims(
        "engine_aliases",
        "engine_aliases.json",
        staged_id,
        staged_lo,
        &staged.engine_aliases,
        other_mod,
        other_lo,
        &other.engine_aliases,
        out,
    );

    // 8. boot_storage.json (first package in (load_order, id) wins per model)
    compare_key_map_claims(
        "boot_storage",
        "boot_storage.json",
        staged_id,
        staged_lo,
        &staged.boot_storage,
        other_mod,
        other_lo,
        &other.boot_storage,
        out,
    );

    // 9. modshop/ (`.modshop.json` filename, manifest id, or item/part id collisions)
    for sm in &staged.modshop {
        for om in &other.modshop {
            let item_overlap: BTreeSet<String> = sm
                .item_keys
                .intersection(&om.item_keys)
                .cloned()
                .collect();
            let same_id = sm.manifest_id.is_some() && sm.manifest_id == om.manifest_id;
            let same_leaf = sm.leaf_lower == om.leaf_lower;
            if !item_overlap.is_empty() || same_id || same_leaf {
                let (key, reason) = if !item_overlap.is_empty() {
                    (
                        format!("modshop:{}", item_overlap.iter().next().unwrap()),
                        format!(
                            "Both .modshop.json manifests register the same item/part id(s): {}.",
                            format_key_preview(&item_overlap)
                        ),
                    )
                } else if same_id {
                    let mid = sm.manifest_id.as_deref().unwrap_or("");
                    (
                        format!("modshop:id:{mid}"),
                        format!("Both .modshop.json manifests declare duplicate id '{mid}'."),
                    )
                } else {
                    (
                        format!("modshop/{}", sm.leaf_lower),
                        format!("Both mods ship modshop manifest '{}'.", sm.leaf_lower),
                    )
                };
                out.push(PackageConflictEntry {
                    category: "modshop".into(),
                    severity: "conflict".into(),
                    staged_path: sm.rel_path.clone(),
                    conflict_key: key,
                    other_mod: other_mod.into(),
                    other_path: om.rel_path.clone(),
                    other_load_order: other_lo,
                    winner: pkg_winner_last(staged_id, staged_lo, other_mod, other_lo, other_is_loose),
                    reason,
                });
            }
        }
    }

    // 10. plugins/*.asi
    for (asi_low, sp) in &staged.plugins {
        if let Some(op) = other.plugins.get(asi_low) {
            out.push(PackageConflictEntry {
                category: "plugins".into(),
                severity: "conflict".into(),
                staged_path: sp.clone(),
                conflict_key: format!("plugins/{asi_low}"),
                other_mod: other_mod.into(),
                other_path: op.clone(),
                other_load_order: other_lo,
                winner: if other_is_loose {
                    format!("{other_mod} (runner plugin)")
                } else {
                    pkg_winner_last(staged_id, staged_lo, other_mod, other_lo, false)
                },
                reason: format!("Duplicate native ASI plugin '{asi_low}'."),
            });
        }
        // Known DirectStorage hook incompatibility on 1.0.2.1.
        let incompatible = match asi_low.as_str() {
            "texswap.asi" => Some("vise-textures.asi"),
            "vise-textures.asi" => Some("texswap.asi"),
            _ => None,
        };
        if let Some(bad_peer) = incompatible {
            if let Some(op) = other.plugins.get(bad_peer) {
                out.push(PackageConflictEntry {
                    category: "plugins".into(),
                    severity: "conflict".into(),
                    staged_path: sp.clone(),
                    conflict_key: format!("plugins/{asi_low}<>{bad_peer}"),
                    other_mod: other_mod.into(),
                    other_path: op.clone(),
                    other_load_order: other_lo,
                    winner: "Incompatible (disable one)".into(),
                    reason: format!(
                        "'{asi_low}' and '{bad_peer}' both hook DirectStorage on GTA VI 1.0.2.1 and cannot coexist."
                    ),
                });
            }
        }
    }
}

#[allow(clippy::too_many_arguments)]
fn compare_key_map_claims(
    category: &str,
    label: &str,
    staged_id: &str,
    staged_lo: i64,
    staged_list: &[KeyMapClaim],
    other_mod: &str,
    other_lo: Option<i64>,
    other_list: &[KeyMapClaim],
    out: &mut Vec<PackageConflictEntry>,
) {
    for sc in staged_list {
        for oc in other_list {
            match (&sc.keys, &oc.keys) {
                (Some(sk), Some(ok)) => {
                    let overlap: BTreeSet<String> = sk.intersection(ok).cloned().collect();
                    if !overlap.is_empty() {
                        out.push(PackageConflictEntry {
                            category: category.into(),
                            severity: "conflict".into(),
                            staged_path: sc.rel_path.clone(),
                            conflict_key: format!("{category}:{}", overlap.iter().next().unwrap()),
                            other_mod: other_mod.into(),
                            other_path: oc.rel_path.clone(),
                            other_load_order: other_lo,
                            winner: pkg_winner_first(staged_id, staged_lo, other_mod, other_lo),
                            reason: format!(
                                "Both {label} manifests claim the same vehicle model(s): {} (first package in load_order wins).",
                                format_key_preview(&overlap)
                            ),
                        });
                    }
                }
                _ => {
                    out.push(PackageConflictEntry {
                        category: category.into(),
                        severity: "warning".into(),
                        staged_path: sc.rel_path.clone(),
                        conflict_key: label.into(),
                        other_mod: other_mod.into(),
                        other_path: oc.rel_path.clone(),
                        other_load_order: other_lo,
                        winner: pkg_winner_first(staged_id, staged_lo, other_mod, other_lo),
                        reason: format!(
                            "Both mods ship {label} (unable to parse model keys for fine-grained diff)."
                        ),
                    });
                }
            }
        }
    }
}

fn format_virtual_display(vpath: &str) -> String {
    match vpath.split_once('/') {
        Some((mount, rest)) => format!("{mount}:/{rest}"),
        None => vpath.to_string(),
    }
}

fn join_rel(base: &Path, rel: &str) -> std::path::PathBuf {
    let mut path = base.to_path_buf();
    for seg in rel.split('/') {
        if !seg.is_empty() {
            path.push(seg);
        }
    }
    path
}

fn list_package_dirs(runner_root: &Path) -> Vec<(std::path::PathBuf, bool)> {
    let mut out = Vec::new();
    let pkgs = runner_root.join("packages");
    if pkgs.is_dir() && !is_reparse_point(&pkgs) {
        if let Ok(rd) = fs::read_dir(&pkgs) {
            for entry in rd.flatten() {
                let p = entry.path();
                if !p.is_dir() || is_reparse_point(&p) {
                    continue;
                }
                let Some(name) = p.file_name().and_then(|s| s.to_str()) else {
                    continue;
                };
                if name == ".disabled" {
                    if let Ok(dis_rd) = fs::read_dir(&p) {
                        for dis_entry in dis_rd.flatten() {
                            let dp = dis_entry.path();
                            if dp.is_dir() && !is_reparse_point(&dp) {
                                out.push((dp, true));
                            }
                        }
                    }
                    continue;
                }
                if name.starts_with('.') {
                    continue;
                }
                out.push((p, false));
            }
        }
    }
    out
}

fn walk_exact_leaf(root: &Path, leaf_lower: &str, visit: &mut dyn FnMut(bool, bool)) {
    if !root.exists() || is_reparse_point(root) {
        return;
    }
    let disabled_leaf = format!("{leaf_lower}.disabled");
    let mut stack = vec![root.to_path_buf()];
    while let Some(dir) = stack.pop() {
        if is_reparse_point(&dir) {
            continue;
        }
        let Ok(rd) = fs::read_dir(&dir) else {
            continue;
        };
        for entry in rd.flatten() {
            let path = entry.path();
            if is_reparse_point(&path) {
                continue;
            }
            let Some(name) = path.file_name().and_then(|s| s.to_str()) else {
                continue;
            };
            if name.starts_with('.') && name != ".disabled" && path.is_dir() {
                continue;
            }
            if path.is_dir() {
                stack.push(path);
                continue;
            }
            let low = name.to_ascii_lowercase();
            if low != leaf_lower && low != disabled_leaf {
                continue;
            }
            let disabled = path_is_disabled(&path, root);
            let is_addon = path_has_addon(&path, root);
            visit(is_addon, disabled);
        }
    }
}

fn walk(root: &Path, stem: &str, textures: bool, visit: &mut dyn FnMut(Layer, bool)) {
    if !root.exists() || is_reparse_point(root) {
        return;
    }
    let mut stack = vec![root.to_path_buf()];
    while let Some(dir) = stack.pop() {
        if is_reparse_point(&dir) {
            continue;
        }
        let Ok(rd) = fs::read_dir(&dir) else {
            continue;
        };
        for entry in rd.flatten() {
            let path = entry.path();
            if is_reparse_point(&path) {
                continue;
            }
            let Some(name) = path.file_name().and_then(|s| s.to_str()) else {
                continue;
            };
            if name.starts_with('.') && name != ".disabled" && path.is_dir() {
                continue;
            }
            if path.is_dir() {
                stack.push(path);
                continue;
            }
            if !file_matches(&path, stem, textures) {
                continue;
            }
            let disabled = path_is_disabled(&path, root);
            let layer = if textures {
                Layer::Texture
            } else if path_has_addon(&path, root) {
                Layer::Addon
            } else {
                Layer::Stream
            };
            visit(layer, disabled);
        }
    }
}

fn file_matches(path: &Path, stem: &str, textures: bool) -> bool {
    let Some(name) = path.file_name().and_then(|s| s.to_str()) else {
        return false;
    };
    let low = name.to_ascii_lowercase();
    if low.ends_with(".disabled") {
        let stripped = low.trim_end_matches(".disabled");
        return stem_of(stripped, textures) == stem;
    }
    stem_of(&low, textures) == stem
}

fn stem_of(filename: &str, textures: bool) -> &str {
    if textures {
        return filename.strip_suffix(".dgtex").unwrap_or("");
    }
    match filename.rsplit_once('.') {
        Some((stem, ext)) if !ext.is_empty() && ext != "dgtex" => stem,
        _ => "",
    }
}

fn path_is_disabled(path: &Path, root: &Path) -> bool {
    let rel = relative_parts(path, root);
    if rel.iter().any(|p| p == ".disabled") {
        return true;
    }
    path.file_name()
        .and_then(|s| s.to_str())
        .is_some_and(|n| n.to_ascii_lowercase().ends_with(".disabled"))
}

fn path_has_addon(path: &Path, root: &Path) -> bool {
    relative_parts(path, root)
        .iter()
        .any(|p| p.eq_ignore_ascii_case("addon"))
}

fn relative_parts(path: &Path, root: &Path) -> Vec<String> {
    let rel = path.strip_prefix(root).unwrap_or(path);
    rel.components()
        .filter_map(|c| c.as_os_str().to_str().map(|s| s.to_string()))
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;
    use std::io::Write;
    use std::sync::atomic::{AtomicU64, Ordering};

    fn unique_temp(tag: &str) -> std::path::PathBuf {
        static SEQ: AtomicU64 = AtomicU64::new(1);
        let id = SEQ.fetch_add(1, Ordering::Relaxed);
        let root = std::env::temp_dir().join(format!("vise-push-conf-{tag}-{}-{id}", std::process::id()));
        let _ = fs::remove_dir_all(&root);
        fs::create_dir_all(&root).unwrap();
        root
    }

    fn write_file(path: &Path, bytes: &[u8]) {
        fs::create_dir_all(path.parent().unwrap()).unwrap();
        let mut f = fs::File::create(path).unwrap();
        f.write_all(bytes).unwrap();
    }

    fn touch(path: &Path) {
        write_file(path, b"asset\n");
    }

    fn fake_dgtex(key: u64) -> Vec<u8> {
        let mut buf = vec![0u8; 64];
        buf[0..4].copy_from_slice(b"DGTX");
        buf[4..8].copy_from_slice(&2u32.to_le_bytes());
        buf[0x10..0x18].copy_from_slice(&key.to_le_bytes());
        buf
    }

    #[test]
    fn priority_addon_over_stream_over_stock_and_disabled_ignored() {
        let root = unique_temp("legacy");

        assert_eq!(check_conflicts(&root, "adder"), ConflictStatus::Clean);

        touch(&root.join("mods/stream/.disabled/adder.zdr"));
        assert_eq!(check_conflicts(&root, "adder"), ConflictStatus::Removed);

        touch(&root.join("mods/stream/adder.zdr"));
        assert_eq!(check_conflicts(&root, "adder"), ConflictStatus::Modified);

        touch(&root.join("mods/stream/cars/addon/adder.zft"));
        assert_eq!(check_conflicts(&root, "adder"), ConflictStatus::Conflict);

        let _ = fs::remove_dir_all(root.join("mods/stream/adder.zdr"));
        fs::remove_file(root.join("mods/stream/adder.zdr")).unwrap();
        assert_eq!(check_conflicts(&root, "adder"), ConflictStatus::Added);

        touch(&root.join("mods/textures/vehicles/comet.dgtex"));
        assert_eq!(check_conflicts(&root, "comet"), ConflictStatus::Modified);
        // a disabled dgtex does not count
        touch(&root.join("mods/textures/.disabled/bison.dgtex"));
        assert_eq!(check_conflicts(&root, "bison"), ConflictStatus::Removed);
        assert_eq!(check_conflicts(&root, "stock_only"), ConflictStatus::Clean);

        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn rejects_path_traversal_absolute_and_null_bytes() {
        let root = unique_temp("traversal");
        touch(&root.join("mods/stream/adder.zdr"));

        for bad in [
            "",
            "   ",
            "..",
            ".",
            "../adder.zdr",
            "stream/../adder.zdr",
            "stream/./adder.zdr",
            "/stream/adder.zdr",
            r"\stream\adder.zdr",
            r"C:\mods\stream\adder.zdr",
            "stream//adder.zdr",
            "stream/adder.zdr/",
            "stream/adder\0.zdr",
            "stream/adder\n.zdr",
            "common:/data/handling.meta",
        ] {
            assert!(normalize_package_path(bad).is_none(), "expected rejection for {bad:?}");
            assert_eq!(check_conflicts(&root, bad), ConflictStatus::Clean, "bad path {bad:?}");
        }

        let mut staged = BTreeMap::new();
        staged.insert("../escape.zdr".into(), b"bad".to_vec());
        staged.insert("C:\\abs\\file.meta".into(), b"bad".to_vec());
        staged.insert("stream/ok\0null.zdr".into(), b"bad".to_vec());
        let report = analyze_package_conflicts(&root, "test_mod", 0, &staged);
        assert_eq!(report.rejected_paths.len(), 3);
        assert_eq!(report.conflict_count, 0);

        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn full_path_check_conflicts_covers_overrides_patches_labels_audio_modshop_plugins() {
        let root = unique_temp("full-check");

        // Overrides: loose + package => Conflict
        touch(&root.join("mods/common/data/handling.meta"));
        assert_eq!(
            check_conflicts(&root, "overrides/common/data/handling.meta"),
            ConflictStatus::Modified
        );
        touch(&root.join("packages/mod_a/overrides/common/data/handling.meta"));
        assert_eq!(
            check_conflicts(&root, "overrides/common/data/handling.meta"),
            ConflictStatus::Conflict
        );

        // Stream full path with backslash normalization
        touch(&root.join("packages/mod_a/stream/addon/custom_car.zft"));
        assert_eq!(
            check_conflicts(&root, r"stream\cars\custom_car.zft"),
            ConflictStatus::Added
        );

        // Labels, engine_aliases, boot_storage, modshop, plugins
        touch(&root.join("packages/mod_a/labels/american.json"));
        assert_eq!(check_conflicts(&root, "labels/american.json"), ConflictStatus::Modified);

        touch(&root.join("packages/mod_a/audio/engine_aliases.json"));
        assert_eq!(check_conflicts(&root, "engine_aliases.json"), ConflictStatus::Modified);

        touch(&root.join("packages/mod_a/vehicle/boot_storage.json"));
        assert_eq!(check_conflicts(&root, "boot_storage.json"), ConflictStatus::Modified);

        touch(&root.join("packages/mod_a/modshop/kit.modshop.json"));
        assert_eq!(check_conflicts(&root, "modshop/kit.modshop.json"), ConflictStatus::Modified);

        touch(&root.join("plugins/custom_tool.asi"));
        assert_eq!(check_conflicts(&root, "plugins/custom_tool.asi"), ConflictStatus::Modified);
        touch(&root.join("packages/mod_a/plugins/custom_tool.asi"));
        assert_eq!(check_conflicts(&root, "plugins/custom_tool.asi"), ConflictStatus::Conflict);

        // Disabled package yields Removed
        touch(&root.join("packages/.disabled/old_mod/labels/french.json"));
        assert_eq!(check_conflicts(&root, "labels/french.json"), ConflictStatus::Removed);

        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn multi_mod_conflict_engine_detects_all_roots_and_vpatch_targets() {
        let root = unique_temp("multi-mod");

        // Installed package `mod_alpha` (load_order = 10)
        write_file(
            &root.join("packages/mod_alpha/vise.mod.json"),
            br#"{"schema":"vise.mod.v1","id":"mod_alpha","load_order":10}"#,
        );
        write_file(&root.join("packages/mod_alpha/stream/cars/comet.zft"), b"RSC8");
        write_file(
            &root.join("packages/mod_alpha/overrides/common/data/timecycle.xml"),
            b"<xml/>",
        );
        write_file(
            &root.join("packages/mod_alpha/patches/alpha_handling.vpatch.json"),
            br#"{
                "schema": "vise.xml_patch.v1",
                "id": "alpha-handling",
                "target": "common:/data/ai/DefaultVehicleAiHandlingEntry",
                "priority": 100,
                "ops": [
                    { "op": "set_attr", "xpath": "/CHandlingData/fMass", "attr": "value", "value": "1600" }
                ]
            }"#,
        );
        write_file(
            &root.join("packages/mod_alpha/patches/alpha_dlclist.vpatch.json"),
            br#"{
                "schema": "vise.xml_patch.v1",
                "id": "alpha-dlc",
                "target": "common:/data/levels/americas/dlclist.xml",
                "priority": 50,
                "ops": [
                    { "op": "upsert_item", "xpath": "/SExtraTitleUpdateData/dlcExtraTitleUpdate", "key_attr": "dlc", "key": "dlcpacks:/alpha/", "attrs": {"dlc":"dlcpacks:/alpha/"} }
                ]
            }"#,
        );
        write_file(
            &root.join("packages/mod_alpha/patches/disabled.vpatch.json"),
            br#"{
                "schema": "vise.xml_patch.v1",
                "id": "off-patch",
                "target": "common:/data/tune/unused.meta",
                "enabled": false,
                "ops": []
            }"#,
        );
        write_file(
            &root.join("packages/mod_alpha/textures/alpha_badge.dgtex"),
            &fake_dgtex(0x1122334455667788),
        );
        write_file(
            &root.join("packages/mod_alpha/labels/american.json"),
            br#"{"shared_key": "Alpha Name", "alpha_only": "Alpha"}"#,
        );
        write_file(
            &root.join("packages/mod_alpha/audio/v8_idle.opus"),
            b"OggS",
        );
        write_file(
            &root.join("packages/mod_alpha/audio/engine_aliases.json"),
            br#"{"schema":"vise.engine_aliases.v1","aliases":{"subaru_wrx":"sultanrs"}}"#,
        );
        write_file(
            &root.join("packages/mod_alpha/vehicle/boot_storage.json"),
            br#"{"schema":"vise.boot_storage.v1","models":{"subaru_wrx":true}}"#,
        );
        write_file(
            &root.join("packages/mod_alpha/modshop/kit_a.modshop.json"),
            br#"{"schema":"vise.modshop.v1","id":"alpha_kit","items":[{"item":"shared_hood","copy":"0x6f41c811"}]}"#,
        );
        // Runner plugin conflict
        write_file(&root.join("plugins/vise-textures.asi"), b"MZ");
        write_file(&root.join("plugins/my_helper.asi"), b"MZ");

        // Disabled package should be ignored completely
        write_file(
            &root.join("packages/.disabled/disabled_mod/stream/comet.zft"),
            b"RSC8",
        );

        let mut staged = BTreeMap::new();
        staged.insert("stream/pack_b/comet.zft".into(), b"RSC8".to_vec());
        staged.insert(
            "overrides/common/data/timecycle.xml".into(),
            b"<xml2/>".to_vec(),
        );
        // Same target + same xpath/attr => hard conflict
        staged.insert(
            "patches/beta_handling.vpatch.json".into(),
            br#"{
                "schema": "vise.xml_patch.v1",
                "id": "beta-handling",
                "target": "COMMON:\\data\\ai\\DefaultVehicleAiHandlingEntry",
                "priority": 200,
                "ops": [
                    { "op": "set_attr", "xpath": "/CHandlingData/fMass", "attr": "value", "value": "1900" }
                ]
            }"#
            .to_vec(),
        );
        // Same target, different dlc item => stackable warning
        staged.insert(
            "patches/beta_dlclist.vpatch.json".into(),
            br#"{
                "schema": "vise.xml_patch.v1",
                "id": "beta-dlc",
                "target": "common:/data/levels/americas/dlclist.xml",
                "priority": 60,
                "ops": [
                    { "op": "upsert_item", "xpath": "/SExtraTitleUpdateData/dlcExtraTitleUpdate", "key_attr": "dlc", "key": "dlcpacks:/beta/", "attrs": {"dlc":"dlcpacks:/beta/"} }
                ]
            }"#
            .to_vec(),
        );
        // Same 64-bit DGTX key under a different filename!
        staged.insert(
            "textures/different_name.dgtex".into(),
            fake_dgtex(0x1122334455667788),
        );
        staged.insert(
            "labels/american.json".into(),
            br#"{"shared_key": "Beta Name", "beta_only": "Beta"}"#.to_vec(),
        );
        staged.insert("audio/v8_idle.opus".into(), b"OggS".to_vec());
        staged.insert(
            "engine_aliases.json".into(),
            br#"{"schema":"vise.engine_aliases.v1","aliases":{"subaru_wrx":"comet2"}}"#.to_vec(),
        );
        staged.insert(
            "boot_storage.json".into(),
            br#"{"schema":"vise.boot_storage.v1","models":{"subaru_wrx":false}}"#.to_vec(),
        );
        staged.insert(
            "modshop/kit_b.modshop.json".into(),
            br#"{"schema":"vise.modshop.v1","id":"beta_kit","items":[{"item":"shared_hood","copy":"0x6f41c811"}]}"#.to_vec(),
        );
        staged.insert("plugins/my_helper.asi".into(), b"MZ".to_vec());
        staged.insert("plugins/texswap.asi".into(), b"MZ".to_vec());

        let report = analyze_package_conflicts(&root, "mod_beta", 20, &staged);
        assert_eq!(report.scanned_packages, 1);
        assert!(report.rejected_paths.is_empty());

        let has = |cat: &str, sev: &str| {
            report
                .conflicts
                .iter()
                .any(|c| c.category == cat && c.severity == sev)
        };
        assert!(has("stream", "conflict"), "{:?}", report.conflicts);
        assert!(has("overrides", "conflict"), "{:?}", report.conflicts);
        assert!(has("patches", "conflict"), "{:?}", report.conflicts);
        assert!(has("patches", "warning"), "{:?}", report.conflicts);
        assert!(has("textures", "conflict"), "{:?}", report.conflicts);
        assert!(has("labels", "conflict"), "{:?}", report.conflicts);
        assert!(has("audio", "conflict"), "{:?}", report.conflicts);
        assert!(has("engine_aliases", "conflict"), "{:?}", report.conflicts);
        assert!(has("boot_storage", "conflict"), "{:?}", report.conflicts);
        assert!(has("modshop", "conflict"), "{:?}", report.conflicts);
        assert!(
            report
                .conflicts
                .iter()
                .filter(|c| c.category == "plugins" && c.severity == "conflict")
                .count()
                == 2,
            "{:?}",
            report.conflicts
        );
        // Priority 200 beats priority 100 for beta_handling.vpatch.json
        let vp_hard = report
            .conflicts
            .iter()
            .find(|c| c.category == "patches" && c.severity == "conflict")
            .unwrap();
        assert!(vp_hard.winner.contains("mod_beta"));
        // engine_aliases / boot_storage: first package (mod_alpha load_order=10) wins over mod_beta (20)
        let ea = report
            .conflicts
            .iter()
            .find(|c| c.category == "engine_aliases")
            .unwrap();
        assert_eq!(ea.winner, "mod_alpha");

        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn non_overlapping_mods_and_self_upgrade_produce_zero_conflicts() {
        let root = unique_temp("clean-mods");

        // Installed package `mod_alpha` with disjoint keys and files
        write_file(
            &root.join("packages/mod_alpha/vise.mod.json"),
            br#"{"schema":"vise.mod.v1","id":"mod_alpha","load_order":0}"#,
        );
        write_file(&root.join("packages/mod_alpha/stream/alpha_car.zft"), b"RSC8");
        write_file(
            &root.join("packages/mod_alpha/labels/american.json"),
            br#"{"alpha_label": "Alpha"}"#,
        );
        write_file(
            &root.join("packages/mod_alpha/audio/engine_aliases.json"),
            br#"{"schema":"vise.engine_aliases.v1","aliases":{"alpha_car":"comet2"}}"#,
        );
        write_file(
            &root.join("packages/mod_alpha/vehicle/boot_storage.json"),
            br#"{"schema":"vise.boot_storage.v1","models":{"alpha_car":true}}"#,
        );
        write_file(
            &root.join("packages/mod_alpha/textures/a.dgtex"),
            &fake_dgtex(0xAAAABBBBCCCCDDDD),
        );
        // Existing copy of our own package `mod_beta` (self-upgrade should not conflict!)
        write_file(
            &root.join("packages/mod_beta/stream/beta_car.zft"),
            b"RSC8",
        );

        let mut staged = BTreeMap::new();
        staged.insert("stream/beta_car.zft".into(), b"RSC8".to_vec());
        staged.insert(
            "labels/american.json".into(),
            br#"{"beta_label": "Beta"}"#.to_vec(),
        );
        staged.insert(
            "audio/engine_aliases.json".into(),
            br#"{"schema":"vise.engine_aliases.v1","aliases":{"beta_car":"sultanrs"}}"#.to_vec(),
        );
        staged.insert(
            "vehicle/boot_storage.json".into(),
            br#"{"schema":"vise.boot_storage.v1","models":{"beta_car":true}}"#.to_vec(),
        );
        staged.insert(
            "textures/b.dgtex".into(),
            fake_dgtex(0x1111222233334444),
        );

        let report = analyze_package_conflicts(&root, "mod_beta", 0, &staged);
        assert_eq!(report.scanned_packages, 1);
        assert_eq!(report.conflict_count, 0, "{:?}", report.conflicts);
        assert_eq!(report.warning_count, 0, "{:?}", report.conflicts);
        assert!(report.conflicts.is_empty());

        let _ = fs::remove_dir_all(&root);
    }
}
