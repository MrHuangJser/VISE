//! VISE 1.4 mod package authoring, validation, text labels, `.modshop.json`,
//! and VFS override path helpers.
//!
//! All limits and rules match VISE runtime contracts:
//! - `core/include/vise/mod_package.hpp` (512 MiB core / 2 GiB asset tier, 64 KiB manifest, 64 modshop files)
//! - `plugins/luau/src/luau_config.hpp` (512 scripts cap)
//! - `core/src/modshop_tables.cpp` + `docs/modshop-items.md` (`vise.modshop.v1` `parts[]` & `items[]`)
//! - `plugins/vise-vfs/src/package_labels.hpp` (`packages/<id>/labels/<language>.json`)
//! - `plugins/vise-vfs/README.md` & `plugins/vise-textures/README.md`

use std::collections::{BTreeMap, BTreeSet, HashSet};
use std::fs;
use std::path::Path;

use serde::{Deserialize, Serialize};
use serde_json::{Map, Value};
use vise_hash::{joaat32, murmur3_x64_128_low64};
use vise_project::packager::{
    is_asset_tier_path, valid_package_id, MAX_ASSET_BYTES, MAX_ASSET_FILES, MAX_CORE_BYTES,
    MAX_CORE_FILES, MAX_MANIFEST_BYTES, MAX_MODSHOP_FILES, MAX_SCRIPTS,
};

use crate::state::StudioState;
use crate::v3::{self, PackageMeta, StagedChange, StagedChangeDto};

type Result<T> = std::result::Result<T, String>;

pub const MAX_LABELS_FILE_BYTES: usize = 1024 * 1024;
pub const MAX_LABELS_FILES_PER_PACKAGE: usize = 64;
pub const MAX_MERGED_LABELS: usize = 4096;
pub const MAX_LABEL_KEY_BYTES: usize = 128;
pub const MAX_LABEL_VALUE_BYTES: usize = 511;
pub const GAMEUI_LABEL_WARN_BYTES: usize = 255;
pub const MAX_MODSHOP_ITEMS: usize = 64;
pub const MAX_MODSHOP_PARTS: usize = 64;
pub const MAX_MODSHOP_TABS: usize = 32;
pub const MAX_MODSHOP_MODELS_PER_PART: usize = 32;
pub const MAX_MODSHOP_PRICE: i64 = 100_000_000;
pub const MAX_LUAU_SCRIPT_BYTES: usize = 256 * 1024;
pub const MAX_EDITOR_FILE_BYTES: usize = 1024 * 1024;
pub const MAX_TEXTURES_SIDECAR_BYTES: usize = 256 * 1024;
pub const MAX_TEXTURES_SIDECAR_KEYS: usize = 4096;

pub const GTA_LANGUAGES: &[&str] = &[
    "american",
    "french",
    "german",
    "italian",
    "spanish",
    "portuguese",
    "polish",
    "russian",
    "korean",
    "chinese",
    "japanese",
    "mexican",
    "chinesesimp",
];

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct LabelPairInput {
    pub key: String,
    pub text: String,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct LabelEntryCheckDto {
    pub key: String,
    pub hash_hex: String,
    pub text: String,
    pub utf8_bytes: usize,
    pub ok: bool,
    pub warning: Option<String>,
    pub error: Option<String>,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct LabelsValidationDto {
    pub ok: bool,
    pub language: String,
    pub entry_count: usize,
    pub byte_size: usize,
    pub entries: Vec<LabelEntryCheckDto>,
    pub errors: Vec<String>,
    pub warnings: Vec<String>,
    pub formatted_json: String,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ResolvedHashDto {
    pub kind: String,
    pub input: String,
    pub hash_hex: String,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ModshopValidationDto {
    pub ok: bool,
    pub id: String,
    pub schema: String,
    pub tab_count: usize,
    pub item_count: usize,
    pub part_count: usize,
    pub label_count: usize,
    pub resolved_hashes: Vec<ResolvedHashDto>,
    pub errors: Vec<String>,
    pub warnings: Vec<String>,
    pub formatted_json: String,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct OverridePathResolutionDto {
    pub ok: bool,
    pub kind: String,
    pub target_rel_path: String,
    pub runtime_layer: String,
    pub joaat32_hex: String,
    pub murmur64_hex: String,
    pub sidecar_hint: Option<String>,
    pub notes: Vec<String>,
    pub warnings: Vec<String>,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct PackageBudgetDto {
    pub core_bytes: u64,
    pub core_bytes_limit: u64,
    pub core_files: usize,
    pub core_files_limit: usize,
    pub asset_bytes: u64,
    pub asset_bytes_limit: u64,
    pub asset_files: usize,
    pub asset_files_limit: usize,
    pub script_count: usize,
    pub script_limit: usize,
    pub modshop_count: usize,
    pub modshop_limit: usize,
    pub label_file_count: usize,
    pub label_entry_count: usize,
    pub label_entry_limit: usize,
    pub manifest_bytes: usize,
    pub manifest_bytes_limit: usize,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct PackageFindingDto {
    pub severity: String,
    pub category: String,
    pub path: Option<String>,
    pub message: String,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct PackageValidationReportDto {
    pub ok: bool,
    pub package_id: String,
    pub file_count: usize,
    pub budget: PackageBudgetDto,
    pub errors: Vec<PackageFindingDto>,
    pub warnings: Vec<PackageFindingDto>,
    pub manifest_json: String,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct LuauLintFindingDto {
    pub line: usize,
    pub severity: String,
    pub code: String,
    pub message: String,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct StagedScriptEntryDto {
    pub rel_path: String,
    pub name: String,
    pub kind: String,
    pub size_bytes: u64,
    pub line_count: usize,
    pub error_count: usize,
    pub warning_count: usize,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct StagedScriptContentDto {
    pub rel_path: String,
    pub name: String,
    pub kind: String,
    pub content: String,
    pub size_bytes: u64,
    pub line_count: usize,
    pub balanced: bool,
    pub diagnostics: Vec<LuauLintFindingDto>,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ScaffoldPresetResultDto {
    pub preset_kind: String,
    pub mod_id: String,
    pub display_name: String,
    pub manifest_json: String,
    pub staged: Vec<StagedChangeDto>,
    pub summary: String,
}

fn is_windows_device_name(lower: &str) -> bool {
    matches!(lower, "con" | "prn" | "aux" | "nul")
        || (lower.len() == 4
            && (lower.starts_with("com") || lower.starts_with("lpt"))
            && lower.as_bytes()[3].is_ascii_digit()
            && lower.as_bytes()[3] != b'0')
}

pub fn validate_language_stem(raw: &str) -> Result<String> {
    let trimmed = raw.trim().trim_end_matches(".json");
    if trimmed.is_empty() || trimmed.len() > 32 {
        return Err("Language stem must be 1 to 32 ASCII characters (e.g. american, french, russian).".into());
    }
    let lower = trimmed.to_ascii_lowercase();
    let bytes = lower.as_bytes();
    if !bytes[0].is_ascii_alphanumeric() {
        return Err("Language stem must start with an ASCII letter or digit.".into());
    }
    if !bytes
        .iter()
        .all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || matches!(b, b'_' | b'-'))
    {
        return Err("Language stem may only contain ASCII letters, digits, '_' or '-'.".into());
    }
    if is_windows_device_name(&lower) {
        return Err(format!("'{lower}' is a reserved Windows device name."));
    }
    Ok(lower)
}

pub fn parse_label_key(key: &str) -> Result<u32> {
    if key.is_empty() || key.len() > MAX_LABEL_KEY_BYTES {
        return Err(format!("key must be 1 to {MAX_LABEL_KEY_BYTES} characters"));
    }
    if let Some(hex) = key.strip_prefix("0x").or_else(|| key.strip_prefix("0X")) {
        if hex.len() != 8 || !hex.bytes().all(|b| b.is_ascii_hexdigit()) {
            return Err("hex key must be '0x' followed by 8 hex digits".into());
        }
        let value = u32::from_str_radix(hex, 16).map_err(|_| "invalid hex key".to_string())?;
        if value == 0 {
            return Err("hash 0x00000000 is reserved".into());
        }
        return Ok(value);
    }
    if !key.bytes().all(|b| (0x21..0x7f).contains(&b)) {
        return Err("label name must contain only printable ASCII characters without spaces".into());
    }
    let h = joaat32(key);
    if h == 0 {
        return Err("label hashes to reserved 0x00000000".into());
    }
    Ok(h)
}

pub fn validate_label_value(text: &str) -> Result<Option<String>> {
    if text.is_empty() {
        return Err("value must not be empty".into());
    }
    if text.len() > MAX_LABEL_VALUE_BYTES {
        return Err(format!(
            "value is {} UTF-8 bytes (exceeds {MAX_LABEL_VALUE_BYTES}-byte limit)",
            text.len()
        ));
    }
    if text.chars().any(|ch| ch.is_control()) {
        return Err("value must not contain C0, DEL, or C1 control characters".into());
    }
    if text.len() > GAMEUI_LABEL_WARN_BYTES {
        return Ok(Some(format!(
            "{} bytes exceeds 255-byte GameUI fast path; falls back to VISE::_SET_TEXT_LABEL",
            text.len()
        )));
    }
    Ok(None)
}

pub fn validate_labels_json(language: &str, raw_json: &str) -> LabelsValidationDto {
    let mut errors = Vec::new();
    let mut warnings = Vec::new();
    let mut entries = Vec::new();
    let lang = match validate_language_stem(language) {
        Ok(l) => {
            if !GTA_LANGUAGES.contains(&l.as_str()) {
                warnings.push(format!(
                    "'{l}' is not one of the 13 stock GTA language archive names; it will only load if the game reports that language stem."
                ));
            }
            l
        }
        Err(err) => {
            errors.push(err);
            language.trim().to_ascii_lowercase()
        }
    };
    let byte_size = raw_json.len();
    if byte_size > MAX_LABELS_FILE_BYTES {
        errors.push(format!(
            "labels/{lang}.json is {byte_size} bytes (exceeds 1 MiB runtime limit)."
        ));
    }

    let parsed = serde_json::from_str::<Value>(raw_json);
    let mut clean_map = Map::new();
    match parsed {
        Err(err) => {
            errors.push(format!("Malformed JSON: {err}"));
        }
        Ok(Value::Object(obj)) => {
            let mut seen_hashes: BTreeMap<u32, String> = BTreeMap::new();
            for (key, val) in obj {
                let text = match val.as_str() {
                    Some(s) => s.to_string(),
                    None => {
                        errors.push(format!("Key '{key}' must map to a JSON string value."));
                        entries.push(LabelEntryCheckDto {
                            key,
                            hash_hex: String::new(),
                            text: String::new(),
                            utf8_bytes: 0,
                            ok: false,
                            warning: None,
                            error: Some("value must be a string".into()),
                        });
                        continue;
                    }
                };
                let mut entry_err = None;
                let mut entry_warn = None;
                let hash_hex = match parse_label_key(&key) {
                    Ok(h) => {
                        if let Some(prev) = seen_hashes.insert(h, key.clone()) {
                            let msg = format!(
                                "Key '{key}' collides with '{prev}' on JOAAT32 hash 0x{h:08x}; later entry wins."
                            );
                            warnings.push(msg.clone());
                            entry_warn = Some(msg);
                        }
                        format!("0x{h:08x}")
                    }
                    Err(err) => {
                        errors.push(format!("Key '{key}': {err}"));
                        entry_err = Some(err);
                        String::new()
                    }
                };
                match validate_label_value(&text) {
                    Ok(Some(w)) => {
                        warnings.push(format!("Key '{key}': {w}"));
                        if entry_warn.is_none() {
                            entry_warn = Some(w);
                        }
                    }
                    Ok(None) => {}
                    Err(err) => {
                        errors.push(format!("Key '{key}': {err}"));
                        if entry_err.is_none() {
                            entry_err = Some(err);
                        }
                    }
                }
                let ok = entry_err.is_none();
                if ok {
                    clean_map.insert(key.clone(), Value::String(text.clone()));
                }
                entries.push(LabelEntryCheckDto {
                    key,
                    hash_hex,
                    utf8_bytes: text.len(),
                    text,
                    ok,
                    warning: entry_warn,
                    error: entry_err,
                });
            }
            if entries.len() > MAX_MERGED_LABELS {
                warnings.push(format!(
                    "{} entries exceeds the 4,096 merged label runtime cap.",
                    entries.len()
                ));
            }
            if entries.is_empty() {
                warnings.push("Label file has 0 entries.".into());
            }
        }
        Ok(_) => {
            errors.push("Label file must be a flat JSON object (e.g. {\"my_key\": \"My Label\"}).".into());
        }
    }

    let formatted_json = serde_json::to_string_pretty(&Value::Object(clean_map))
        .map(|s| s + "\n")
        .unwrap_or_else(|_| "{}\n".into());

    LabelsValidationDto {
        ok: errors.is_empty(),
        language: lang,
        entry_count: entries.len(),
        byte_size,
        entries,
        errors,
        warnings,
        formatted_json,
    }
}

fn parse_modshop_u32(val: &Value) -> Result<u32> {
    match val {
        Value::String(s) => {
            let trimmed = s.trim();
            if trimmed.is_empty() {
                return Err("empty identifier".into());
            }
            if let Some(hex) = trimmed.strip_prefix("0x").or_else(|| trimmed.strip_prefix("0X")) {
                if hex.is_empty() || hex.len() > 8 || !hex.bytes().all(|b| b.is_ascii_hexdigit()) {
                    return Err(format!("'{trimmed}' must be 0x + 1..8 hex digits"));
                }
                let n = u32::from_str_radix(hex, 16).map_err(|_| "invalid hex u32".to_string())?;
                if n == 0 {
                    return Err("zero hash is not allowed".into());
                }
                Ok(n)
            } else {
                let h = joaat32(trimmed);
                if h == 0 {
                    return Err(format!("'{trimmed}' hashes to 0x00000000"));
                }
                Ok(h)
            }
        }
        Value::Number(num) => {
            let n = num
                .as_i64()
                .ok_or_else(|| "must be an integer or string".to_string())?;
            if n <= 0 || n > u32::MAX as i64 {
                return Err("integer hash must be in 1..=4294967295".into());
            }
            Ok(n as u32)
        }
        _ => Err("must be a name string, 0x hex string, or positive integer".into()),
    }
}

fn parse_modshop_i64(val: &Value) -> Option<i64> {
    val.as_i64()
}

fn parse_modshop_f64(val: &Value) -> Option<f64> {
    val.as_f64().filter(|v| v.is_finite())
}

pub fn validate_modshop_json(raw_json: &str) -> ModshopValidationDto {
    let mut errors = Vec::new();
    let warnings = Vec::new();
    let mut resolved_hashes = Vec::new();
    let mut id = String::new();
    let mut schema = String::new();
    let mut tab_count = 0usize;
    let mut item_count = 0usize;
    let mut part_count = 0usize;
    let mut label_count = 0usize;

    let parsed = match serde_json::from_str::<Value>(raw_json) {
        Ok(v) => v,
        Err(err) => {
            return ModshopValidationDto {
                ok: false,
                id,
                schema,
                tab_count: 0,
                item_count: 0,
                part_count: 0,
                label_count: 0,
                resolved_hashes,
                errors: vec![format!("Malformed JSON: {err}")],
                warnings,
                formatted_json: String::new(),
            };
        }
    };
    let formatted_json = serde_json::to_string_pretty(&parsed)
        .map(|s| s + "\n")
        .unwrap_or_default();
    let Some(root) = parsed.as_object() else {
        errors.push("Root must be a JSON object.".into());
        return ModshopValidationDto {
            ok: false,
            id,
            schema,
            tab_count: 0,
            item_count: 0,
            part_count: 0,
            label_count: 0,
            resolved_hashes,
            errors,
            warnings,
            formatted_json,
        };
    };

    // schema / version
    let mut has_schema = false;
    let mut has_version = false;
    if let Some(s) = root.get("schema") {
        match s.as_str() {
            Some("vise.modshop.v1") => {
                schema = "vise.modshop.v1".into();
                has_schema = true;
            }
            _ => errors.push("Unsupported 'schema' (expected \"vise.modshop.v1\").".into()),
        }
    }
    if let Some(v) = root.get("version") {
        if parse_modshop_i64(v) == Some(1) {
            has_version = true;
            if schema.is_empty() {
                schema = "version:1".into();
            }
        } else {
            errors.push("Unsupported 'version' (expected integer 1).".into());
        }
    }
    if !has_schema && !has_version {
        errors.push("Missing 'schema' (\"vise.modshop.v1\") or 'version' (1).".into());
    }

    // id
    if let Some(id_val) = root.get("id") {
        match id_val.as_str() {
            Some(s) => {
                id = s.to_string();
                if let Err(err) = valid_package_id(s) {
                    errors.push(format!("Invalid modshop id '{s}': {err}"));
                }
            }
            None => errors.push("'id' must be a string.".into()),
        }
    } else if !has_version {
        errors.push("Missing required 'id'.".into());
    } else {
        id = "modshop".into();
    }

    // load_order
    if let Some(lo) = root.get("load_order") {
        match parse_modshop_i64(lo) {
            Some(n) if (-1_000_000..=1_000_000).contains(&n) => {}
            _ => errors.push("'load_order' must be an integer in -1000000..=1000000.".into()),
        }
    }

    // tabs[]
    let mut declared_tabs = HashSet::new();
    if let Some(tabs_val) = root.get("tabs") {
        if let Some(arr) = tabs_val.as_array() {
            tab_count = arr.len();
            if arr.len() > MAX_MODSHOP_TABS {
                errors.push(format!("'tabs' exceeds cap of {MAX_MODSHOP_TABS} entries."));
            }
            for (i, tab) in arr.iter().enumerate() {
                let Some(obj) = tab.as_object() else {
                    errors.push(format!("tabs[{i}] must be an object."));
                    continue;
                };
                match obj.get("id").and_then(Value::as_str) {
                    Some(tid) if !tid.is_empty() && tid.len() <= 64 => {
                        if !declared_tabs.insert(tid.to_string()) {
                            errors.push(format!("Duplicate tab id '{tid}'."));
                        } else {
                            resolved_hashes.push(ResolvedHashDto {
                                kind: "tab".into(),
                                input: tid.into(),
                                hash_hex: format!("0x{:08x}", joaat32(tid)),
                            });
                        }
                    }
                    _ => errors.push(format!("tabs[{i}].id must be a 1..64 byte string.")),
                }
                if let Some(lbl) = obj.get("label") {
                    if !lbl.as_str().is_some_and(|s| !s.is_empty() && s.len() <= 64) {
                        errors.push(format!("tabs[{i}].label must be a 1..64 byte string."));
                    }
                }
            }
        } else {
            errors.push("'tabs' must be an array.".into());
        }
    }

    // labels[]
    if let Some(labels_val) = root.get("labels") {
        if let Some(arr) = labels_val.as_array() {
            label_count = arr.len();
            for (i, entry) in arr.iter().enumerate() {
                let Some(obj) = entry.as_object() else {
                    errors.push(format!("labels[{i}] must be an object."));
                    continue;
                };
                let lid = obj.get("id").and_then(Value::as_str);
                let ltxt = obj.get("text").and_then(Value::as_str);
                if !lid.is_some_and(|s| !s.is_empty())
                    || !ltxt.is_some_and(|s| !s.is_empty() && s.len() <= MAX_LABEL_VALUE_BYTES)
                {
                    errors.push(format!(
                        "labels[{i}] requires non-empty string 'id' and 'text' (<= 511 bytes)."
                    ));
                }
            }
        } else {
            errors.push("'labels' must be an array.".into());
        }
    }

    // items[] (VISE 1.4 catalogue item clones)
    let mut seen_item_hashes = HashSet::new();
    if let Some(items_val) = root.get("items") {
        if let Some(arr) = items_val.as_array() {
            item_count = arr.len();
            if arr.is_empty() {
                errors.push("'items' must be a non-empty array when present.".into());
            }
            if arr.len() > MAX_MODSHOP_ITEMS {
                errors.push(format!("'items' exceeds cap of {MAX_MODSHOP_ITEMS} entries."));
            }
            for (i, item_val) in arr.iter().enumerate() {
                let Some(obj) = item_val.as_object() else {
                    errors.push(format!("items[{i}] must be an object."));
                    continue;
                };
                let item_hash = match obj.get("item").map(parse_modshop_u32) {
                    Some(Ok(h)) => Some(h),
                    Some(Err(e)) => {
                        errors.push(format!("items[{i}].item: {e}"));
                        None
                    }
                    None => {
                        errors.push(format!("items[{i}].item is required."));
                        None
                    }
                };
                let copy_hash = match obj.get("copy").map(parse_modshop_u32) {
                    Some(Ok(h)) => Some(h),
                    Some(Err(e)) => {
                        errors.push(format!("items[{i}].copy: {e}"));
                        None
                    }
                    None => {
                        errors.push(format!("items[{i}].copy is required."));
                        None
                    }
                };
                let prices_hash = match obj.get("prices").map(parse_modshop_u32) {
                    Some(Ok(h)) => Some(h),
                    Some(Err(e)) => {
                        errors.push(format!("items[{i}].prices: {e}"));
                        None
                    }
                    None => None,
                };
                if let Some(kn) = obj.get("kit") {
                    if let Err(e) = parse_modshop_u32(kn) {
                        errors.push(format!("items[{i}].kit: {e}"));
                    }
                }
                if let Some(pn) = obj.get("price") {
                    match parse_modshop_i64(pn) {
                        Some(p) if (0..=MAX_MODSHOP_PRICE).contains(&p) => {}
                        _ => errors.push(format!("items[{i}].price must be an integer in 0..=100000000.")),
                    }
                }
                if let Some(ih) = item_hash {
                    if copy_hash == Some(ih) || prices_hash == Some(ih) {
                        errors.push(format!(
                            "items[{i}].item must differ from its 'copy' and 'prices' templates."
                        ));
                    }
                    if !seen_item_hashes.insert(ih) {
                        errors.push(format!(
                            "items[{i}] has duplicate item hash 0x{ih:08x} inside manifest."
                        ));
                    } else {
                        resolved_hashes.push(ResolvedHashDto {
                            kind: "item".into(),
                            input: obj
                                .get("item")
                                .and_then(Value::as_str)
                                .map(str::to_string)
                                .unwrap_or_else(|| format!("0x{ih:08x}")),
                            hash_hex: format!("0x{ih:08x}"),
                        });
                    }
                }
            }
        } else {
            errors.push("'items' must be an array.".into());
        }
    }

    // parts[]
    match root.get("parts") {
        None if item_count > 0 => {}
        None => errors.push("Missing required 'parts' array (or provide top-level 'items').".into()),
        Some(parts_val) => {
            if let Some(arr) = parts_val.as_array() {
                part_count = arr.len();
                if arr.is_empty() {
                    errors.push("'parts' array must not be empty.".into());
                }
                if arr.len() > MAX_MODSHOP_PARTS {
                    errors.push(format!("'parts' exceeds cap of {MAX_MODSHOP_PARTS} entries."));
                }
                let mut seen_id_grade = HashSet::new();
                let mut seen_metal_ids = HashSet::new();
                for (i, pval) in arr.iter().enumerate() {
                    let Some(obj) = pval.as_object() else {
                        errors.push(format!("parts[{i}] must be an object."));
                        continue;
                    };
                    let mut pid = String::new();
                    let mut grade = String::new();
                    if let Some(n) = obj.get("id") {
                        match n.as_str() {
                            Some(s) if !s.is_empty() && s.len() <= 64 => pid = s.to_string(),
                            _ => errors.push(format!("parts[{i}].id must be a 1..64 byte string.")),
                        }
                    }
                    if let Some(n) = obj.get("grade") {
                        match n.as_str() {
                            Some(s) if !s.is_empty() && s.len() <= 64 => grade = s.to_string(),
                            _ => errors.push(format!("parts[{i}].grade must be a 1..64 byte string.")),
                        }
                    }
                    if let Some(n) = obj.get("tab") {
                        match n.as_str() {
                            Some(s) if !s.is_empty() => {
                                if !declared_tabs.is_empty() && !declared_tabs.contains(s) {
                                    errors.push(format!(
                                        "parts[{i}].tab '{s}' does not match any declared tab in 'tabs'."
                                    ));
                                }
                            }
                            _ => errors.push(format!("parts[{i}].tab must be a non-empty string.")),
                        }
                    }
                    if let Some(n) = obj.get("label") {
                        if !n.as_str().is_some_and(|s| s.len() <= 255) {
                            errors.push(format!("parts[{i}].label must be a string <= 255 bytes."));
                        }
                    }
                    let mut item_hash = 0u32;
                    if let Some(n) = obj.get("item").or_else(|| obj.get("template_item")) {
                        match parse_modshop_u32(n) {
                            Ok(h) => {
                                item_hash = h;
                                if pid.is_empty() {
                                    if let Some(s) = n.as_str() {
                                        pid = s.to_string();
                                    }
                                }
                            }
                            Err(e) => errors.push(format!("parts[{i}].item: {e}")),
                        }
                    }
                    let mut part_hash = 0u32;
                    if let Some(n) = obj.get("part").or_else(|| obj.get("template_part")) {
                        match parse_modshop_u32(n) {
                            Ok(h) => part_hash = h,
                            Err(e) => errors.push(format!("parts[{i}].part: {e}")),
                        }
                    }
                    for key in ["slot", "list", "category", "fits", "name", "about", "offer_group", "offer_anchor"] {
                        if let Some(n) = obj.get(key) {
                            if let Err(e) = parse_modshop_u32(n) {
                                errors.push(format!("parts[{i}].{key}: {e}"));
                            }
                        }
                    }
                    if pid.is_empty() && item_hash == 0 && part_hash == 0 {
                        errors.push(format!("parts[{i}] requires 'id' or 'item'."));
                    }
                    if !pid.is_empty() {
                        if !seen_id_grade.insert((pid.clone(), grade.clone())) {
                            errors.push(format!("Duplicate part id/grade '{pid}'."));
                        }
                        if item_hash == 0 {
                            let synth = if grade.is_empty() {
                                pid.clone()
                            } else {
                                format!("{pid}:{grade}")
                            };
                            item_hash = joaat32(&synth);
                        }
                    }
                    if item_hash != 0 {
                        if !seen_item_hashes.insert(item_hash) {
                            errors.push(format!(
                                "parts[{i}] collides on item hash 0x{item_hash:08x} with another item or part."
                            ));
                        } else {
                            resolved_hashes.push(ResolvedHashDto {
                                kind: "part".into(),
                                input: if pid.is_empty() {
                                    format!("0x{item_hash:08x}")
                                } else {
                                    pid.clone()
                                },
                                hash_hex: format!("0x{item_hash:08x}"),
                            });
                        }
                    }
                    if let Some(n) = obj.get("price") {
                        match parse_modshop_i64(n) {
                            Some(p) if (0..=MAX_MODSHOP_PRICE).contains(&p) => {}
                            _ => errors.push(format!("parts[{i}].price must be an integer in 0..=100000000.")),
                        }
                    }
                    if let Some(n) = obj.get("strength") {
                        if !parse_modshop_f64(n).is_some_and(|s| s > 0.0 && s <= 10.0) {
                            errors.push(format!("parts[{i}].strength must be in (0, 10]."));
                        }
                    }
                    if let Some(n) = obj.get("share") {
                        if !parse_modshop_f64(n).is_some_and(|s| s > 0.0 && s <= 1.0) {
                            errors.push(format!("parts[{i}].share must be in (0, 1]."));
                        }
                    }
                    if let Some(n) = obj.get("coverage") {
                        if !parse_modshop_f64(n).is_some_and(|c| (0.0..=1.0).contains(&c)) {
                            errors.push(format!("parts[{i}].coverage must be in [0, 1]."));
                        }
                    }
                    if let Some(n) = obj.get("dent_scale") {
                        if !parse_modshop_f64(n).is_some_and(|d| (0.0..=4.0).contains(&d)) {
                            errors.push(format!("parts[{i}].dent_scale must be in [0, 4]."));
                        }
                    }
                    if let Some(n) = obj.get("offer_after") {
                        if !matches!(parse_modshop_i64(n), Some(0 | 1)) {
                            errors.push(format!("parts[{i}].offer_after must be 0 or 1."));
                        }
                    }
                    for bkey in ["stock", "replace"] {
                        if let Some(n) = obj.get(bkey) {
                            if !n.is_boolean() {
                                errors.push(format!("parts[{i}].{bkey} must be a boolean."));
                            }
                        }
                    }
                    for mkey in ["allow_models", "deny_models"] {
                        if let Some(n) = obj.get(mkey) {
                            match n.as_array() {
                                Some(list) => {
                                    if list.len() > MAX_MODSHOP_MODELS_PER_PART {
                                        errors.push(format!(
                                            "parts[{i}].{mkey} exceeds {MAX_MODSHOP_MODELS_PER_PART} entries."
                                        ));
                                    }
                                    for m in list {
                                        if let Err(e) = parse_modshop_u32(m) {
                                            errors.push(format!("parts[{i}].{mkey}: {e}"));
                                        }
                                    }
                                }
                                None => errors.push(format!("parts[{i}].{mkey} must be an array.")),
                            }
                        }
                    }
                    if let Some(metals) = obj.get("metals") {
                        match metals.as_array() {
                            Some(list) => {
                                for (mi, mval) in list.iter().enumerate() {
                                    let Some(mobj) = mval.as_object() else {
                                        errors.push(format!("parts[{i}].metals[{mi}] must be an object."));
                                        continue;
                                    };
                                    match mobj.get("id").map(parse_modshop_u32) {
                                        Some(Ok(mh)) => {
                                            if !seen_metal_ids.insert(mh) {
                                                errors.push(format!(
                                                    "Duplicate metal box id 0x{mh:08x} in manifest."
                                                ));
                                            }
                                        }
                                        _ => errors.push(format!(
                                            "parts[{i}].metals[{mi}] requires a valid 'id'."
                                        )),
                                    }
                                    if let Some(st) = mobj.get("strength") {
                                        if !parse_modshop_f64(st).is_some_and(|s| s > 0.0 && s <= 10.0) {
                                            errors.push(format!(
                                                "parts[{i}].metals[{mi}].strength must be in (0, 10]."
                                            ));
                                        }
                                    }
                                }
                            }
                            None => errors.push(format!("parts[{i}].metals must be an array.")),
                        }
                    }
                }
            } else {
                errors.push("'parts' must be an array.".into());
            }
        }
    }

    ModshopValidationDto {
        ok: errors.is_empty(),
        id,
        schema,
        tab_count,
        item_count,
        part_count,
        label_count,
        resolved_hashes,
        errors,
        warnings,
        formatted_json,
    }
}

pub fn resolve_override_path(kind: &str, raw_input: &str, is_addon: bool) -> OverridePathResolutionDto {
    let trimmed = raw_input.trim();
    let normalized = trimmed.replace('\\', "/");
    let stem = normalized
        .rsplit('/')
        .next()
        .unwrap_or(&normalized)
        .rsplit_once('.')
        .map_or(normalized.rsplit('/').next().unwrap_or(&normalized), |(s, _)| s);
    let joaat_hex = format!("0x{:08x}", joaat32(stem));
    let mm3_hex = format!("0x{:016x}", murmur3_x64_128_low64(&stem.to_ascii_lowercase()));

    let mut notes = Vec::new();
    let mut warnings = Vec::new();
    let mut sidecar_hint = None;

    if trimmed.is_empty() {
        return OverridePathResolutionDto {
            ok: false,
            kind: kind.into(),
            target_rel_path: String::new(),
            runtime_layer: String::new(),
            joaat32_hex: joaat_hex,
            murmur64_hex: mm3_hex,
            sidecar_hint: None,
            notes,
            warnings: vec!["Enter an asset name, hex key, or game virtual path.".into()],
        };
    }

    let (target_rel_path, runtime_layer) = match kind.to_ascii_lowercase().as_str() {
        "texture" | "dgtex" => {
            let key_clean = stem.trim_start_matches("0x").trim_start_matches("0X");
            let is_hex64 = key_clean.len() == 16 && key_clean.bytes().all(|b| b.is_ascii_hexdigit());
            let file_stem = if is_hex64 {
                key_clean.to_ascii_uppercase()
            } else {
                stem.to_ascii_lowercase()
            };
            notes.push("vise-textures loads .dgtex files recursively from packages/<id>/textures/ without touching stock .ttpf pools.".into());
            if is_addon {
                notes.push("ACTION_ADD textures must have a key strictly greater than the target .ttpf pool's last key and match the pool shard mask.".into());
            } else {
                notes.push("ACTION_REPLACE keeps the stock texture's pool index and references.".into());
            }
            (format!("textures/{file_stem}.dgtex"), "vise-textures (DirectStorage / Pool File View)".into())
        }
        "audio" => {
            let leaf = normalized.rsplit('/').next().unwrap_or(&normalized);
            let ext = leaf.rsplit_once('.').map(|(_, e)| e.to_ascii_lowercase()).unwrap_or_default();
            if normalized.contains(":/") || normalized.contains('/') {
                let cleaned = normalized
                    .replace(":/", "/")
                    .trim_start_matches('/')
                    .to_string();
                let path = if cleaned.starts_with("overrides/") {
                    cleaned
                } else if cleaned.starts_with("x64/") || cleaned.starts_with("common/") || cleaned.starts_with("platform/") || cleaned.starts_with("update/") {
                    format!("overrides/{cleaned}")
                } else {
                    format!("overrides/x64/audio/sfx/{cleaned}")
                };
                notes.push("Whole-file mount overrides live under packages/<id>/overrides/<mount>/<subpath>.".into());
                notes.push("For patching a few bytes inside a large audio archive like x64/audio/sfx/RESIDENT.rpf without conflicting with other mods, prefer packages/<id>/ranges/ranges.json.".into());
                (path, "vise-vfs Layer 1 (Virtual Mount Override)".into())
            } else if matches!(ext.as_str(), "awc" | "rel" | "dat" | "nametable") {
                notes.push("Audio banks and metadata can be overridden via overrides/x64/audio/... or targeted byte ranges in ranges/ranges.json.".into());
                (
                    format!("overrides/x64/audio/sfx/{leaf}"),
                    "vise-vfs Layer 1 (Audio Virtual Mount Override)".into(),
                )
            } else {
                let filename = if ext.is_empty() {
                    format!("{leaf}.awc")
                } else {
                    leaf.to_string()
                };
                notes.push("Defaults to x64/audio/sfx/ mount path; include a mount prefix like common:/data/... for custom mounts.".into());
                (
                    format!("overrides/x64/audio/sfx/{filename}"),
                    "vise-vfs Layer 1 (Audio Virtual Mount Override)".into(),
                )
            }
        }
        "mount" | "override" | "vfs" => {
            let cleaned = normalized
                .replace(":/", "/")
                .trim_start_matches('/')
                .to_string();
            let path = if cleaned.starts_with("overrides/") {
                cleaned
            } else if cleaned.contains('/') {
                format!("overrides/{cleaned}")
            } else {
                warnings.push("Virtual mount overrides need a mount prefix (e.g. common/data/handling.meta). Defaulted to overrides/common/data/.".into());
                format!("overrides/common/data/{cleaned}")
            };
            notes.push("Overrides RAGE virtual mounts (common:/, platform:/, update:/, g:/) case-insensitively with zero .rpf repacking.".into());
            (path, "vise-vfs Layer 1 (Virtual Mount Override)".into())
        }
        "range" | "ranges" => {
            let cleaned = normalized
                .replace(":/", "/")
                .trim_start_matches('/')
                .to_string();
            if cleaned.to_ascii_lowercase().ends_with(".ttpf") {
                warnings.push("Byte ranges cannot target .ttpf texture pools (those belong to vise-textures).".into());
            }
            notes.push(format!(
                "Add a range entry in packages/<id>/ranges/ranges.json with \"file\": \"{cleaned}\" and a patch .bin file (1 B to 64 MiB, 512 MiB total budget)."
            ));
            ("ranges/ranges.json".into(), "vise-vfs Byte Ranges (Stackable Binary Patch)".into())
        }
        _ => {
            // stream / model / anim
            let leaf = normalized.rsplit('/').next().unwrap_or(&normalized);
            let ext = leaf.rsplit_once('.').map(|(_, e)| e.to_ascii_lowercase()).unwrap_or_default();
            let filename = if ext.is_empty() {
                warnings.push("No file extension provided; defaulted to .zdr (use .zft for vehicles, .ztd for texture dicts, .zcd/.mrf for animations).".into());
                format!("{leaf}.zdr")
            } else {
                leaf.to_string()
            };
            let is_model = matches!(ext.as_str(), "" | "zdr" | "zft" | "zdd");
            let dest = if is_addon {
                if is_model {
                    sidecar_hint = Some(format!(
                        "stream/addon/{filename}.like  (or .needs for extra 64-bit texture keys)"
                    ));
                    notes.push("New add-on models have no stock texture list; pair with a <file>.like donor sidecar or <file>.needs texture key list.".into());
                }
                format!("stream/addon/{filename}")
            } else {
                notes.push("Replaces the stock streaming entry directly via RawStreamer (collection 0) with zero .rpf copying.".into());
                if matches!(ext.as_str(), "zmap" | "zbn") {
                    notes.push("Map/bounds (.zmap/.zbn) replacements apply at archive mount (restart runner after editing).".into());
                }
                format!("stream/{filename}")
            };
            (dest, "vise-vfs Layer 2 (Single-File Streaming Override / Add-on)".into())
        }
    };

    if target_rel_path.len() > 250 {
        warnings.push(format!(
            "Target path is {} bytes (vise-vfs rejects stream/range paths over 250 bytes).",
            target_rel_path.len()
        ));
    }

    OverridePathResolutionDto {
        ok: true,
        kind: kind.into(),
        target_rel_path,
        runtime_layer,
        joaat32_hex: joaat_hex,
        murmur64_hex: mm3_hex,
        sidecar_hint,
        notes,
        warnings,
    }
}

fn finding(severity: &str, category: &str, path: Option<&str>, message: impl Into<String>) -> PackageFindingDto {
    PackageFindingDto {
        severity: severity.into(),
        category: category.into(),
        path: path.map(str::to_string),
        message: message.into(),
    }
}

fn validate_textures_sidecar_text(rel: &str, bytes: &[u8], file_size: u64, errors: &mut Vec<PackageFindingDto>, warnings: &mut Vec<PackageFindingDto>) {
    if file_size > MAX_TEXTURES_SIDECAR_BYTES as u64 {
        errors.push(finding(
            "error",
            "vfs",
            Some(rel),
            format!(".textures sidecar is {file_size} bytes (exceeds 256 KiB runtime cap)."),
        ));
        return;
    }
    let Ok(text) = std::str::from_utf8(bytes) else {
        errors.push(finding("error", "vfs", Some(rel), ".textures sidecar is not valid UTF-8."));
        return;
    };
    let mut seen = HashSet::new();
    let mut repeats = 0usize;
    for (idx, raw_line) in text.lines().enumerate() {
        let line_no = idx + 1;
        let mut line = raw_line;
        if line_no == 1 {
            line = line.strip_prefix('\u{FEFF}').unwrap_or(line);
        }
        if let Some((before, _)) = line.split_once('#') {
            line = before;
        }
        let trimmed = line.trim();
        if trimmed.is_empty() {
            continue;
        }
        let hex = trimmed
            .strip_prefix("0x")
            .or_else(|| trimmed.strip_prefix("0X"))
            .unwrap_or(trimmed);
        if hex.is_empty() || hex.len() > 16 || !hex.bytes().all(|b| b.is_ascii_hexdigit()) {
            errors.push(finding(
                "error",
                "vfs",
                Some(rel),
                format!("Line {line_no}: '{trimmed}' is not a valid 64-bit hex texture key."),
            ));
            return;
        }
        let val = u64::from_str_radix(hex, 16).unwrap_or(0);
        if val == 0 {
            errors.push(finding(
                "error",
                "vfs",
                Some(rel),
                format!("Line {line_no}: texture key 0x0 is reserved and rejected by vise-vfs."),
            ));
            return;
        }
        if !seen.insert(val) {
            repeats += 1;
            continue;
        }
        if seen.len() > MAX_TEXTURES_SIDECAR_KEYS {
            errors.push(finding(
                "error",
                "vfs",
                Some(rel),
                format!(".textures sidecar exceeds {MAX_TEXTURES_SIDECAR_KEYS} unique keys."),
            ));
            return;
        }
    }
    if seen.is_empty() {
        errors.push(finding(
            "error",
            "vfs",
            Some(rel),
            ".textures sidecar contains 0 texture keys (empty sidecars are rejected by vise-vfs).",
        ));
    } else if repeats > 0 {
        warnings.push(finding(
            "warning",
            "vfs",
            Some(rel),
            format!(".textures sidecar lists {repeats} duplicate key(s); duplicates are ignored at load."),
        ));
    }
}

fn validate_vpatch_json_text(rel: &str, bytes: &[u8], errors: &mut Vec<PackageFindingDto>, warnings: &mut Vec<PackageFindingDto>) {
    let Ok(text) = std::str::from_utf8(bytes) else {
        errors.push(finding("error", "vpatch", Some(rel), ".vpatch.json file is not valid UTF-8."));
        return;
    };
    let parsed = match serde_json::from_str::<Value>(text) {
        Ok(v) => v,
        Err(err) => {
            errors.push(finding("error", "vpatch", Some(rel), format!("Malformed .vpatch.json: {err}")));
            return;
        }
    };
    let Some(root) = parsed.as_object() else {
        errors.push(finding("error", "vpatch", Some(rel), ".vpatch.json root must be a JSON object."));
        return;
    };
    if root.get("schema").and_then(Value::as_str) != Some("vise.xml_patch.v1") {
        errors.push(finding(
            "error",
            "vpatch",
            Some(rel),
            ".vpatch.json 'schema' must be \"vise.xml_patch.v1\".",
        ));
    }
    match root.get("id").and_then(Value::as_str) {
        Some(id) => {
            if let Err(err) = valid_package_id(id) {
                errors.push(finding("error", "vpatch", Some(rel), format!("Invalid patch id '{id}': {err}")));
            }
        }
        None => errors.push(finding("error", "vpatch", Some(rel), ".vpatch.json missing required string 'id'.")),
    }
    match root.get("target").and_then(Value::as_str) {
        Some(target) if !target.trim().is_empty() => {
            let t = target.trim();
            if vise_push::normalize_virtual_target(t).is_none() {
                errors.push(finding(
                    "error",
                    "vpatch",
                    Some(rel),
                    format!("Invalid patch target '{t}' (contains traversal or illegal characters)."),
                ));
            } else {
                if !t.contains(":/") && !t.contains(":\\") {
                    warnings.push(finding(
                        "warning",
                        "vpatch",
                        Some(rel),
                        format!("Patch target '{t}' omits a RAGE virtual mount prefix (e.g. common:/data/...)."),
                    ));
                }
                if t.len() > 250 {
                    warnings.push(finding(
                        "warning",
                        "vpatch",
                        Some(rel),
                        format!("Patch target path is {} bytes (vise-vfs caps local cache paths at 250 bytes).", t.len()),
                    ));
                }
            }
        }
        _ => errors.push(finding("error", "vpatch", Some(rel), ".vpatch.json missing required string 'target'.")),
    }
    if let Some(p) = root.get("priority") {
        if p.as_i64().is_none() {
            errors.push(finding("error", "vpatch", Some(rel), ".vpatch.json 'priority' must be an integer."));
        }
    }
    if let Some(en) = root.get("enabled") {
        if !en.is_boolean() {
            errors.push(finding("error", "vpatch", Some(rel), ".vpatch.json 'enabled' must be a boolean."));
        }
    }
    match root.get("ops").and_then(Value::as_array) {
        None => errors.push(finding("error", "vpatch", Some(rel), ".vpatch.json missing required 'ops' array.")),
        Some(ops) => {
            for (i, op_val) in ops.iter().enumerate() {
                let Some(obj) = op_val.as_object() else {
                    errors.push(finding("error", "vpatch", Some(rel), format!("ops[{i}] must be a JSON object.")));
                    continue;
                };
                let kind = obj.get("op").and_then(Value::as_str).unwrap_or("");
                let valid_op = matches!(
                    kind,
                    "set_attr"
                        | "add_attr"
                        | "scale_attr"
                        | "set_text"
                        | "bitset_set"
                        | "bitset_clear"
                        | "append_child"
                        | "remove_node"
                        | "upsert_item"
                );
                if !valid_op {
                    errors.push(finding(
                        "error",
                        "vpatch",
                        Some(rel),
                        format!("ops[{i}] has unsupported op '{kind}'."),
                    ));
                }
                match obj.get("xpath").and_then(Value::as_str) {
                    Some(xp) if xp.starts_with('/') && xp.len() > 1 => {
                        if xp.contains("//") || xp.contains('*') || xp.contains('|') {
                            errors.push(finding(
                                "error",
                                "vpatch",
                                Some(rel),
                                format!("ops[{i}].xpath '{xp}' uses unsupported XPath syntax ('//', '*', or '|')."),
                            ));
                        }
                    }
                    _ => errors.push(finding(
                        "error",
                        "vpatch",
                        Some(rel),
                        format!("ops[{i}].xpath must be an absolute path starting with '/'."),
                    )),
                }
                match kind {
                    "set_attr" | "add_attr" => {
                        if obj.get("attr").and_then(Value::as_str).is_none_or(|s| s.is_empty()) {
                            errors.push(finding("error", "vpatch", Some(rel), format!("ops[{i}] ({kind}) requires string 'attr'.")));
                        }
                        if obj.get("value").and_then(Value::as_str).is_none() {
                            errors.push(finding("error", "vpatch", Some(rel), format!("ops[{i}] ({kind}) requires string 'value'.")));
                        }
                    }
                    "scale_attr" => {
                        if obj.get("attr").and_then(Value::as_str).is_none_or(|s| s.is_empty()) {
                            errors.push(finding("error", "vpatch", Some(rel), format!("ops[{i}] (scale_attr) requires string 'attr'.")));
                        }
                        if !obj.get("factor").and_then(Value::as_f64).is_some_and(f64::is_finite) {
                            errors.push(finding("error", "vpatch", Some(rel), format!("ops[{i}] (scale_attr) requires finite number 'factor'.")));
                        }
                    }
                    "set_text" => {
                        if obj.get("value").and_then(Value::as_str).is_none() {
                            errors.push(finding("error", "vpatch", Some(rel), format!("ops[{i}] (set_text) requires string 'value'.")));
                        }
                    }
                    "bitset_set" | "bitset_clear" => {
                        if obj.get("attr").and_then(Value::as_str).is_none_or(|s| s.is_empty()) {
                            errors.push(finding("error", "vpatch", Some(rel), format!("ops[{i}] ({kind}) requires string 'attr'.")));
                        }
                        if !obj.get("bit").and_then(Value::as_i64).is_some_and(|b| (0..=63).contains(&b)) {
                            errors.push(finding("error", "vpatch", Some(rel), format!("ops[{i}] ({kind}) requires integer 'bit' in 0..=63.")));
                        }
                    }
                    "append_child" => {
                        if !obj
                            .get("xml")
                            .and_then(Value::as_str)
                            .is_some_and(|s| s.contains('<') && s.contains('>'))
                        {
                            errors.push(finding("error", "vpatch", Some(rel), format!("ops[{i}] (append_child) requires XML element string 'xml'.")));
                        }
                    }
                    "upsert_item" => {
                        if obj.get("key_attr").and_then(Value::as_str).is_none_or(|s| s.is_empty())
                            || obj.get("key").and_then(Value::as_str).is_none()
                        {
                            errors.push(finding("error", "vpatch", Some(rel), format!("ops[{i}] (upsert_item) requires string 'key_attr' and 'key'.")));
                        }
                        match obj.get("attrs").and_then(Value::as_object) {
                            Some(attrs) if attrs.values().all(Value::is_string) => {}
                            _ => errors.push(finding("error", "vpatch", Some(rel), format!("ops[{i}] (upsert_item) requires object 'attrs' of string values."))),
                        }
                    }
                    _ => {}
                }
            }
        }
    }
}

pub fn validate_package_map(
    package_id: &str,
    files: &BTreeMap<String, Vec<u8>>,
    runner_root: Option<&Path>,
) -> PackageValidationReportDto {
    validate_package_map_with_sizes(package_id, files, None, runner_root)
}

pub fn validate_package_map_with_sizes(
    package_id: &str,
    files: &BTreeMap<String, Vec<u8>>,
    actual_sizes: Option<&BTreeMap<String, u64>>,
    runner_root: Option<&Path>,
) -> PackageValidationReportDto {
    let mut errors = Vec::new();
    let mut warnings = Vec::new();
    let mut manifest_load_order: i64 = 0;

    if let Err(err) = valid_package_id(package_id) {
        errors.push(finding("error", "manifest", Some("vise.mod.json"), format!("Invalid package id '{package_id}': {err}")));
    }

    let manifest_bytes_vec = files.get("vise.mod.json");
    let manifest_bytes = actual_sizes
        .and_then(|s| s.get("vise.mod.json"))
        .map(|&n| n as usize)
        .unwrap_or_else(|| manifest_bytes_vec.map(Vec::len).unwrap_or(0));
    let manifest_json = manifest_bytes_vec
        .and_then(|b| std::str::from_utf8(b).ok())
        .map(str::to_string)
        .unwrap_or_default();

    if manifest_bytes == 0 {
        errors.push(finding("error", "manifest", Some("vise.mod.json"), "Missing vise.mod.json manifest."));
    } else if manifest_bytes > MAX_MANIFEST_BYTES {
        errors.push(finding(
            "error",
            "budget",
            Some("vise.mod.json"),
            format!("vise.mod.json is {manifest_bytes} bytes (exceeds 64 KiB runtime limit)."),
        ));
    } else if let Ok(val) = serde_json::from_str::<Value>(&manifest_json) {
        if val.get("schema").and_then(Value::as_str) != Some("vise.mod.v1") {
            errors.push(finding("error", "manifest", Some("vise.mod.json"), "Manifest 'schema' must be \"vise.mod.v1\"."));
        }
        if let Some(mid) = val.get("id").and_then(Value::as_str) {
            if !mid.eq_ignore_ascii_case(package_id) {
                errors.push(finding(
                    "error",
                    "manifest",
                    Some("vise.mod.json"),
                    format!("Manifest 'id' ('{mid}') does not match package folder '{package_id}'."),
                ));
            }
        } else {
            errors.push(finding("error", "manifest", Some("vise.mod.json"), "Manifest missing required 'id'."));
        }
        if let Some(entry) = val.get("entry").and_then(Value::as_str) {
            if !entry.to_ascii_lowercase().ends_with(".luau") {
                errors.push(finding("error", "manifest", Some(entry), "Manifest 'entry' must point to a .luau file."));
            } else if !files.contains_key(entry) {
                errors.push(finding("error", "manifest", Some(entry), format!("Declared entry script '{entry}' is missing from package.")));
            }
        }
        if let Some(lo) = val.get("load_order") {
            match lo.as_i64() {
                Some(n) if (-1_000_000..=1_000_000).contains(&n) => manifest_load_order = n,
                _ => errors.push(finding("error", "manifest", Some("vise.mod.json"), "'load_order' must be an integer in -1000000..=1000000.")),
            }
        }
        if let Some(ms) = val.get("modshop").and_then(Value::as_array) {
            if ms.len() > MAX_MODSHOP_FILES {
                errors.push(finding("error", "modshop", Some("vise.mod.json"), format!("'modshop' lists {} files (cap is {MAX_MODSHOP_FILES}).", ms.len())));
            }
            for item in ms {
                if let Some(p) = item.as_str() {
                    if !files.contains_key(p) {
                        errors.push(finding("error", "modshop", Some(p), format!("Manifest references missing modshop file '{p}'.")));
                    }
                }
            }
        }
    } else {
        errors.push(finding("error", "manifest", Some("vise.mod.json"), "vise.mod.json is not valid UTF-8 JSON."));
    }

    let mut core_bytes: u64 = 0;
    let mut core_files: usize = 0;
    let mut asset_bytes: u64 = 0;
    let mut asset_files: usize = 0;
    let mut script_count: usize = 0;
    let mut modshop_count: usize = 0;
    let mut label_file_count: usize = 0;
    let mut label_entry_count: usize = 0;
    let mut label_langs = BTreeSet::new();
    let mut stream_models = BTreeSet::new();

    for (rel, bytes) in files {
        let low = rel.to_ascii_lowercase();
        let file_size = actual_sizes
            .and_then(|s| s.get(rel))
            .copied()
            .unwrap_or(bytes.len() as u64);
        if rel.len() > 512 {
            errors.push(finding("error", "path", Some(rel), "Relative path exceeds 512-byte manifest limit."));
        }
        if rel.contains(':') || rel.split('/').any(|p| matches!(p, "" | "." | "..")) {
            errors.push(finding("error", "path", Some(rel), "Invalid relative path or traversal segment."));
        }
        if is_asset_tier_path(rel) {
            asset_files += 1;
            asset_bytes = asset_bytes.saturating_add(file_size);
        } else {
            core_files += 1;
            core_bytes = core_bytes.saturating_add(file_size);
        }
        if low.starts_with("stream/")
            && (low.ends_with(".zdr") || low.ends_with(".zft") || low.ends_with(".zdd"))
        {
            stream_models.insert(low.clone());
        }
        if low.starts_with("scripts/") && low.ends_with(".luau") {
            script_count += 1;
            if file_size > MAX_LUAU_SCRIPT_BYTES as u64 {
                errors.push(finding(
                    "error",
                    "luau",
                    Some(rel),
                    format!("Luau script is {file_size} bytes (exceeds VISE 256 KiB per-script limit)."),
                ));
            }
        }
        if low.ends_with(".textures") {
            validate_textures_sidecar_text(rel, bytes, file_size, &mut errors, &mut warnings);
        }
        if low.ends_with(".vpatch.json") {
            if low.starts_with("stream/") {
                errors.push(finding(
                    "error",
                    "vpatch",
                    Some(rel),
                    ".vpatch.json patches belong under patches/, not stream/.",
                ));
            } else {
                validate_vpatch_json_text(rel, bytes, &mut errors, &mut warnings);
            }
        }
        if low.starts_with("modshop/") && low.ends_with(".modshop.json") {
            modshop_count += 1;
            match std::str::from_utf8(bytes) {
                Ok(text) => {
                    let check = validate_modshop_json(text);
                    for err in check.errors {
                        errors.push(finding("error", "modshop", Some(rel), err));
                    }
                    for warn in check.warnings {
                        warnings.push(finding("warning", "modshop", Some(rel), warn));
                    }
                }
                Err(_) => errors.push(finding("error", "modshop", Some(rel), "Modshop file is not valid UTF-8.")),
            }
        }
        if low.starts_with("labels/") && low.ends_with(".json") {
            label_file_count += 1;
            let stem = rel
                .rsplit('/')
                .next()
                .unwrap_or("")
                .trim_end_matches(".json")
                .trim_end_matches(".JSON");
            label_langs.insert(stem.to_ascii_lowercase());
            match std::str::from_utf8(bytes) {
                Ok(text) => {
                    let check = validate_labels_json(stem, text);
                    label_entry_count += check.entry_count;
                    for err in check.errors {
                        errors.push(finding("error", "labels", Some(rel), err));
                    }
                    for warn in check.warnings {
                        warnings.push(finding("warning", "labels", Some(rel), warn));
                    }
                }
                Err(_) => errors.push(finding("error", "labels", Some(rel), "Label file is not valid UTF-8.")),
            }
        }
        if low.starts_with("textures/") && low.ends_with(".dgtex") {
            if bytes.len() < 4 || &bytes[..4] != b"DGTX" {
                errors.push(finding("error", "texture", Some(rel), "Invalid .dgtex header (expected DGTX magic)."));
            }
        }
    }

    // Sidecar cross-checks (.like, .needs, and .textures)
    for rel in files.keys() {
        let low = rel.to_ascii_lowercase();
        if let Some(base) = low.strip_suffix(".like") {
            if !low.starts_with("stream/addon/") {
                warnings.push(finding(
                    "warning",
                    "vfs",
                    Some(rel),
                    ".like donor sidecars are only used for new add-on models under stream/addon/; replacements keep their stock texture list.",
                ));
            }
            if !stream_models.contains(base) {
                warnings.push(finding(
                    "warning",
                    "vfs",
                    Some(rel),
                    format!("No matching staged model found for sidecar '{rel}'."),
                ));
            }
        }
        if let Some(base) = low.strip_suffix(".needs") {
            if !stream_models.contains(base) {
                warnings.push(finding(
                    "warning",
                    "vfs",
                    Some(rel),
                    format!("No matching staged model found for sidecar '{rel}'."),
                ));
            }
        }
        if let Some(base) = low.strip_suffix(".textures") {
            if !low.starts_with("stream/") {
                warnings.push(finding(
                    "warning",
                    "vfs",
                    Some(rel),
                    ".textures sidecars belong next to model files under stream/.",
                ));
            } else if !stream_models.contains(base) {
                warnings.push(finding(
                    "warning",
                    "vfs",
                    Some(rel),
                    format!("No matching staged model found for .textures sidecar '{rel}'."),
                ));
            }
        }
    }

    // Language fallback warning
    if !label_langs.is_empty() && !label_langs.contains("american") {
        warnings.push(finding(
            "warning",
            "labels",
            Some("labels/american.json"),
            "Localized label files present without labels/american.json fallback; players on other languages won't see fallback strings.",
        ));
    }

    // Budget checks (VISE 1.4 caps)
    if core_bytes > MAX_CORE_BYTES {
        errors.push(finding(
            "error",
            "budget",
            None,
            format!("Core payload is {} bytes (exceeds VISE 1.4 512 MiB cap).", core_bytes),
        ));
    } else if core_bytes > MAX_CORE_BYTES * 85 / 100 {
        warnings.push(finding(
            "warning",
            "budget",
            None,
            "Core payload is above 85% of the 512 MiB cap. Move large models/textures into stream/ or textures/ asset-tier directories.",
        ));
    }
    if core_files > MAX_CORE_FILES {
        errors.push(finding("error", "budget", None, format!("Core payload has {core_files} files (cap is {MAX_CORE_FILES}).")));
    }
    if asset_bytes > MAX_ASSET_BYTES {
        errors.push(finding("error", "budget", None, format!("Asset-tier payload is {asset_bytes} bytes (exceeds 2 GiB cap).")));
    }
    if asset_files > MAX_ASSET_FILES {
        errors.push(finding("error", "budget", None, format!("Asset-tier payload has {asset_files} files (cap is {MAX_ASSET_FILES}).")));
    }
    if script_count > MAX_SCRIPTS {
        errors.push(finding(
            "error",
            "budget",
            None,
            format!("Package contains {script_count} Luau scripts (exceeds VISE 1.4 cap of {MAX_SCRIPTS} scripts)."),
        ));
    } else if script_count > 400 {
        warnings.push(finding(
            "warning",
            "budget",
            None,
            format!("Package has {script_count}/{MAX_SCRIPTS} Luau scripts — approaching the runtime cap."),
        ));
    }
    if modshop_count > MAX_MODSHOP_FILES {
        errors.push(finding(
            "error",
            "modshop",
            None,
            format!("Package contains {modshop_count} .modshop.json files (cap is {MAX_MODSHOP_FILES})."),
        ));
    }
    if label_file_count > MAX_LABELS_FILES_PER_PACKAGE {
        errors.push(finding(
            "error",
            "labels",
            None,
            format!("Package contains {label_file_count} label files (cap is {MAX_LABELS_FILES_PER_PACKAGE})."),
        ));
    }
    if label_entry_count > MAX_MERGED_LABELS {
        warnings.push(finding(
            "warning",
            "labels",
            None,
            format!("Total label entries ({label_entry_count}) exceeds the 4,096 merged runtime cap."),
        ));
    }

    // Full-path multi-mod conflict cross-check against runner's installed packages/mods/plugins.
    if let Some(runner) = runner_root.filter(|p| p.is_dir()) {
        let conflict_report = vise_push::analyze_package_conflicts(
            runner,
            package_id,
            manifest_load_order,
            files,
        );
        for c in conflict_report.conflicts {
            warnings.push(finding(
                "warning",
                "conflict",
                Some(&c.staged_path),
                format!(
                    "[{}] Collides with {} ({}) — {} (Winner: {}).",
                    c.category, c.other_mod, c.other_path, c.reason, c.winner
                ),
            ));
        }
    }

    PackageValidationReportDto {
        ok: errors.is_empty(),
        package_id: package_id.to_string(),
        file_count: files.len(),
        budget: PackageBudgetDto {
            core_bytes,
            core_bytes_limit: MAX_CORE_BYTES,
            core_files,
            core_files_limit: MAX_CORE_FILES,
            asset_bytes,
            asset_bytes_limit: MAX_ASSET_BYTES,
            asset_files,
            asset_files_limit: MAX_ASSET_FILES,
            script_count,
            script_limit: MAX_SCRIPTS,
            modshop_count,
            modshop_limit: MAX_MODSHOP_FILES,
            label_file_count,
            label_entry_count,
            label_entry_limit: MAX_MERGED_LABELS,
            manifest_bytes,
            manifest_bytes_limit: MAX_MANIFEST_BYTES,
        },
        errors,
        warnings,
        manifest_json,
    }
}

pub fn validate_package_dir_on_disk(dir: &Path) -> Result<PackageValidationReportDto> {
    if !dir.is_dir() {
        return Err(format!("Package directory not found: {}", dir.display()));
    }
    let package_id = dir
        .file_name()
        .and_then(|s| s.to_str())
        .unwrap_or("unknown")
        .to_string();
    let mut files = BTreeMap::new();
    let mut actual_sizes = BTreeMap::new();
    collect_disk_files(dir, dir, &mut files, &mut actual_sizes, 0)?;
    Ok(validate_package_map_with_sizes(&package_id, &files, Some(&actual_sizes), None))
}

fn collect_disk_files(
    root: &Path,
    dir: &Path,
    out: &mut BTreeMap<String, Vec<u8>>,
    actual_sizes: &mut BTreeMap<String, u64>,
    depth: u32,
) -> Result<()> {
    if depth > 12 {
        return Ok(());
    }
    let rd = fs::read_dir(dir).map_err(|e| e.to_string())?;
    for entry in rd.flatten() {
        let path = entry.path();
        if path.is_dir() {
            collect_disk_files(root, &path, out, actual_sizes, depth + 1)?;
        } else if path.is_file() {
            let rel = path
                .strip_prefix(root)
                .map_err(|e| e.to_string())?
                .to_string_lossy()
                .replace('\\', "/");
            // Read small text/header files fully for deep validation; for huge binaries (> 4 MiB)
            // keep memory bounded by reading a 64-byte header while recording the exact true file
            // size in `actual_sizes` so budget cap checks (512 MiB core / 2 GiB asset) stay exact.
            let meta = fs::metadata(&path).map_err(|e| e.to_string())?;
            let true_len = meta.len();
            let low = rel.to_ascii_lowercase();
            let read_full = true_len <= 4 * 1024 * 1024
                || low == "vise.mod.json"
                || low.ends_with(".json")
                || low.ends_with(".luau")
                || low.ends_with(".textures");
            let bytes = if read_full {
                fs::read(&path).map_err(|e| e.to_string())?
            } else {
                let mut f = fs::File::open(&path).map_err(|e| e.to_string())?;
                let mut head = vec![0u8; 64.min(true_len as usize)];
                use std::io::Read;
                let _ = f.read(&mut head);
                head
            };
            actual_sizes.insert(rel.clone(), true_len);
            out.insert(rel, bytes);
        }
    }
    Ok(())
}

#[tauri::command]
pub fn studio_validate_labels_json(language: String, raw_json: String) -> LabelsValidationDto {
    validate_labels_json(&language, &raw_json)
}

#[tauri::command]
pub fn studio_stage_labels(
    language: String,
    entries: Vec<LabelPairInput>,
    state: tauri::State<'_, StudioState>,
) -> Result<StagedChangeDto> {
    let lang = validate_language_stem(&language)?;
    if entries.is_empty() {
        return Err("Add at least one label key/value entry before staging.".into());
    }
    let mut obj = Map::new();
    for pair in &entries {
        let key = pair.key.trim();
        let text = pair.text.as_str();
        parse_label_key(key).map_err(|e| format!("Key '{key}': {e}"))?;
        validate_label_value(text).map_err(|e| format!("Key '{key}': {e}"))?;
        obj.insert(key.to_string(), Value::String(text.to_string()));
    }
    let json_text = serde_json::to_string_pretty(&Value::Object(obj)).map_err(|e| e.to_string())? + "\n";
    let check = validate_labels_json(&lang, &json_text);
    if !check.ok {
        return Err(check.errors.join(" "));
    }
    let rel_path = format!("labels/{lang}.json");
    let bytes = json_text.into_bytes();
    let item = StagedChange {
        id: rel_path.clone(),
        kind: "labels".into(),
        title: format!("{lang}.json"),
        target: format!("{} label{}", entries.len(), if entries.len() == 1 { "" } else { "s" }),
        source: "Labels editor".into(),
        size_bytes: bytes.len() as u64,
        rel_path,
        bytes,
        rebuild: None,
    };
    v3::stage_push(&state, item)
}

#[tauri::command]
pub fn studio_validate_modshop_json(raw_json: String) -> ModshopValidationDto {
    validate_modshop_json(&raw_json)
}

#[tauri::command]
pub fn studio_stage_modshop_raw(
    file_stem: String,
    raw_json: String,
    state: tauri::State<'_, StudioState>,
) -> Result<StagedChangeDto> {
    let check = validate_modshop_json(&raw_json);
    if !check.ok {
        return Err(check.errors.join(" "));
    }
    let stem_raw = if file_stem.trim().is_empty() {
        check.id.as_str()
    } else {
        file_stem.trim()
    };
    let stem = stem_raw
        .trim_end_matches(".modshop.json")
        .trim_end_matches(".json");
    valid_package_id(stem).map_err(|e| format!("Invalid modshop file name '{stem}': {e}"))?;
    let rel_path = format!("modshop/{stem}.modshop.json");
    let bytes = check.formatted_json.into_bytes();
    let target = format!("{} part(s), {} item(s)", check.part_count, check.item_count);
    let item = StagedChange {
        id: rel_path.clone(),
        kind: "modshop".into(),
        title: format!("{stem}.modshop.json"),
        target,
        source: "Modshop JSON validator".into(),
        size_bytes: bytes.len() as u64,
        rel_path,
        bytes,
        rebuild: None,
    };
    v3::stage_push(&state, item)
}

#[tauri::command]
pub fn studio_resolve_override_path(
    kind: String,
    input: String,
    is_addon: bool,
) -> OverridePathResolutionDto {
    resolve_override_path(&kind, &input, is_addon)
}

#[tauri::command]
pub async fn studio_stage_vfs_override(
    target_rel_path: String,
    file_path: String,
    kind: Option<String>,
    state: tauri::State<'_, StudioState>,
) -> Result<StagedChangeDto> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        let rel = target_rel_path.trim().replace('\\', "/");
        if rel.is_empty()
            || rel.len() > 512
            || rel.contains(':')
            || rel.split('/').any(|p| matches!(p, "" | "." | ".."))
        {
            return Err("Invalid package-relative target path.".into());
        }
        let ext = rel.rsplit('.').next().unwrap_or("").to_ascii_lowercase();
        if matches!(ext.as_str(), "exe" | "bat" | "ps1" | "cmd" | "com" | "scr") {
            return Err(format!("Refusing to stage executable extension '.{ext}'."));
        }
        let src = crate::commands::canonical_path(Path::new(&file_path))?;
        let bytes = fs::read(&src).map_err(|e| e.to_string())?;
        if rel.to_ascii_lowercase().ends_with(".dgtex") && (bytes.len() < 4 || &bytes[..4] != b"DGTX") {
            return Err("Selected .dgtex file is missing the DGTX header magic.".into());
        }
        let inferred_kind = kind.unwrap_or_else(|| {
            if rel.starts_with("textures/") {
                "texture".into()
            } else if matches!(ext.as_str(), "awc" | "rel" | "wav" | "ogg") {
                "audio".into()
            } else if rel.starts_with("labels/") {
                "labels".into()
            } else if rel.starts_with("modshop/") {
                "modshop".into()
            } else {
                "override".into()
            }
        });
        let title = rel.rsplit('/').next().unwrap_or(&rel).to_string();
        let item = StagedChange {
            id: rel.clone(),
            kind: inferred_kind,
            title,
            target: rel.clone(),
            source: src.display().to_string(),
            size_bytes: bytes.len() as u64,
            rel_path: rel,
            bytes,
            rebuild: None,
        };
        v3::stage_push(&state, item)
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
pub async fn studio_validate_staged_package(
    mod_name: String,
    meta: Option<PackageMeta>,
    runner_path: Option<String>,
    state: tauri::State<'_, StudioState>,
) -> Result<PackageValidationReportDto> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        let package_id = mod_name.trim().to_string();
        let files = match v3::build_staged_package_map(&state, None, &package_id, meta.as_ref()) {
            Ok(map) => map,
            Err(err) => {
                return Ok(PackageValidationReportDto {
                    ok: false,
                    package_id,
                    file_count: 0,
                    budget: PackageBudgetDto {
                        core_bytes: 0,
                        core_bytes_limit: MAX_CORE_BYTES,
                        core_files: 0,
                        core_files_limit: MAX_CORE_FILES,
                        asset_bytes: 0,
                        asset_bytes_limit: MAX_ASSET_BYTES,
                        asset_files: 0,
                        asset_files_limit: MAX_ASSET_FILES,
                        script_count: 0,
                        script_limit: MAX_SCRIPTS,
                        modshop_count: 0,
                        modshop_limit: MAX_MODSHOP_FILES,
                        label_file_count: 0,
                        label_entry_count: 0,
                        label_entry_limit: MAX_MERGED_LABELS,
                        manifest_bytes: 0,
                        manifest_bytes_limit: MAX_MANIFEST_BYTES,
                    },
                    errors: vec![finding("error", "package", None, err)],
                    warnings: Vec::new(),
                    manifest_json: String::new(),
                });
            }
        };
        let runner_ref = runner_path.as_deref().map(Path::new);
        Ok(validate_package_map(&package_id, &files, runner_ref))
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
pub async fn studio_validate_package_dir(package_path: String) -> Result<PackageValidationReportDto> {
    tauri::async_runtime::spawn_blocking(move || {
        let path = crate::commands::canonical_path(Path::new(&package_path))?;
        validate_package_dir_on_disk(&path)
    })
    .await
    .map_err(|e| e.to_string())?
}

// ---------------------------------------------------------------------------
// Pre-Ship Multi-Mod Conflict Preview
// ---------------------------------------------------------------------------

#[allow(dead_code)]
pub fn preview_staged_conflicts_sync(
    state: &StudioState,
    mod_name: &str,
    meta: Option<&PackageMeta>,
    runner_root: Option<&Path>,
) -> Result<vise_push::StagedConflictReport> {
    let package_id = {
        let trimmed = mod_name.trim();
        if trimmed.is_empty() {
            "my-vise-mod".to_string()
        } else {
            trimmed.to_string()
        }
    };
    let load_order = meta.and_then(|m| m.load_order).unwrap_or(0);

    let resolved_runner = runner_root
        .map(Path::to_path_buf)
        .or_else(|| state.runner.lock().ok().and_then(|g| g.clone()));
    let Some(runner) = resolved_runner.filter(|p| p.is_dir()) else {
        return Ok(vise_push::StagedConflictReport {
            package_id,
            runner_path: String::new(),
            scanned_packages: 0,
            scanned_loose_files: 0,
            conflict_count: 0,
            warning_count: 0,
            conflicts: Vec::new(),
            rejected_paths: Vec::new(),
        });
    };

    let files = match v3::build_staged_package_map(state, None, &package_id, meta) {
        Ok(map) => map,
        Err(_) => {
            // Fall back to direct staged entries if RPF rebuild session is closed.
            let staged = state.staged.lock().map_err(|e| e.to_string())?.clone();
            let mut map = BTreeMap::new();
            for item in staged {
                let rel = item.rel_path.replace('\\', "/");
                map.insert(rel, item.bytes);
            }
            map
        }
    };

    Ok(vise_push::analyze_package_conflicts(
        &runner,
        &package_id,
        load_order,
        &files,
    ))
}

// Wired into lib.rs generate_handler![] on merge.
#[allow(dead_code)]
#[tauri::command]
pub async fn studio_preview_staged_conflicts(
    mod_name: String,
    meta: Option<PackageMeta>,
    runner_path: Option<String>,
    state: tauri::State<'_, StudioState>,
) -> Result<vise_push::StagedConflictReport> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        let runner_ref = runner_path
            .as_deref()
            .map(str::trim)
            .filter(|s| !s.is_empty())
            .map(Path::new);
        preview_staged_conflicts_sync(&state, &mod_name, meta.as_ref(), runner_ref)
    })
    .await
    .map_err(|e| e.to_string())?
}

// ---------------------------------------------------------------------------
// Staged Luau Script Editor & Static Linter
// ---------------------------------------------------------------------------

#[allow(dead_code)]
pub fn validate_staged_script_path(raw: &str) -> Result<String> {
    let norm = vise_push::normalize_package_path(raw)
        .ok_or_else(|| "Invalid script path: traversal, absolute paths, colons, and control characters are rejected.".to_string())?;
    if norm.len() > 250 {
        return Err("Script path exceeds 250-byte VISE local path limit.".into());
    }
    if norm.eq_ignore_ascii_case("settings.json") {
        return Ok("settings.json".into());
    }
    let low = norm.to_ascii_lowercase();
    if !low.starts_with("scripts/") || !low.ends_with(".luau") {
        return Err("Only 'scripts/<name>.luau' files and 'settings.json' can be edited in the Luau Script Editor.".into());
    }
    let tail = &norm["scripts/".len()..];
    if tail.len() <= ".luau".len() {
        return Err("Script filename must not be empty before '.luau'.".into());
    }
    for seg in tail.split('/') {
        if seg.is_empty() || seg.starts_with('.') {
            return Err(format!("Invalid script path segment '{seg}'."));
        }
        if !seg
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'_' | b'-' | b'.'))
        {
            return Err(format!(
                "Script segment '{seg}' may only contain ASCII letters, digits, '.', '_' and '-'."
            ));
        }
        let stem = seg.split('.').next().unwrap_or("").to_ascii_lowercase();
        if is_windows_device_name(&stem) {
            return Err(format!("'{seg}' uses a reserved Windows device name."));
        }
    }
    Ok(format!("scripts/{tail}"))
}

fn lint_finding(line: usize, severity: &str, code: &str, message: impl Into<String>) -> LuauLintFindingDto {
    LuauLintFindingDto {
        line,
        severity: severity.into(),
        code: code.into(),
        message: message.into(),
    }
}

fn is_handle_ident(ident: &str) -> bool {
    let low = ident.to_ascii_lowercase();
    matches!(
        low.as_str(),
        "ped"
            | "veh"
            | "vehicle"
            | "ent"
            | "entity"
            | "player_ped"
            | "target_ped"
            | "target_veh"
            | "prop"
            | "obj"
            | "handle"
    ) || low.ends_with("_ped")
        || low.ends_with("_veh")
        || low.ends_with("_vehicle")
        || low.ends_with("_entity")
        || low.ends_with("_handle")
}

#[derive(Debug, Clone)]
enum TokenKind {
    Word(String),
    Symbol(String),
}

#[derive(Debug, Clone)]
struct LuauToken {
    line: usize,
    kind: TokenKind,
}

fn tokenize_luau(src: &str) -> (Vec<LuauToken>, Vec<LuauLintFindingDto>) {
    let bytes = src.as_bytes();
    let len = bytes.len();
    let mut i = 0usize;
    let mut line = 1usize;
    let mut tokens = Vec::new();
    let mut diags = Vec::new();

    let match_long_open = |pos: usize| -> Option<(usize, usize)> {
        if pos >= len || bytes[pos] != b'[' {
            return None;
        }
        let mut eq = 0usize;
        let mut j = pos + 1;
        while j < len && bytes[j] == b'=' {
            eq += 1;
            j += 1;
        }
        if j < len && bytes[j] == b'[' {
            Some((eq, j + 1))
        } else {
            None
        }
    };

    let skip_long_bracket = |mut pos: usize, eq: usize, line: &mut usize| -> Option<usize> {
        while pos < len {
            if bytes[pos] == b'\n' {
                *line += 1;
                pos += 1;
                continue;
            }
            if bytes[pos] == b']' {
                let mut j = pos + 1;
                let mut count = 0usize;
                while j < len && bytes[j] == b'=' && count < eq {
                    count += 1;
                    j += 1;
                }
                if count == eq && j < len && bytes[j] == b']' {
                    return Some(j + 1);
                }
            }
            pos += 1;
        }
        None
    };

    while i < len {
        let b = bytes[i];
        if b == b'\n' {
            line += 1;
            i += 1;
            continue;
        }
        if b.is_ascii_whitespace() {
            i += 1;
            continue;
        }
        // Comments: -- or --[[...]]
        if b == b'-' && i + 1 < len && bytes[i + 1] == b'-' {
            let start_line = line;
            if let Some((eq, body_start)) = match_long_open(i + 2) {
                match skip_long_bracket(body_start, eq, &mut line) {
                    Some(end) => i = end,
                    None => {
                        diags.push(lint_finding(
                            start_line,
                            "error",
                            "unclosed_comment",
                            "Unterminated block comment '--[['.",
                        ));
                        break;
                    }
                }
            } else {
                i += 2;
                while i < len && bytes[i] != b'\n' {
                    i += 1;
                }
            }
            continue;
        }
        // Long string [[ ... ]]
        if b == b'[' {
            if let Some((eq, body_start)) = match_long_open(i) {
                let start_line = line;
                match skip_long_bracket(body_start, eq, &mut line) {
                    Some(end) => {
                        tokens.push(LuauToken {
                            line: start_line,
                            kind: TokenKind::Symbol("STR".into()),
                        });
                        i = end;
                        continue;
                    }
                    None => {
                        diags.push(lint_finding(
                            start_line,
                            "error",
                            "unclosed_string",
                            "Unterminated long string '[['.",
                        ));
                        break;
                    }
                }
            }
        }
        // Quoted or interpolated string ("...", '...', `...`)
        if matches!(b, b'"' | b'\'' | b'`') {
            let quote = b;
            let start_line = line;
            i += 1;
            let mut closed = false;
            while i < len {
                let c = bytes[i];
                if c == b'\\' && i + 1 < len {
                    if bytes[i + 1] == b'\n' {
                        line += 1;
                    }
                    i += 2;
                    continue;
                }
                if c == b'\n' {
                    if quote != b'`' {
                        break;
                    }
                    line += 1;
                }
                if c == quote {
                    closed = true;
                    i += 1;
                    break;
                }
                i += 1;
            }
            if !closed {
                diags.push(lint_finding(
                    start_line,
                    "error",
                    "unclosed_string",
                    format!("Unterminated string literal starting with '{}'.", quote as char),
                ));
            }
            tokens.push(LuauToken {
                line: start_line,
                kind: TokenKind::Symbol("STR".into()),
            });
            continue;
        }
        // Identifier or keyword
        if b.is_ascii_alphabetic() || b == b'_' {
            let start = i;
            i += 1;
            while i < len && (bytes[i].is_ascii_alphanumeric() || bytes[i] == b'_') {
                i += 1;
            }
            let word = String::from_utf8_lossy(&bytes[start..i]).into_owned();
            tokens.push(LuauToken {
                line,
                kind: TokenKind::Word(word),
            });
            continue;
        }
        // Numbers
        if b.is_ascii_digit() {
            let start = i;
            i += 1;
            while i < len && (bytes[i].is_ascii_alphanumeric() || bytes[i] == b'.' || bytes[i] == b'_') {
                i += 1;
            }
            let num = String::from_utf8_lossy(&bytes[start..i]).into_owned();
            tokens.push(LuauToken {
                line,
                kind: TokenKind::Symbol(num),
            });
            continue;
        }
        // Two-char operators
        if i + 1 < len {
            let pair = &bytes[i..i + 2];
            if matches!(
                pair,
                b"==" | b"~=" | b"<=" | b">=" | b".." | b"::" | b"->" | b"+=" | b"-=" | b"*=" | b"/="
            ) {
                tokens.push(LuauToken {
                    line,
                    kind: TokenKind::Symbol(String::from_utf8_lossy(pair).into_owned()),
                });
                i += 2;
                continue;
            }
        }
        tokens.push(LuauToken {
            line,
            kind: TokenKind::Symbol((b as char).to_string()),
        });
        i += 1;
    }

    (tokens, diags)
}

#[allow(dead_code)]
pub fn lint_luau_source(source: &str) -> (bool, Vec<LuauLintFindingDto>) {
    let mut diags = Vec::new();
    if source.len() > MAX_LUAU_SCRIPT_BYTES {
        diags.push(lint_finding(
            1,
            "error",
            "script_size_cap",
            format!(
                "Script is {} bytes (exceeds VISE 256 KiB per-script runtime cap).",
                source.len()
            ),
        ));
    }

    let (tokens, mut lex_diags) = tokenize_luau(source);
    diags.append(&mut lex_diags);

    let mut bracket_stack: Vec<(char, usize)> = Vec::new();
    // Track block openers (`"function" | "if" | "do" | "repeat"`) and whether each is inside a UI callback.
    let mut block_stack: Vec<(&'static str, usize, bool)> = Vec::new();
    let mut ui_callback_depth: usize = 0;
    let mut pending_ui_callback_paren: Option<usize> = None;
    let mut expr_if_depth: usize = 0;

    let word_at = |idx: usize| -> Option<&str> {
        match tokens.get(idx).map(|t| &t.kind) {
            Some(TokenKind::Word(w)) => Some(w.as_str()),
            _ => None,
        }
    };
    let sym_at = |idx: usize| -> Option<&str> {
        match tokens.get(idx).map(|t| &t.kind) {
            Some(TokenKind::Symbol(s)) => Some(s.as_str()),
            _ => None,
        }
    };
    let is_expr_prefix = |idx: usize| -> bool {
        if idx == 0 {
            return false;
        }
        match &tokens[idx - 1].kind {
            TokenKind::Symbol(s) => matches!(
                s.as_str(),
                "=" | "(" | "," | "{" | "[" | "+" | "-" | "*" | "/" | ".." | "==" | "~=" | "<" | ">" | "<=" | ">=" | "+=" | "-="
            ),
            TokenKind::Word(w) => matches!(w.as_str(), "return" | "and" | "or" | "not" | "then" | "else"),
        }
    };

    for i in 0..tokens.len() {
        let line = tokens[i].line;
        match &tokens[i].kind {
            TokenKind::Symbol(s) => {
                match s.as_str() {
                    "(" => {
                        bracket_stack.push(('(', line));
                        // Detect `vise.ui.on_menu(` or `vise.ui.on_hud(`
                        if i >= 5
                            && word_at(i - 5) == Some("vise")
                            && sym_at(i - 4) == Some(".")
                            && word_at(i - 3) == Some("ui")
                            && sym_at(i - 2) == Some(".")
                            && matches!(word_at(i - 1), Some("on_menu" | "on_hud"))
                        {
                            pending_ui_callback_paren = Some(bracket_stack.len());
                        }
                    }
                    "[" => bracket_stack.push(('[', line)),
                    "{" => bracket_stack.push(('{', line)),
                    ")" | "]" | "}" => {
                        let expected = match s.as_str() {
                            ")" => '(',
                            "]" => '[',
                            _ => '{',
                        };
                        if let Some(p_depth) = pending_ui_callback_paren {
                            if s == ")" && bracket_stack.len() <= p_depth {
                                pending_ui_callback_paren = None;
                            }
                        }
                        match bracket_stack.pop() {
                            Some((open, _)) if open == expected => {}
                            Some((open, open_line)) => {
                                diags.push(lint_finding(
                                    line,
                                    "error",
                                    "bracket_mismatch",
                                    format!("Unexpected '{s}'; expected closing match for '{open}' opened on line {open_line}."),
                                ));
                            }
                            None => {
                                diags.push(lint_finding(
                                    line,
                                    "error",
                                    "bracket_mismatch",
                                    format!("Unmatched closing '{s}'."),
                                ));
                            }
                        }
                    }
                    "==" | "~=" | ">" | "<" => {
                        // Detect 16-byte ViseHandle compared to numeric 0 (e.g., `ped == 0`, `veh ~= 0`, `ped > 0`)
                        let left_is_handle = i >= 1 && word_at(i - 1).is_some_and(is_handle_ident);
                        let right_is_zero = sym_at(i + 1) == Some("0") || (s == "<" && sym_at(i + 1) == Some("1"));
                        let right_is_handle = word_at(i + 1).is_some_and(is_handle_ident);
                        let left_is_zero = i >= 1 && sym_at(i - 1) == Some("0");
                        if (left_is_handle && right_is_zero) || (left_is_zero && right_is_handle && matches!(s.as_str(), "==" | "~=")) {
                            let hname = if left_is_handle {
                                word_at(i - 1).unwrap_or("handle")
                            } else {
                                word_at(i + 1).unwrap_or("handle")
                            };
                            diags.push(lint_finding(
                                line,
                                "warning",
                                "handle_zero_compare",
                                format!(
                                    "'{hname} {s} 0' pitfall: GTA VI 1.0.2.1 handles are 16-byte binary strings (ViseHandle), not numbers. Use vise.native.handle_valid({hname}) or ({hname} ~= nil and #{hname} == 16)."
                                ),
                            ));
                        }
                    }
                    _ => {}
                }
            }
            TokenKind::Word(w) => {
                match w.as_str() {
                    "function" => {
                        let is_ui_cb = pending_ui_callback_paren.is_some();
                        if is_ui_cb {
                            ui_callback_depth += 1;
                            pending_ui_callback_paren = None;
                        }
                        block_stack.push(("function", line, is_ui_cb));
                    }
                    "if" => {
                        if is_expr_prefix(i) {
                            expr_if_depth += 1;
                        } else {
                            block_stack.push(("if", line, false));
                        }
                    }
                    "else" => {
                        if expr_if_depth > 0 {
                            expr_if_depth -= 1;
                        }
                    }
                    "do" => {
                        block_stack.push(("do", line, false));
                    }
                    "repeat" => {
                        block_stack.push(("repeat", line, false));
                    }
                    "until" => {
                        match block_stack.pop() {
                            Some(("repeat", _, _)) => {}
                            Some((other, other_line, was_ui)) => {
                                if was_ui {
                                    ui_callback_depth = ui_callback_depth.saturating_sub(1);
                                }
                                diags.push(lint_finding(
                                    line,
                                    "error",
                                    "block_mismatch",
                                    format!("Unexpected 'until' closing '{other}' opened on line {other_line}."),
                                ));
                            }
                            None => {
                                diags.push(lint_finding(line, "error", "block_mismatch", "Unmatched 'until' without 'repeat'."));
                            }
                        }
                    }
                    "end" => {
                        match block_stack.pop() {
                            Some(("repeat", open_line, _)) => {
                                diags.push(lint_finding(
                                    line,
                                    "error",
                                    "block_mismatch",
                                    format!("Unexpected 'end'; 'repeat' opened on line {open_line} must close with 'until'."),
                                ));
                            }
                            Some((_, _, was_ui)) => {
                                if was_ui {
                                    ui_callback_depth = ui_callback_depth.saturating_sub(1);
                                }
                            }
                            None => {
                                diags.push(lint_finding(line, "error", "block_mismatch", "Unmatched 'end' with no open block."));
                            }
                        }
                    }
                    "call" | "call_by_hash" => {
                        // Detect `vise.native.call` / `vise.native.call_by_hash`
                        if i >= 4
                            && word_at(i - 4) == Some("vise")
                            && sym_at(i - 3) == Some(".")
                            && word_at(i - 2) == Some("native")
                            && sym_at(i - 1) == Some(".")
                        {
                            if ui_callback_depth > 0 {
                                diags.push(lint_finding(
                                    line,
                                    "error",
                                    "native_on_ui_thread",
                                    format!(
                                        "vise.native.{w} called inside vise.ui.on_menu / on_hud render callback. Call natives inside vise.on_tick and cache values for UI."
                                    ),
                                ));
                            } else if sym_at(i + 1) == Some("(") {
                                // Check whether `pcall` or `xpcall` appears earlier on the same line.
                                let has_pcall_on_line = tokens[..i]
                                    .iter()
                                    .rev()
                                    .take_while(|t| t.line == line)
                                    .any(|t| matches!(&t.kind, TokenKind::Word(k) if k == "pcall" || k == "xpcall"));
                                if !has_pcall_on_line {
                                    diags.push(lint_finding(
                                        line,
                                        "warning",
                                        "native_call_unguarded",
                                        format!(
                                            "Direct vise.native.{w}(...) without pcall can abort the tick coroutine on an invalid handle. Wrap in pcall(vise.native.{w}, ...) or use typed vise.* helpers."
                                        ),
                                    ));
                                }
                            }
                        }
                    }
                    _ => {}
                }
            }
        }
    }

    for (open, open_line) in bracket_stack {
        diags.push(lint_finding(
            open_line,
            "error",
            "unclosed_bracket",
            format!("Unclosed '{open}' opened on line {open_line}."),
        ));
    }
    for (block, open_line, _) in block_stack {
        let closer = if block == "repeat" { "until" } else { "end" };
        diags.push(lint_finding(
            open_line,
            "error",
            "unclosed_block",
            format!("Unclosed '{block}' block from line {open_line} (missing '{closer}')."),
        ));
    }

    diags.sort_by_key(|d| (d.line, if d.severity == "error" { 0 } else { 1 }));
    let balanced = !diags.iter().any(|d| d.severity == "error");
    (balanced, diags)
}

#[allow(dead_code)]
pub fn lint_staged_file(rel_path: &str, content: &str) -> (bool, Vec<LuauLintFindingDto>) {
    if rel_path.eq_ignore_ascii_case("settings.json") {
        let mut diags = Vec::new();
        if content.len() > MAX_LUAU_SCRIPT_BYTES {
            diags.push(lint_finding(
                1,
                "warning",
                "settings_large",
                format!("settings.json is {} bytes (> 256 KiB).", content.len()),
            ));
        }
        match serde_json::from_str::<Value>(content) {
            Ok(Value::Object(_)) => {}
            Ok(_) => diags.push(lint_finding(
                1,
                "warning",
                "settings_root",
                "settings.json should be a JSON object ({ ... }).",
            )),
            Err(err) => diags.push(lint_finding(
                err.line().max(1),
                "error",
                "invalid_json",
                format!("Invalid JSON: {err}"),
            )),
        }
        let ok = !diags.iter().any(|d| d.severity == "error");
        return (ok, diags);
    }
    lint_luau_source(content)
}

#[allow(dead_code)]
pub fn list_staged_scripts_sync(state: &StudioState) -> Result<Vec<StagedScriptEntryDto>> {
    let staged = state.staged.lock().map_err(|e| e.to_string())?.clone();
    let mut entries = Vec::new();
    for item in staged {
        let rel = item.rel_path.replace('\\', "/");
        let Ok(clean) = validate_staged_script_path(&rel) else {
            continue;
        };
        let is_settings = clean.eq_ignore_ascii_case("settings.json");
        let text = String::from_utf8_lossy(&item.bytes);
        let line_count = text.lines().count().max(1);
        let (_, diags) = lint_staged_file(&clean, &text);
        let error_count = diags.iter().filter(|d| d.severity == "error").count();
        let warning_count = diags.iter().filter(|d| d.severity == "warning").count();
        let name = clean.rsplit('/').next().unwrap_or(&clean).to_string();
        entries.push(StagedScriptEntryDto {
            rel_path: clean,
            name,
            kind: if is_settings { "settings" } else { "luau" }.into(),
            size_bytes: item.bytes.len() as u64,
            line_count,
            error_count,
            warning_count,
        });
    }
    entries.sort_by(|a, b| {
        let rank = |p: &str| {
            if p.eq_ignore_ascii_case("scripts/main.luau") {
                0
            } else if p.eq_ignore_ascii_case("settings.json") {
                2
            } else {
                1
            }
        };
        rank(&a.rel_path)
            .cmp(&rank(&b.rel_path))
            .then_with(|| a.rel_path.cmp(&b.rel_path))
    });
    Ok(entries)
}

#[allow(dead_code)]
pub fn read_staged_script_sync(state: &StudioState, rel_path: &str) -> Result<StagedScriptContentDto> {
    let clean = validate_staged_script_path(rel_path)?;
    let staged = state.staged.lock().map_err(|e| e.to_string())?;
    let found = staged
        .iter()
        .find(|item| item.rel_path.replace('\\', "/").eq_ignore_ascii_case(&clean))
        .ok_or_else(|| format!("Staged file '{clean}' not found."))?;
    let content = String::from_utf8(found.bytes.clone())
        .map_err(|_| format!("Staged file '{clean}' is not valid UTF-8."))?;
    let line_count = content.lines().count().max(1);
    let size_bytes = content.len() as u64;
    let (balanced, diagnostics) = lint_staged_file(&clean, &content);
    let is_settings = clean.eq_ignore_ascii_case("settings.json");
    let name = clean.rsplit('/').next().unwrap_or(&clean).to_string();
    Ok(StagedScriptContentDto {
        rel_path: clean,
        name,
        kind: if is_settings { "settings" } else { "luau" }.into(),
        content,
        size_bytes,
        line_count,
        balanced,
        diagnostics,
    })
}

#[allow(dead_code)]
pub fn write_staged_script_sync(
    state: &StudioState,
    rel_path: &str,
    content: &str,
) -> Result<StagedScriptContentDto> {
    let clean = validate_staged_script_path(rel_path)?;
    if content.len() > MAX_EDITOR_FILE_BYTES {
        return Err(format!(
            "File size ({} bytes) exceeds 1 MiB editor limit.",
            content.len()
        ));
    }
    let is_settings = clean.eq_ignore_ascii_case("settings.json");
    if is_settings {
        serde_json::from_str::<Value>(content)
            .map_err(|err| format!("settings.json is not valid JSON: {err}"))?;
    }
    let bytes = content.as_bytes().to_vec();
    let name = clean.rsplit('/').next().unwrap_or(&clean).to_string();
    let item = StagedChange {
        id: clean.clone(),
        kind: if is_settings { "config" } else { "script" }.into(),
        title: name.clone(),
        target: clean.clone(),
        source: "Luau Script Editor".into(),
        size_bytes: bytes.len() as u64,
        rel_path: clean.clone(),
        bytes,
        rebuild: None,
    };
    v3::stage_push(state, item)?;
    let line_count = content.lines().count().max(1);
    let (balanced, diagnostics) = lint_staged_file(&clean, content);
    Ok(StagedScriptContentDto {
        rel_path: clean,
        name,
        kind: if is_settings { "settings" } else { "luau" }.into(),
        content: content.to_string(),
        size_bytes: content.len() as u64,
        line_count,
        balanced,
        diagnostics,
    })
}

#[allow(dead_code)]
pub fn delete_staged_script_sync(
    state: &StudioState,
    rel_path: &str,
) -> Result<Vec<StagedScriptEntryDto>> {
    let clean = validate_staged_script_path(rel_path)?;
    {
        let mut staged = state.staged.lock().map_err(|e| e.to_string())?;
        let before = staged.len();
        staged.retain(|item| !item.rel_path.replace('\\', "/").eq_ignore_ascii_case(&clean));
        if staged.len() == before {
            return Err(format!("Staged file '{clean}' not found."));
        }
    }
    list_staged_scripts_sync(state)
}

// Wired into lib.rs generate_handler![] on merge.
#[allow(dead_code)]
#[tauri::command]
pub fn studio_list_staged_scripts(
    state: tauri::State<'_, StudioState>,
) -> Result<Vec<StagedScriptEntryDto>> {
    list_staged_scripts_sync(&state)
}

// Wired into lib.rs generate_handler![] on merge.
#[allow(dead_code)]
#[tauri::command]
pub fn studio_read_staged_script(
    rel_path: String,
    state: tauri::State<'_, StudioState>,
) -> Result<StagedScriptContentDto> {
    read_staged_script_sync(&state, &rel_path)
}

// Wired into lib.rs generate_handler![] on merge.
#[allow(dead_code)]
#[tauri::command]
pub fn studio_write_staged_script(
    rel_path: String,
    content: String,
    state: tauri::State<'_, StudioState>,
) -> Result<StagedScriptContentDto> {
    write_staged_script_sync(&state, &rel_path, &content)
}

// Wired into lib.rs generate_handler![] on merge.
#[allow(dead_code)]
#[tauri::command]
pub fn studio_delete_staged_script(
    rel_path: String,
    state: tauri::State<'_, StudioState>,
) -> Result<Vec<StagedScriptEntryDto>> {
    delete_staged_script_sync(&state, &rel_path)
}

// ---------------------------------------------------------------------------
// One-Click Mod Project Preset Wizards (VISE 1.4.0)
// ---------------------------------------------------------------------------

fn validate_preset_mod_id(raw: &str) -> Result<String> {
    let trimmed = raw.trim();
    if trimmed.is_empty()
        || trimmed.len() > 64
        || !trimmed.as_bytes()[0].is_ascii_alphanumeric()
        || !trimmed
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'-' | b'_'))
    {
        return Err(
            "Mod ID must be 1 to 64 ASCII letters, digits, hyphens or underscores, starting with a letter or digit."
                .into(),
        );
    }
    let lower = trimmed.to_ascii_lowercase();
    if matches!(lower.as_str(), "lib" | "examples") || is_windows_device_name(&lower) {
        return Err(format!("'{trimmed}' is a reserved mod ID."));
    }
    Ok(trimmed.to_string())
}

fn sanitize_luau_str(s: &str) -> String {
    s.replace('\\', "\\\\").replace('"', "\\\"").replace(['\r', '\n'], " ")
}

#[allow(dead_code)]
pub fn scaffold_mod_preset_sync(
    state: &StudioState,
    preset_kind: &str,
    mod_id: &str,
    display_name: &str,
) -> Result<ScaffoldPresetResultDto> {
    let clean_id = validate_preset_mod_id(mod_id)?;
    let clean_name = {
        let t = display_name.trim();
        if t.is_empty() {
            clean_id.clone()
        } else {
            t.chars().take(128).collect()
        }
    };
    let kind_norm = preset_kind.trim().to_ascii_lowercase();
    let luau_name = sanitize_luau_str(&clean_name);
    let luau_id = sanitize_luau_str(&clean_id);

    let files_to_stage: Vec<(&str, &str, String)> = match kind_norm.as_str() {
        "luau_script" => {
            let main_luau = format!(
r#"-- {clean_name} ({clean_id})
-- VISE 1.4.0 hot-reloadable Luau script preset

local MOD_ID = (vise.mod and vise.mod.id) or "{luau_id}"
local MOD_NAME = (vise.mod and vise.mod.name) or "{luau_name}"

-- State inside vise.state survives live DevBridge hot-reloads automatically.
local st = vise.hotreload.preserve("core", function()
    return {{
        enabled = true,
        ticks = 0,
        elapsed = 0,
    }}
end)

if vise.hotreload.is_reloading() then
    vise.log(string.format("[%s] hot-reloaded (gen %d, ticks=%d)", MOD_ID, vise.hotreload.generation(), st.ticks))
else
    vise.log(string.format("[%s] %s initialized", MOD_ID, MOD_NAME))
end

vise.on_tick(function(dt)
    if not st.enabled then
        return
    end
    st.ticks += 1
    st.elapsed += dt
    if st.elapsed >= 5.0 then
        st.elapsed = 0
        -- Example: safely query player ped via pcall (16-byte ViseHandle)
        local ok, ped = pcall(vise.native.call, "PLAYER::PLAYER_PED_ID", "->h")
        if ok and ped ~= nil and #ped == 16 then
            -- Add your gameplay logic here.
        end
    end
end)

vise.on_unload(function(reason)
    vise.log(string.format("[%s] unloading (%s)", MOD_ID, tostring(reason)))
end)
"#
            );
            let settings_json = serde_json::to_string_pretty(&serde_json::json!({
                "mod_id": clean_id,
                "display_name": clean_name,
                "enabled": true,
                "tick_interval_ms": 100,
                "debug_log": false,
            }))
            .map_err(|e| e.to_string())?
                + "\n";
            vec![
                ("script", "scripts/main.luau", main_luau),
                ("config", "settings.json", settings_json),
            ]
        }
        "texture_pack" => {
            let tex_guide = format!(
r#"# {clean_name} — `textures/` Folder (VISE 1.4.0)

Drop compiled `.dgtex` (DGTX v2) texture overrides or add-on textures into this `textures/` directory.

## How VISE Loads Textures
- `plugins/vise-textures.asi` scans `packages/{clean_id}/textures/` recursively at startup and serves textures directly through GTA VI 1.0.2.1's DirectStorage `.ttpf` pool reads with zero archive repacking.
- **Replacing stock textures:** Use VISE Studio's **Textures** tab -> select a texture -> **Replace with PNG** -> **Stage Replacement** (uses `ACTION_REPLACE`).
- **Adding new textures for add-on models:** Encode with `ACTION_ADD` (key strictly greater than the target `.ttpf` pool's last key) and list the 64-bit hex keys in `stream/addon/<model>.zft.textures` so `vise-vfs` attaches them to the model's external texture list.
- **Memory budget:** Keep total `.dgtex` assets under the 2 GiB DirectStorage asset tier limit.
"#
            );
            let root_readme = format!(
r#"# {clean_name} (`{clean_id}`)

VISE 1.4.0 DirectStorage Texture Pack scaffolded by VISE Studio.

## Package Layout
```text
{clean_id}/
├── vise.mod.json       # Generated automatically on Install / Export ZIP
├── README.md           # Pack overview & install notes
└── textures/
    ├── README.md       # .dgtex authoring guide
    └── <KEY>.dgtex     # Stage your BC1/BC3/BC5/BC7 .dgtex overrides here
```

## Install
1. Stage `.dgtex` files from **Textures** or **Add-ons -> Override Path Helper**.
2. Open **Staged Mod**, review the **Pre-Ship Conflict Preview**, and click **Install & Push Live** or **Export Mod ZIP**.
"#
            );
            vec![
                ("override", "textures/README.md", tex_guide),
                ("override", "README.md", root_readme),
            ]
        }
        "audio_engine" => {
            let engine_aliases = serde_json::to_string_pretty(&serde_json::json!({
                "schema": "vise.engine_aliases.v1",
                "aliases": {
                    format!("{}_car", clean_id.replace('-', "_")): "comet2"
                }
            }))
            .map_err(|e| e.to_string())?
                + "\n";
            let audio_readme = format!(
r#"# {clean_name} — `audio/` Folder (VISE 1.4.0)

## Declarative Engine Sound Aliases (`audio/engine_aliases.json`)
- Maps add-on vehicle model names (or `0x` 64-bit Murmur3 hashes) to a stock vehicle's engine/exhaust sound (`sultanrs`, `comet2`, `banshee`, etc.).
- Merged cooperatively across packages in `(load_order, id)` order (first package wins per model).

## Custom RPM-Driven Engine Loops (`vise.audio.engine_bind`)
- Place looping `.opus` or `.wav` files (e.g. `idle.opus`, `mid.opus`, `high.opus`) in your script audio path and bind them via `vise.audio.engine_bind(veh, {{ mute_stock_engine = true, loops = ... }})`.
- `mute_stock_engine = true` silences only the vehicle's stock engine/exhaust audio while keeping tires, horn, radio, collisions, and live RPM intact!
"#
            );
            let main_luau = format!(
r#"-- {clean_name} ({clean_id})
-- VISE 1.4.0 custom engine audio preset (`vise.audio.engine_bind` + `audio/engine_aliases.json`)

local MOD_ID = (vise.mod and vise.mod.id) or "{luau_id}"

local st = vise.hotreload.preserve("audio_engine", function()
    return {{
        bind_id = nil,
        bound_veh = nil,
    }}
end)

local ENGINE_LOOPS = {{
    {{ path = "idle.opus", rpm = 900 }},
    {{ path = "mid.opus",  rpm = 3800 }},
    {{ path = "high.opus", rpm = 7600 }},
}}

local function unbind_current()
    if st.bind_id ~= nil then
        pcall(vise.audio.engine_unbind, st.bind_id)
        st.bind_id = nil
        st.bound_veh = nil
    end
end

vise.on_tick(function(_dt)
    local ok_ped, ped = pcall(vise.native.call, "PLAYER::PLAYER_PED_ID", "->h")
    if not ok_ped or ped == nil or #ped ~= 16 then
        unbind_current()
        return
    end

    local ok_veh, veh = pcall(vise.native.call, "PED::GET_VEHICLE_PED_IS_IN", "h,b->h", ped, false)
    if not ok_veh or veh == nil or #veh ~= 16 then
        unbind_current()
        return
    end

    if st.bound_veh ~= veh then
        unbind_current()
        local ok_bind, bind_id = pcall(vise.audio.engine_bind, veh, {{
            mute_stock_engine = true,
            volume = 1.0,
            near = 4.0,
            far = 65.0,
            loops = ENGINE_LOOPS,
        }})
        if ok_bind and bind_id ~= nil then
            st.bind_id = bind_id
            st.bound_veh = veh
            vise.log(string.format("[%s] bound custom engine audio (id=%s)", MOD_ID, tostring(bind_id)))
        end
    end
end)

vise.on_unload(function(_reason)
    unbind_current()
end)
"#
            );
            vec![
                ("audio", "audio/README.md", audio_readme),
                ("audio", "audio/engine_aliases.json", engine_aliases),
                ("script", "scripts/main.luau", main_luau),
            ]
        }
        "gameplay_service" => {
            let service_name = format!("{}.service", clean_id.replace('-', "_"));
            let main_luau = format!(
r#"-- {clean_name} ({clean_id})
-- VISE 1.4.0 cross-mod Gameplay Service provider (`vise.services`)

local MOD_ID = (vise.mod and vise.mod.id) or "{luau_id}"
local SERVICE_NAME = "{service_name}"
local SERVICE_VERSION = "1.0.0"

local st = vise.hotreload.preserve("service_state", function()
    return {{
        enabled = true,
        counter = 0,
        last_update = 0,
    }}
end)

local api = {{
    VERSION = SERVICE_VERSION,
    is_enabled = function()
        return st.enabled
    end,
    set_enabled = function(flag: boolean)
        st.enabled = not not flag
        vise.events.emit(SERVICE_NAME .. ".toggled", {{ enabled = st.enabled }})
        return st.enabled
    end,
    get_status = function()
        return {{
            mod_id = MOD_ID,
            enabled = st.enabled,
            counter = st.counter,
            generation = vise.hotreload.generation(),
        }}
    end,
    ping = function(tag: string?)
        st.counter += 1
        return string.format("pong:%s#%d", tostring(tag or "ok"), st.counter)
    end,
}}

vise.services.register(SERVICE_NAME, SERVICE_VERSION, api)
vise.log(string.format("[%s] registered service '%s' v%s", MOD_ID, SERVICE_NAME, SERVICE_VERSION))

vise.on_tick(function(dt)
    if not st.enabled then
        return
    end
    st.last_update += dt
end)

vise.on_unload(function(reason)
    if reason ~= "reload" then
        vise.services.unregister(SERVICE_NAME)
    end
    vise.log(string.format("[%s] service '%s' unload (%s)", MOD_ID, SERVICE_NAME, tostring(reason)))
end)
"#
            );
            let settings_json = serde_json::to_string_pretty(&serde_json::json!({
                "mod_id": clean_id,
                "display_name": clean_name,
                "service_name": service_name,
                "enabled": true,
                "update_hz": 10,
                "broadcast_events": true,
                "debug_log": false,
            }))
            .map_err(|e| e.to_string())?
                + "\n";
            vec![
                ("script", "scripts/main.luau", main_luau),
                ("config", "settings.json", settings_json),
            ]
        }
        other => {
            return Err(format!(
                "Unsupported preset_kind '{other}'. Expected one of: luau_script, texture_pack, audio_engine, gameplay_service."
            ));
        }
    };

    let mut staged_dtos = Vec::new();
    for (kind, rel, text) in files_to_stage {
        let bytes = text.into_bytes();
        let title = rel.rsplit('/').next().unwrap_or(rel).to_string();
        let item = StagedChange {
            id: rel.to_string(),
            kind: kind.to_string(),
            title,
            target: rel.to_string(),
            source: format!("Preset wizard ({kind_norm})"),
            size_bytes: bytes.len() as u64,
            rel_path: rel.to_string(),
            bytes,
            rebuild: None,
        };
        staged_dtos.push(v3::stage_push(state, item)?);
    }

    let meta = PackageMeta {
        name: Some(clean_name.clone()),
        version: Some("1.0.0".into()),
        author: None,
        load_order: Some(0),
    };
    let pkg_files = v3::build_staged_package_map(state, None, &clean_id, Some(&meta))?;
    let manifest_json = pkg_files
        .get("vise.mod.json")
        .and_then(|b| std::str::from_utf8(b).ok())
        .unwrap_or("{}")
        .to_string();

    let summary = format!(
        "Scaffolded '{}' ({}) — {} file(s) staged.",
        clean_name,
        kind_norm,
        staged_dtos.len()
    );

    Ok(ScaffoldPresetResultDto {
        preset_kind: kind_norm,
        mod_id: clean_id,
        display_name: clean_name,
        manifest_json,
        staged: staged_dtos,
        summary,
    })
}

// Wired into lib.rs generate_handler![] on merge.
#[allow(dead_code)]
#[tauri::command]
pub fn studio_scaffold_mod_preset(
    preset_kind: String,
    mod_id: String,
    display_name: String,
    state: tauri::State<'_, StudioState>,
) -> Result<ScaffoldPresetResultDto> {
    scaffold_mod_preset_sync(&state, &preset_kind, &mod_id, &display_name)
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn labels_validation_matches_package_labels_contract() {
        let good = validate_labels_json(
            "american",
            r#"{"mycar_name": "Pfister Comet Custom", "0x1a2b3c4d": "Vice Tuners"}"#,
        );
        assert!(good.ok, "{:?}", good.errors);
        assert_eq!(good.entry_count, 2);
        assert!(good.entries.iter().any(|e| e.key == "0x1a2b3c4d" && e.hash_hex == "0x1a2b3c4d"));

        let bad = validate_labels_json(
            "american",
            r#"{"has space": "ok", "0x00000000": "zero", "ctrl": "bad\u0007text"}"#,
        );
        assert!(!bad.ok);
        assert!(bad.errors.len() >= 3, "{:?}", bad.errors);

        let long_val = "a".repeat(300);
        let warn = validate_labels_json("french", &json!({ "desc": long_val }).to_string());
        assert!(warn.ok);
        assert!(warn.warnings.iter().any(|w| w.contains("255-byte")));
    }

    #[test]
    fn modshop_validation_supports_v14_items_and_parts() {
        let items_only = r#"{
            "schema": "vise.modshop.v1",
            "id": "mycar",
            "items": [
                { "item": "mycar_item", "copy": "0x6f41c811", "prices": "0x89218095", "kit": "0xde04b879" },
                { "item": "mycar_vented_hood", "copy": "0xae64ac90", "kit": "0x1a2b3c4d", "price": 4500 }
            ]
        }"#;
        let report = validate_modshop_json(items_only);
        assert!(report.ok, "{:?}", report.errors);
        assert_eq!(report.item_count, 2);
        assert_eq!(report.part_count, 0);

        let self_copy = r#"{
            "schema": "vise.modshop.v1",
            "id": "bad_car",
            "items": [{ "item": "0x6f41c811", "copy": "0x6f41c811" }]
        }"#;
        let bad = validate_modshop_json(self_copy);
        assert!(!bad.ok);
        assert!(bad.errors.iter().any(|e| e.contains("must differ")));

        let dup_across = r#"{
            "schema": "vise.modshop.v1",
            "id": "dup_car",
            "items": [{ "item": "shared_item", "copy": "0x6f41c811" }],
            "parts": [{ "id": "shared_item", "slot": "0x7057084c", "price": 100 }]
        }"#;
        let dup = validate_modshop_json(dup_across);
        assert!(!dup.ok);
        assert!(dup.errors.iter().any(|e| e.contains("collides on item hash")));
    }

    #[test]
    fn override_path_helper_computes_correct_vfs_targets() {
        let model = resolve_override_path("stream", "my_car.zft", true);
        assert_eq!(model.target_rel_path, "stream/addon/my_car.zft");
        assert!(model.sidecar_hint.as_deref().unwrap().contains(".like"));

        let audio = resolve_override_path("audio", "engine_v8.awc", false);
        assert_eq!(audio.target_rel_path, "overrides/x64/audio/sfx/engine_v8.awc");

        let mount = resolve_override_path("mount", "common:/data/handling.meta", false);
        assert_eq!(mount.target_rel_path, "overrides/common/data/handling.meta");

        let tex = resolve_override_path("texture", "0x24f99b4113561b3f", false);
        assert_eq!(tex.target_rel_path, "textures/24F99B4113561B3F.dgtex");
    }

    #[test]
    fn package_validator_checks_512mib_512_scripts_labels_and_sidecars() {
        let mut files = BTreeMap::new();
        files.insert(
            "vise.mod.json".into(),
            br#"{"schema":"vise.mod.v1","id":"sample_mod","name":"Sample","version":"1.4.0","entry":"scripts/main.luau"}"#.to_vec(),
        );
        files.insert("scripts/main.luau".into(), b"return {}\n".to_vec());
        files.insert("labels/french.json".into(), br#"{"my_car":"Ma Voiture"}"#.to_vec());
        files.insert("stream/car.zft.like".into(), b"comet\n".to_vec());

        let report = validate_package_map("sample_mod", &files, None);
        assert!(report.ok, "{:?}", report.errors);
        assert_eq!(report.budget.core_bytes_limit, 512 * 1024 * 1024);
        assert_eq!(report.budget.script_limit, 512);
        assert!(report.warnings.iter().any(|w| w.category == "labels" && w.message.contains("american.json")));
        assert!(report.warnings.iter().any(|w| w.category == "vfs" && w.message.contains("stream/addon/")));
    }

    #[test]
    fn disk_validator_tracks_true_file_size_past_4mib_cap() {
        let base = std::env::temp_dir().join(format!("vise-v7-bigfile-{}", std::process::id()));
        let _ = fs::remove_dir_all(&base);
        let dir = base.join("big_pack");
        fs::create_dir_all(dir.join("stream")).unwrap();
        fs::write(
            dir.join("vise.mod.json"),
            br#"{"schema":"vise.mod.v1","id":"big_pack","name":"Big","version":"1.4.0"}"#,
        )
        .unwrap();
        // Create a real > 4 MiB asset file (5 MiB) on disk; old collect_disk_files truncated to 64 bytes!
        let five_mib: u64 = 5 * 1024 * 1024;
        let big_file = fs::File::create(dir.join("stream/huge_car.zft")).unwrap();
        big_file.set_len(five_mib).unwrap();
        drop(big_file);

        let report = validate_package_dir_on_disk(&dir).unwrap();
        assert!(report.ok, "{:?}", report.errors);
        assert_eq!(report.budget.asset_bytes, five_mib);

        // Verify > 512 MiB core cap is caught accurately via actual_sizes without allocating 512 MiB RAM.
        let mut files = BTreeMap::new();
        files.insert(
            "vise.mod.json".into(),
            br#"{"schema":"vise.mod.v1","id":"over_core","name":"Over","version":"1.4.0"}"#.to_vec(),
        );
        files.insert("data/huge.bin".into(), vec![0u8; 64]);
        let mut sizes = BTreeMap::new();
        sizes.insert("vise.mod.json".into(), files["vise.mod.json"].len() as u64);
        sizes.insert("data/huge.bin".into(), MAX_CORE_BYTES + 1024);

        let over = validate_package_map_with_sizes("over_core", &files, Some(&sizes), None);
        assert!(!over.ok);
        assert_eq!(over.budget.core_bytes, MAX_CORE_BYTES + 1024 + files["vise.mod.json"].len() as u64);
        assert!(over.errors.iter().any(|e| e.category == "budget" && e.message.contains("512 MiB")));

        let _ = fs::remove_dir_all(&base);
    }

    #[test]
    fn package_validator_validates_textures_sidecars_and_vpatch_json() {
        let mut good_files = BTreeMap::new();
        good_files.insert(
            "vise.mod.json".into(),
            br#"{"schema":"vise.mod.v1","id":"vpatch_ok","name":"VPatch OK","version":"1.4.0"}"#.to_vec(),
        );
        good_files.insert("stream/addon/custom.zft".into(), b"RSC8".to_vec());
        good_files.insert(
            "stream/addon/custom.zft.textures".into(),
            b"# extra textures\n0x1122334455667788\nAABBCCDD11223344\n".to_vec(),
        );
        good_files.insert(
            "patches/handling.vpatch.json".into(),
            br#"{
                "schema": "vise.xml_patch.v1",
                "id": "drift-pack",
                "target": "common:/data/ai/DefaultVehicleAiHandlingEntry",
                "priority": 100,
                "ops": [
                    { "op": "scale_attr", "xpath": "/CHandlingData/fInitialDriveForce", "attr": "value", "factor": 1.15 },
                    { "op": "bitset_set", "xpath": "/CHandlingData/Flags", "attr": "value", "bit": 12 }
                ]
            }"#.to_vec(),
        );
        let good = validate_package_map("vpatch_ok", &good_files, None);
        assert!(good.ok, "{:?}", good.errors);

        // Broken sidecar + broken vpatch + misplaced vpatch under stream/
        let mut bad_files = BTreeMap::new();
        bad_files.insert(
            "vise.mod.json".into(),
            br#"{"schema":"vise.mod.v1","id":"vpatch_bad","name":"VPatch Bad","version":"1.4.0"}"#.to_vec(),
        );
        bad_files.insert(
            "stream/car.zft.textures".into(),
            b"not-a-hex-key\n".to_vec(),
        );
        bad_files.insert(
            "stream/wrong_place.vpatch.json".into(),
            br#"{"schema":"vise.xml_patch.v1","id":"x","target":"common:/a","ops":[]}"#.to_vec(),
        );
        bad_files.insert(
            "patches/broken.vpatch.json".into(),
            br#"{
                "schema": "wrong.v0",
                "id": "bad",
                "target": "common:/data/test.meta",
                "ops": [
                    { "op": "bitset_set", "xpath": "//Illegal", "attr": "value", "bit": 99 }
                ]
            }"#.to_vec(),
        );
        let bad = validate_package_map("vpatch_bad", &bad_files, None);
        assert!(!bad.ok);
        assert!(bad.errors.iter().any(|e| e.category == "vfs" && e.message.contains("64-bit hex")));
        assert!(bad.errors.iter().any(|e| e.category == "vpatch" && e.message.contains("not stream/")));
        assert!(bad.errors.iter().any(|e| e.category == "vpatch" && e.message.contains("vise.xml_patch.v1")));
        assert!(bad.errors.iter().any(|e| e.category == "vpatch" && e.message.contains("unsupported XPath")));
        assert!(bad.errors.iter().any(|e| e.category == "vpatch" && e.message.contains("0..=63")));
    }

    #[test]
    fn preview_staged_conflicts_reports_cross_mod_collisions() {
        let runner = std::env::temp_dir().join(format!("vise-v7-conflict-{}", std::process::id()));
        let _ = fs::remove_dir_all(&runner);
        fs::create_dir_all(runner.join("packages/existing_mod/patches")).unwrap();
        fs::write(
            runner.join("packages/existing_mod/vise.mod.json"),
            br#"{"schema":"vise.mod.v1","id":"existing_mod","load_order":5}"#,
        )
        .unwrap();
        fs::write(
            runner.join("packages/existing_mod/patches/a.vpatch.json"),
            br#"{"schema":"vise.xml_patch.v1","id":"a","target":"common:/data/handling.meta","priority":10,"ops":[{"op":"set_attr","xpath":"/A/B","attr":"value","value":"1"}]}"#,
        )
        .unwrap();

        let state = StudioState::new();
        v3::stage_push(
            &state,
            StagedChange {
                id: "patches/b.vpatch.json".into(),
                kind: "override".into(),
                title: "b.vpatch.json".into(),
                target: "patches/b.vpatch.json".into(),
                source: "test".into(),
                size_bytes: 120,
                rel_path: "patches/b.vpatch.json".into(),
                bytes: br#"{"schema":"vise.xml_patch.v1","id":"b","target":"common:/data/handling.meta","priority":20,"ops":[{"op":"set_attr","xpath":"/A/B","attr":"value","value":"2"}]}"#.to_vec(),
                rebuild: None,
            },
        )
        .unwrap();

        let report = preview_staged_conflicts_sync(&state, "new_mod", None, Some(&runner)).unwrap();
        assert_eq!(report.scanned_packages, 1);
        assert_eq!(report.conflict_count, 1);
        assert_eq!(report.conflicts[0].category, "patches");
        assert_eq!(report.conflicts[0].other_mod, "existing_mod");

        let _ = fs::remove_dir_all(&runner);
    }

    #[test]
    fn staged_script_editor_crud_path_confinement_and_luau_linter() {
        // Path confinement checks
        assert_eq!(validate_staged_script_path("scripts/main.luau").unwrap(), "scripts/main.luau");
        assert_eq!(validate_staged_script_path(r"scripts\lib\util.luau").unwrap(), "scripts/lib/util.luau");
        assert_eq!(validate_staged_script_path("settings.json").unwrap(), "settings.json");

        for bad in [
            "../evil.luau",
            "scripts/../evil.luau",
            "overrides/main.luau",
            "vise.mod.json",
            "scripts/.hidden.luau",
            "scripts/con.luau",
            "scripts/run.exe",
            "C:\\scripts\\main.luau",
            "scripts/null\0.luau",
        ] {
            assert!(validate_staged_script_path(bad).is_err(), "expected rejection for {bad:?}");
        }

        // CRUD round-trip
        let state = StudioState::new();
        assert!(list_staged_scripts_sync(&state).unwrap().is_empty());

        let wrote = write_staged_script_sync(
            &state,
            "scripts/main.luau",
            "local x = if true then 1 else 2\nvise.on_tick(function(dt)\n    local ok, ped = pcall(vise.native.call, \"PLAYER::PLAYER_PED_ID\", \"->h\")\nend)\n",
        )
        .unwrap();
        assert!(wrote.balanced, "{:?}", wrote.diagnostics);
        assert!(wrote.diagnostics.is_empty(), "{:?}", wrote.diagnostics);

        let wrote_cfg = write_staged_script_sync(&state, "settings.json", "{\n  \"enabled\": true\n}\n").unwrap();
        assert!(wrote_cfg.balanced);
        assert!(write_staged_script_sync(&state, "settings.json", "{ bad json").is_err());

        let list = list_staged_scripts_sync(&state).unwrap();
        assert_eq!(list.len(), 2);
        assert_eq!(list[0].rel_path, "scripts/main.luau");
        assert_eq!(list[1].rel_path, "settings.json");

        let read_back = read_staged_script_sync(&state, "scripts/main.luau").unwrap();
        assert!(read_back.content.contains("PLAYER::PLAYER_PED_ID"));

        let after_del = delete_staged_script_sync(&state, "settings.json").unwrap();
        assert_eq!(after_del.len(), 1);
        assert!(delete_staged_script_sync(&state, "settings.json").is_err());

        // Static linter catches all pitfalls
        let bad_luau = concat!(
            "local ped = get_ped()\n",
            "if ped == 0 then\n",
            "    vise.native.call(\"ENTITY::DOES_ENTITY_EXIST\", \"h->b\", ped)\n",
            "end\n",
            "vise.ui.on_hud(function()\n",
            "    pcall(vise.native.call, \"PLAYER::PLAYER_PED_ID\", \"->h\")\n",
            "end)\n",
            "local broken = (1 + 2\n",
        );
        let (balanced, diags) = lint_luau_source(bad_luau);
        assert!(!balanced);
        assert!(diags.iter().any(|d| d.code == "handle_zero_compare"), "{diags:?}");
        assert!(diags.iter().any(|d| d.code == "native_call_unguarded"), "{diags:?}");
        assert!(diags.iter().any(|d| d.code == "native_on_ui_thread"), "{diags:?}");
        assert!(diags.iter().any(|d| d.code == "unclosed_bracket"), "{diags:?}");

        // > 256 KiB cap
        let huge = "a".repeat(MAX_LUAU_SCRIPT_BYTES + 16);
        let (huge_ok, huge_diags) = lint_luau_source(&huge);
        assert!(!huge_ok);
        assert!(huge_diags.iter().any(|d| d.code == "script_size_cap"));
    }

    #[test]
    fn scaffold_mod_presets_generate_valid_v14_packages() {
        for (preset, expect_paths) in [
            ("luau_script", vec!["scripts/main.luau", "settings.json"]),
            ("texture_pack", vec!["textures/README.md", "README.md"]),
            ("audio_engine", vec!["audio/README.md", "audio/engine_aliases.json", "scripts/main.luau"]),
            ("gameplay_service", vec!["scripts/main.luau", "settings.json"]),
        ] {
            let state = StudioState::new();
            let res = scaffold_mod_preset_sync(&state, preset, "vice_demo", "Vice Demo").unwrap();
            assert_eq!(res.preset_kind, preset);
            assert_eq!(res.mod_id, "vice_demo");
            assert!(res.manifest_json.contains("\"vise.mod.v1\""));
            for path in expect_paths {
                assert!(
                    res.staged.iter().any(|s| s.target == path),
                    "preset {preset} missing {path}: {:?}",
                    res.staged
                );
            }
            let files = v3::build_staged_package_map(&state, None, "vice_demo", None).unwrap();
            let report = validate_package_map("vice_demo", &files, None);
            assert!(report.ok, "preset {preset} validation errors: {:?}", report.errors);

            // Any staged main.luau must pass our Luau static linter cleanly!
            if let Some(bytes) = files.get("scripts/main.luau") {
                let src = std::str::from_utf8(bytes).unwrap();
                let (balanced, diags) = lint_luau_source(src);
                assert!(balanced, "preset {preset} lint errors: {diags:?}");
                assert!(diags.is_empty(), "preset {preset} lint warnings: {diags:?}");
            }
        }

        let state = StudioState::new();
        assert!(scaffold_mod_preset_sync(&state, "unknown_preset", "demo", "Demo").is_err());
        assert!(scaffold_mod_preset_sync(&state, "luau_script", "../bad", "Bad").is_err());
        assert!(scaffold_mod_preset_sync(&state, "luau_script", "con", "Bad").is_err());
    }
}
