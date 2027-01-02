//! VISE Studio 1.5 lossless `.dds` → `.dgtex` staging, `#784` `.textures`
//! sidecar validation/packing, and `entries/entries.json` (`vise.stock_entries.v1`)
//! texture-list merging.
//!
//! Runtime contracts matched verbatim:
//! - `plugins/vise-vfs/src/stream_textures.hpp` (`<= 256 KiB`, `<= 4096` unique
//!   non-zero 64-bit hex keys, `#` comments, UTF-8 BOM, `.zft`/`.zdr`/`.zdd` targets)
//! - `plugins/vise-vfs/src/stock_entries.hpp` (`vise.stock_entries.v1` manifest,
//!   `entries/entries.json`, `"textures": ["0x..."]`)

use std::collections::HashSet;
use std::fs::{self, File};
use std::io::{Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};

use serde::Serialize;
use serde_json::{json, Map, Value};
use vise_ttpf::{self as ttpf, ACTION_ADD, ACTION_REPLACE};

use crate::state::StudioState;
use crate::v3::{self, RebuildJob, StagedChange, StagedChangeDto};

type Result<T> = std::result::Result<T, String>;

pub const MAX_TEXTURES_SIDECAR_BYTES: usize = 256 * 1024;
pub const MAX_TEXTURES_SIDECAR_KEYS: usize = 4096;
pub const STOCK_ENTRIES_SCHEMA: &str = "vise.stock_entries.v1";
pub const STOCK_ENTRIES_MAX_ITEMS: usize = 256;
pub const STOCK_ENTRIES_MAX_BYTES: usize = 1024 * 1024;
const MAX_DDS_READ_BYTES: u64 = 256 * 1024 * 1024;

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct DdsInspectDto {
    pub path: String,
    pub file_name: String,
    pub file_size: u64,
    pub width: u32,
    pub height: u32,
    pub mip_count: u32,
    pub dxgi_format: u32,
    pub format_name: String,
    pub is_dx10: bool,
    pub is_lossless_dgtex: bool,
    pub payload_bytes: usize,
    pub mip_spans: Vec<ttpf::DdsMipSpan>,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct TexturesSidecarValidationDto {
    pub ok: bool,
    pub byte_size: usize,
    pub max_bytes: usize,
    pub key_count: usize,
    pub max_keys: usize,
    pub duplicate_count: usize,
    pub keys: Vec<String>,
    pub errors: Vec<String>,
    pub warnings: Vec<String>,
    pub formatted_text: String,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct StagedDgtexKeyDto {
    pub rel_path: String,
    pub key_hex: String,
    pub pool_rel: String,
    pub action: String,
    pub width: u32,
    pub height: u32,
    pub mip_count: u32,
    pub format_name: String,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct StagedModelSummaryDto {
    pub rel_path: String,
    pub title: String,
    pub ext: String,
    pub texture_keys: Vec<String>,
    pub has_sidecar: bool,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct StagedTextureKeysDto {
    pub dgtex_textures: Vec<StagedDgtexKeyDto>,
    pub models: Vec<StagedModelSummaryDto>,
    pub unique_keys: Vec<String>,
    pub has_entries_json: bool,
}

enum TextureKeySpec {
    Hex(u64),
    Name(String),
}

fn is_windows_device_name(lower: &str) -> bool {
    matches!(lower, "con" | "prn" | "aux" | "nul")
        || (lower.len() == 4
            && (lower.starts_with("com") || lower.starts_with("lpt"))
            && lower.as_bytes()[3].is_ascii_digit()
            && lower.as_bytes()[3] != b'0')
}

fn parse_texture_key_spec(raw: &str) -> Result<TextureKeySpec> {
    let trimmed = raw.trim();
    if trimmed.is_empty() {
        return Err("Enter a texture name or non-zero 64-bit hex key.".into());
    }
    let lower = trimmed.to_ascii_lowercase();
    if let Some(hex) = lower.strip_prefix("0x").or_else(|| {
        (lower.len() == 16 && lower.bytes().all(|b| b.is_ascii_hexdigit()))
            .then_some(lower.as_str())
    }) {
        if hex.is_empty() || hex.len() > 16 || !hex.bytes().all(|b| b.is_ascii_hexdigit()) {
            return Err("Hex texture key must be 1 to 16 hex digits (non-zero).".into());
        }
        let val = u64::from_str_radix(hex, 16)
            .map_err(|_| "Invalid 64-bit hex texture key.".to_string())?;
        if val == 0 {
            return Err("Texture key 0x0000000000000000 is reserved and cannot be used.".into());
        }
        return Ok(TextureKeySpec::Hex(val));
    }
    if lower.len() > 96
        || !lower.as_bytes().first().is_some_and(u8::is_ascii_alphanumeric)
        || !lower.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_')
    {
        return Err("Texture name must be 1–96 ASCII letters, digits or underscores starting with a letter or digit.".into());
    }
    if is_windows_device_name(&lower) {
        return Err(format!("'{lower}' is a reserved Windows device name."));
    }
    Ok(TextureKeySpec::Name(lower))
}

fn pool_shard(pool_rel: &str) -> Option<(u64, u64)> {
    let (stem, _) = pool_rel.rsplit_once('.')?;
    let (prefix, mask) = stem.rsplit_once('_')?;
    let (_, index) = prefix.rsplit_once('_')?;
    Some((index.parse().ok()?, mask.parse().ok()?))
}

fn allocate_pool_add_key(
    spec: &TextureKeySpec,
    last_key: u64,
    pool_rel: &str,
    available: impl Fn(&str, u64) -> bool,
) -> Result<(String, u64)> {
    let shard = pool_shard(pool_rel);
    let fits = |k: u64| k > last_key && shard.is_none_or(|(idx, mask)| (k & mask) == idx);
    match spec {
        TextureKeySpec::Hex(k) => {
            let stem = format!("{k:016X}");
            if fits(*k) && available(&stem, *k) {
                Ok((stem, *k))
            } else {
                Err(format!(
                    "Add key must be free, greater than 0x{last_key:016X}, and match the pool shard."
                ))
            }
        }
        TextureKeySpec::Name(base) => {
            for suffix in 0..1_000_000u32 {
                let name = if suffix == 0 {
                    base.clone()
                } else {
                    format!("{base}_{suffix}")
                };
                let key = vise_hash::murmur3_x64_128_low64(&name);
                if key != 0 && fits(key) && available(&name, key) {
                    return Ok((name, key));
                }
            }
            Err("Could not allocate a free name in this pool shard. Choose another name or an explicit hex key.".into())
        }
    }
}

fn read_etpf_descriptor(path: &Path, etpf_offset: u64, index: usize) -> Result<[u8; 16]> {
    let mut file = File::open(path).map_err(|e| e.to_string())?;
    let mut descriptor = [0u8; 16];
    file.seek(SeekFrom::Start(etpf_offset + 16 + index as u64 * 16))
        .and_then(|_| file.read_exact(&mut descriptor))
        .map_err(|e| e.to_string())?;
    Ok(descriptor)
}

pub fn inspect_dds_file(path: &Path) -> Result<DdsInspectDto> {
    let abs = crate::commands::canonical_path(path)?;
    let meta = fs::metadata(&abs).map_err(|e| format!("{}: {e}", abs.display()))?;
    if meta.len() > MAX_DDS_READ_BYTES {
        return Err(format!("DDS file exceeds 256 MiB limit ({} bytes).", meta.len()));
    }
    let bytes = fs::read(&abs).map_err(|e| format!("{}: {e}", abs.display()))?;
    let info = ttpf::dds::inspect_dds(&bytes).map_err(|e| e.to_string())?;
    let file_name = abs
        .file_name()
        .and_then(|s| s.to_str())
        .unwrap_or("texture.dds")
        .to_string();
    Ok(DdsInspectDto {
        path: abs.display().to_string(),
        file_name,
        file_size: meta.len(),
        width: info.width,
        height: info.height,
        mip_count: info.mip_count,
        dxgi_format: info.dxgi_format,
        format_name: info.format_name,
        is_dx10: info.is_dx10,
        is_lossless_dgtex: info.is_lossless_dgtex,
        payload_bytes: info.payload_bytes,
        mip_spans: info.mip_spans,
    })
}

pub fn stage_dds_dgtex(
    pool_rel: &str,
    texture_key: &str,
    dds_path: &Path,
    action: &str,
    state: &StudioState,
) -> Result<StagedChangeDto> {
    let action_code = match action.trim().to_ascii_lowercase().as_str() {
        "add" | "action_add" | "2" => ACTION_ADD,
        "replace" | "action_replace" | "1" => ACTION_REPLACE,
        other => return Err(format!("Unknown action '{other}' (expected 'add' or 'replace').")),
    };
    let dds_abs = crate::commands::canonical_path(dds_path)?;
    let dds_meta = fs::metadata(&dds_abs).map_err(|e| format!("{}: {e}", dds_abs.display()))?;
    if dds_meta.len() > MAX_DDS_READ_BYTES {
        return Err("DDS file exceeds 256 MiB limit.".into());
    }
    let dds_bytes = fs::read(&dds_abs).map_err(|e| format!("{}: {e}", dds_abs.display()))?;
    let dds_info = ttpf::dds::inspect_dds(&dds_bytes).map_err(|e| e.to_string())?;
    let key_spec = parse_texture_key_spec(texture_key)?;

    let game_dir = v3::game_dir_of(state);
    let trimmed_pool = pool_rel.trim();
    if trimmed_pool.is_empty() {
        return Err("Choose or enter a target .ttpf texture pool path.".into());
    }

    // Locate an on-disk stock pool if available to match exact shard rules and tile mode.
    let candidate_disk_pool: Option<PathBuf> = {
        let direct = Path::new(trimmed_pool);
        if direct.is_file() {
            Some(direct.to_path_buf())
        } else if let Some(ref game) = game_dir {
            let joined = game.join(trimmed_pool.replace('/', "\\"));
            joined.is_file().then_some(joined)
        } else {
            None
        }
    };

    let rel_pool = if let Some(ref disk_pool) = candidate_disk_pool {
        let canon = crate::commands::canonical_path(disk_pool)?;
        ttpf::normalize_pool_rel(&canon.to_string_lossy(), game_dir.as_deref())
            .map_err(|e| e.to_string())?
    } else {
        ttpf::normalize_pool_rel(trimmed_pool, game_dir.as_deref()).map_err(|e| e.to_string())?
    };

    let staged_snapshot = state.staged.lock().map_err(|e| e.to_string())?.clone();
    let (stem, final_key, mode_override) = if let Some(ref pool_abs) = candidate_disk_pool {
        let pool = ttpf::TtpfPool::open(pool_abs).map_err(|e| e.to_string())?;
        let info = pool.info();
        let (_, entries) = pool.list_entries(0, info.texture_count, None, None);
        if action_code == ACTION_ADD {
            let last_key = entries
                .last()
                .ok_or("The stock texture pool is empty.")?
                .key;
            let (stem, key) = allocate_pool_add_key(&key_spec, last_key, &rel_pool, |stem, k| {
                let path = format!("textures/{stem}.dgtex");
                staged_snapshot.iter().all(|item| {
                    let same_path = item.rel_path.eq_ignore_ascii_case(&path);
                    let same_pool = item.target.eq_ignore_ascii_case(&rel_pool);
                    let same_key = item.bytes.get(16..24) == Some(&k.to_le_bytes());
                    if same_path {
                        same_pool && same_key
                    } else {
                        !same_pool || !same_key
                    }
                })
            })?;
            let pending = staged_snapshot
                .iter()
                .filter(|item| {
                    item.target.eq_ignore_ascii_case(&rel_pool)
                        && item.bytes.get(8..12) == Some(&ACTION_ADD.to_le_bytes())
                        && !item.rel_path.eq_ignore_ascii_case(&format!("textures/{stem}.dgtex"))
                })
                .count();
            if info.texture_count + pending >= 0x8000 {
                return Err("This pool has reached the runtime's 32,768-texture limit.".into());
            }
            let donor = entries
                .iter()
                .filter(|e| e.dxgi_format == dds_info.dxgi_format)
                .min_by_key(|e| {
                    e.width.abs_diff(dds_info.width) + e.height.abs_diff(dds_info.height)
                })
                .or_else(|| entries.first());
            let mode = match donor {
                Some(entry) => {
                    let rec = read_etpf_descriptor(pool_abs, info.etpf_offset, entry.index)?;
                    Some(ttpf::descriptor_fields(&rec).6)
                }
                None => None,
            };
            (stem, key, mode)
        } else {
            let key = match &key_spec {
                TextureKeySpec::Hex(k) => *k,
                TextureKeySpec::Name(name) => vise_hash::murmur3_x64_128_low64(name),
            };
            let idx = pool
                .find_by_key(key)
                .ok_or("The replacement key is absent from the stock pool.")?;
            let entry = &entries[idx];
            let rec = read_etpf_descriptor(pool_abs, info.etpf_offset, entry.index)?;
            let mode = ttpf::descriptor_fields(&rec).6;
            (format!("{key:016X}"), key, Some(mode))
        }
    } else {
        match &key_spec {
            TextureKeySpec::Hex(k) => (format!("{k:016X}"), *k, None),
            TextureKeySpec::Name(name) => {
                let k = vise_hash::murmur3_x64_128_low64(name);
                if k == 0 {
                    return Err("Texture name hashes to reserved 0x0000000000000000.".into());
                }
                (name.clone(), k, None)
            }
        }
    };

    let dgtex_bytes = ttpf::dds::dds_to_dgtex(
        &dds_bytes,
        action_code,
        final_key,
        &rel_pool,
        mode_override,
    )
    .map_err(|e| e.to_string())?;

    let rel_path = format!("textures/{stem}.dgtex");
    let mut title = format!("{stem}.dgtex · 0x{final_key:016X}");
    if action_code == ACTION_ADD && matches!(key_spec, TextureKeySpec::Name(_)) {
        title.push_str(&format!(
            " / {}",
            vise_hash::format_hash32(vise_hash::joaat32(&stem))
        ));
    }
    let item = StagedChange {
        id: rel_path.clone(),
        kind: "texture".into(),
        title,
        target: rel_pool,
        source: dds_abs.display().to_string(),
        size_bytes: dgtex_bytes.len() as u64,
        rel_path,
        bytes: dgtex_bytes,
        rebuild: None,
    };
    v3::stage_push(state, item)
}

/// Validates `#784` `.textures` sidecar text verbatim against
/// `plugins/vise-vfs/src/stream_textures.hpp`:
/// - `<= 256 KiB`
/// - `<= 4096` unique non-zero 64-bit hex keys (with or without `0x`)
/// - `#` comments, blank lines, and UTF-8 BOM on line 1 allowed
/// - Zero or malformed keys rejected with 1-based line numbers
pub fn validate_textures_sidecar(raw_text: &str) -> TexturesSidecarValidationDto {
    let byte_size = raw_text.len();
    let mut errors = Vec::new();
    let mut warnings = Vec::new();
    let mut keys = Vec::new();
    let mut seen = HashSet::new();
    let mut duplicate_count = 0usize;
    let mut over_key_cap = false;

    if byte_size > MAX_TEXTURES_SIDECAR_BYTES {
        errors.push(format!(
            "Sidecar is {byte_size} bytes (exceeds 256 KiB limit in stream_textures.hpp)."
        ));
    }

    for (idx, raw_line) in raw_text.split('\n').enumerate() {
        let line_no = idx + 1;
        let mut line = raw_line.split('#').next().unwrap_or("");
        if line_no == 1 {
            line = line.strip_prefix('\u{feff}').unwrap_or(line);
        }
        let line = line.trim_matches([' ', '\t', '\r']);
        if line.is_empty() {
            continue;
        }
        let hex = if line.len() > 2 && (line.starts_with("0x") || line.starts_with("0X")) {
            &line[2..]
        } else {
            line
        };
        let valid_hex = !hex.is_empty()
            && hex.len() <= 16
            && hex.bytes().all(|b| b.is_ascii_hexdigit());
        let parsed_key = if valid_hex {
            u64::from_str_radix(hex, 16).ok()
        } else {
            None
        };
        let Some(key) = parsed_key.filter(|&k| k != 0) else {
            errors.push(format!(
                "Line {line_no} is not a valid non-zero 64-bit hex texture key ('{line}')."
            ));
            continue;
        };
        if !seen.insert(key) {
            duplicate_count += 1;
            continue;
        }
        if keys.len() >= MAX_TEXTURES_SIDECAR_KEYS {
            over_key_cap = true;
            continue;
        }
        keys.push(format!("0x{key:016x}"));
    }

    if over_key_cap {
        errors.push(format!(
            "Sidecar exceeds the {MAX_TEXTURES_SIDECAR_KEYS}-key runtime cap in stream_textures.hpp."
        ));
    }
    if keys.is_empty() && errors.is_empty() {
        errors.push("Sidecar has no texture keys; add at least one non-zero 64-bit hex key.".into());
    }
    if duplicate_count > 0 {
        warnings.push(format!(
            "{duplicate_count} duplicate key{} deduplicated (first-seen order preserved).",
            if duplicate_count == 1 { "" } else { "s" }
        ));
    }

    let formatted_text: String = keys.iter().map(|k| format!("{k}\n")).collect();
    TexturesSidecarValidationDto {
        ok: errors.is_empty(),
        byte_size,
        max_bytes: MAX_TEXTURES_SIDECAR_BYTES,
        key_count: keys.len(),
        max_keys: MAX_TEXTURES_SIDECAR_KEYS,
        duplicate_count,
        keys,
        errors,
        warnings,
        formatted_text,
    }
}

fn is_model_ext(ext: &str) -> bool {
    matches!(ext.to_ascii_lowercase().as_str(), "zft" | "zdr" | "zdd")
}

fn extract_model_texture_keys(item: &StagedChange) -> Vec<u64> {
    let raw_keys = if item.bytes.starts_with(b"RSC8") {
        vise_rsc8::unpack_loose(&item.bytes)
            .ok()
            .and_then(|img| {
                let virt = img.system_bytes.len();
                let mut combined = img.system_bytes;
                combined.extend_from_slice(&img.graphics_bytes);
                vise_vicerpf::model::listed_textures(&combined, virt).ok()
            })
            .unwrap_or_default()
    } else if let Some(ref job) = item.rebuild {
        vise_vicerpf::model::listed_textures(&item.bytes, job.virt as usize).unwrap_or_default()
    } else {
        Vec::new()
    };

    let mut seen = HashSet::new();
    let mut out = Vec::new();
    for key in raw_keys {
        if key == 0
            || key == vise_vicerpf::model::NO_TEXTURE
            || key == vise_vicerpf::model::WHITE_BASE_TEXTURE
        {
            continue;
        }
        if seen.insert(key) {
            out.push(key);
        }
    }
    out
}

pub fn list_staged_texture_keys(state: &StudioState) -> Result<StagedTextureKeysDto> {
    let staged = state.staged.lock().map_err(|e| e.to_string())?.clone();
    let sidecar_paths: HashSet<String> = staged
        .iter()
        .map(|item| item.rel_path.replace('\\', "/").to_ascii_lowercase())
        .filter(|p| p.ends_with(".textures"))
        .collect();
    let has_entries_json = staged
        .iter()
        .any(|item| item.rel_path.replace('\\', "/").eq_ignore_ascii_case("entries/entries.json"));

    let mut dgtex_textures = Vec::new();
    let mut models = Vec::new();
    let mut unique_keys = Vec::new();
    let mut seen_union = HashSet::new();

    for item in &staged {
        let norm_rel = item.rel_path.replace('\\', "/");
        let lower = norm_rel.to_ascii_lowercase();
        if lower.starts_with("textures/") && lower.ends_with(".dgtex") {
            if let Ok(file) = ttpf::read_dgtex(&item.bytes) {
                let (width, height, mip_count, format, _, _, _, _) =
                    ttpf::descriptor_fields(&file.record);
                let key_hex = format!("0x{:016x}", file.key);
                if file.key != 0 && seen_union.insert(file.key) {
                    unique_keys.push(key_hex.clone());
                }
                dgtex_textures.push(StagedDgtexKeyDto {
                    rel_path: norm_rel,
                    key_hex,
                    pool_rel: file.pool_rel,
                    action: if file.action == ACTION_ADD {
                        "add".into()
                    } else {
                        "replace".into()
                    },
                    width,
                    height,
                    mip_count: mip_count.max(1),
                    format_name: ttpf::dds::dxgi_format_name(format),
                });
            }
            continue;
        }

        let ext = norm_rel
            .rsplit_once('.')
            .map(|(_, e)| e.to_ascii_lowercase())
            .unwrap_or_default();
        if is_model_ext(&ext) {
            let keys_u64 = extract_model_texture_keys(item);
            let mut key_strings = Vec::with_capacity(keys_u64.len());
            for k in keys_u64 {
                let hex = format!("0x{k:016x}");
                if seen_union.insert(k) {
                    unique_keys.push(hex.clone());
                }
                key_strings.push(hex);
            }
            let expected_sidecar = format!("{lower}.textures");
            models.push(StagedModelSummaryDto {
                rel_path: norm_rel,
                title: item.title.clone(),
                ext,
                texture_keys: key_strings,
                has_sidecar: sidecar_paths.contains(&expected_sidecar),
            });
        }
    }

    Ok(StagedTextureKeysDto {
        dgtex_textures,
        models,
        unique_keys,
        has_entries_json,
    })
}

fn normalize_model_rel_path(raw: &str) -> Result<(String, String, String)> {
    let cleaned = raw.trim().replace('\\', "/");
    let cleaned = cleaned.trim_start_matches('/');
    if cleaned.is_empty()
        || cleaned.len() > 240
        || cleaned.contains(':')
        || cleaned.chars().any(char::is_control)
        || cleaned.split('/').any(|part| matches!(part, "" | "." | ".."))
    {
        return Err("Enter a valid package-relative model path (e.g. stream/comet.zft or stream/addon/my_car.zft).".into());
    }
    let rel = if cleaned.contains('/') {
        cleaned.to_string()
    } else {
        format!("stream/{cleaned}")
    };
    if !rel.to_ascii_lowercase().starts_with("stream/") {
        return Err("Model path must be under stream/ (e.g. stream/comet.zft or stream/addon/my_car.zft).".into());
    }
    let leaf = rel.rsplit('/').next().unwrap_or(&rel).to_string();
    let (_, ext) = leaf
        .rsplit_once('.')
        .ok_or("Model path must end with .zft, .zdr, or .zdd.")?;
    let ext_lower = ext.to_ascii_lowercase();
    if !is_model_ext(&ext_lower) {
        return Err(format!(
            "Only .zft, .zdr, and .zdd models take a .textures sidecar (got '.{ext_lower}')."
        ));
    }
    Ok((rel, leaf, ext_lower))
}

fn valid_stock_entry_name(s: &str) -> bool {
    let is_numbered = s.len() == 18
        && s.starts_with("0x")
        && s[2..].bytes().all(|b| matches!(b, b'0'..=b'9' | b'a'..=b'f'));
    !s.is_empty()
        && s.len() <= 80
        && !is_numbered
        && !is_windows_device_name(s)
        && s.bytes()
            .all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'_')
}

fn parse_entry_hex64(s: &str) -> Option<u64> {
    let hex = s.strip_prefix("0x").or_else(|| s.strip_prefix("0X"))?;
    if hex.len() != 16 || !hex.bytes().all(|b| b.is_ascii_hexdigit()) {
        return None;
    }
    u64::from_str_radix(hex, 16).ok().filter(|&v| v != 0)
}

fn entry_file_name(obj: &Map<String, Value>) -> Option<String> {
    let ext = obj.get("ext")?.as_str()?;
    if let Some(name) = obj.get("name").and_then(Value::as_str) {
        Some(format!("{name}.{ext}"))
    } else if let Some(key) = obj.get("key").and_then(Value::as_str) {
        Some(format!("{}.{ext}", key.to_ascii_lowercase()))
    } else {
        None
    }
}

fn merge_entries_json(
    existing_bytes: Option<&[u8]>,
    model_leaf: &str,
    ext: &str,
    new_keys: &[String],
    rebuild_hint: Option<&RebuildJob>,
) -> Result<Vec<u8>> {
    let mut root_obj = match existing_bytes {
        Some(bytes) => {
            let text = std::str::from_utf8(bytes)
                .map_err(|_| "Staged entries/entries.json is not valid UTF-8.".to_string())?;
            let val: Value = serde_json::from_str(text.trim_start_matches('\u{feff}'))
                .map_err(|e| format!("Staged entries/entries.json is malformed JSON: {e}"))?;
            let mut obj = val
                .as_object()
                .cloned()
                .ok_or("Staged entries/entries.json must be a JSON object.")?;
            obj.insert("schema".into(), Value::String(STOCK_ENTRIES_SCHEMA.into()));
            obj
        }
        None => {
            let mut obj = Map::new();
            obj.insert("schema".into(), Value::String(STOCK_ENTRIES_SCHEMA.into()));
            obj.insert("entries".into(), Value::Array(Vec::new()));
            obj
        }
    };

    let entries = root_obj
        .entry("entries".to_string())
        .or_insert_with(|| Value::Array(Vec::new()))
        .as_array_mut()
        .ok_or("entries/entries.json 'entries' field must be an array.")?;

    let target_lower = model_leaf.to_ascii_lowercase();
    let stem_lower = model_leaf
        .rsplit_once('.')
        .map(|(s, _)| s.to_ascii_lowercase())
        .unwrap_or_else(|| target_lower.clone());

    let mut matched = false;
    for entry in entries.iter_mut() {
        let Some(obj) = entry.as_object_mut() else {
            continue;
        };
        let matches_leaf = entry_file_name(obj)
            .is_some_and(|fname| fname.eq_ignore_ascii_case(&target_lower));
        if !matches_leaf {
            continue;
        }
        let mut merged = Vec::new();
        let mut seen = HashSet::new();
        if let Some(existing) = obj.get("textures").and_then(Value::as_array) {
            for val in existing {
                if let Some(s) = val.as_str() {
                    if let Some(k) = parse_entry_hex64(s) {
                        if seen.insert(k) && merged.len() < MAX_TEXTURES_SIDECAR_KEYS {
                            merged.push(Value::String(format!("0x{k:016x}")));
                        }
                    }
                }
            }
        }
        for key_str in new_keys {
            if let Some(k) = parse_entry_hex64(key_str) {
                if seen.insert(k) && merged.len() < MAX_TEXTURES_SIDECAR_KEYS {
                    merged.push(Value::String(format!("0x{k:016x}")));
                }
            }
        }
        obj.insert("textures".into(), Value::Array(merged));
        matched = true;
        break;
    }

    if !matched {
        if entries.len() >= STOCK_ENTRIES_MAX_ITEMS {
            return Err(format!(
                "entries/entries.json already has {STOCK_ENTRIES_MAX_ITEMS} entries (runtime cap)."
            ));
        }
        let mut decl = Map::new();
        let entry_key: u64;
        if let Some(k) = parse_entry_hex64(&stem_lower) {
            decl.insert("key".into(), Value::String(format!("0x{k:016x}")));
            entry_key = k;
        } else if valid_stock_entry_name(&stem_lower) {
            let mut candidate = stem_lower.clone();
            let mut candidate_key = vise_hash::murmur3_x64_128_low64(&candidate);
            if rebuild_hint.is_some_and(|job| job.name == candidate_key) {
                candidate = format!("{stem_lower}_addon");
                if candidate.len() > 80 {
                    candidate.truncate(80);
                }
                candidate_key = vise_hash::murmur3_x64_128_low64(&candidate);
            }
            decl.insert("name".into(), Value::String(candidate));
            entry_key = candidate_key;
        } else {
            let h = vise_hash::murmur3_x64_128_low64(&stem_lower).max(1);
            decl.insert("key".into(), Value::String(format!("0x{h:016x}")));
            entry_key = h;
        }

        let (from_key, archive_file) = if let Some(job) = rebuild_hint {
            let file_name = job
                .chain
                .first()
                .and_then(|p| p.rsplit(['\\', '/']).next())
                .filter(|f| f.to_ascii_lowercase().ends_with(".rpf"))
                .unwrap_or("levels.rpf")
                .to_string();
            let from = if job.name != 0 && job.name != entry_key {
                job.name
            } else {
                entry_key ^ 1
            };
            (from, file_name)
        } else {
            // Ensure `from != entry_key` and non-zero so the manifest passes strict schema checks.
            let placeholder_from = if entry_key == 1 { 2 } else { entry_key ^ 1 };
            (placeholder_from, "levels.rpf".to_string())
        };

        decl.insert("ext".into(), Value::String(ext.to_string()));
        decl.insert("from".into(), Value::String(format!("0x{from_key:016x}")));
        decl.insert("file".into(), Value::String(archive_file));
        decl.insert(
            "textures".into(),
            Value::Array(new_keys.iter().cloned().map(Value::String).collect()),
        );
        if rebuild_hint.is_none() {
            decl.insert(
                "note".into(),
                json!("Update 'from' and 'file' to the stock donor entry when cloning from a game RPF."),
            );
        }
        entries.push(Value::Object(decl));
    }

    let formatted = serde_json::to_string_pretty(&Value::Object(root_obj))
        .map_err(|e| e.to_string())?
        + "\n";
    let bytes = formatted.into_bytes();
    if bytes.len() > STOCK_ENTRIES_MAX_BYTES {
        return Err("entries/entries.json exceeds the 1 MiB runtime limit.".into());
    }
    Ok(bytes)
}

pub fn stage_textures_sidecar(
    model_rel_path: &str,
    keys: &[String],
    also_entries_json: bool,
    state: &StudioState,
) -> Result<Vec<StagedChangeDto>> {
    let (norm_model, model_leaf, ext) = normalize_model_rel_path(model_rel_path)?;
    let raw_joined = keys.join("\n");
    let validation = validate_textures_sidecar(&raw_joined);
    if !validation.ok {
        return Err(validation.errors.join(" "));
    }

    let sidecar_rel = format!("{norm_model}.textures");
    let sidecar_bytes = validation.formatted_text.into_bytes();
    let sidecar_item = StagedChange {
        id: sidecar_rel.clone(),
        kind: "override".into(),
        title: format!("{model_leaf}.textures"),
        target: format!(
            "{} texture key{}",
            validation.key_count,
            if validation.key_count == 1 { "" } else { "s" }
        ),
        source: "Sidecar packer (#784)".into(),
        size_bytes: sidecar_bytes.len() as u64,
        rel_path: sidecar_rel,
        bytes: sidecar_bytes,
        rebuild: None,
    };

    let mut results = Vec::with_capacity(if also_entries_json { 2 } else { 1 });
    results.push(v3::stage_push(state, sidecar_item)?);

    if also_entries_json {
        let (existing_entries, rebuild_hint) = {
            let staged = state.staged.lock().map_err(|e| e.to_string())?;
            let existing = staged
                .iter()
                .find(|item| {
                    item.rel_path
                        .replace('\\', "/")
                        .eq_ignore_ascii_case("entries/entries.json")
                })
                .map(|item| item.bytes.clone());
            let hint = staged
                .iter()
                .find(|item| {
                    item.rel_path.replace('\\', "/").eq_ignore_ascii_case(&norm_model)
                        || item.title.eq_ignore_ascii_case(&model_leaf)
                })
                .and_then(|item| item.rebuild.clone());
            (existing, hint)
        };
        let merged_bytes = merge_entries_json(
            existing_entries.as_deref(),
            &model_leaf,
            &ext,
            &validation.keys,
            rebuild_hint.as_ref(),
        )?;
        let entries_item = StagedChange {
            id: "entries/entries.json".into(),
            kind: "override".into(),
            title: "entries.json".into(),
            target: format!("vise.stock_entries.v1 ({model_leaf})"),
            source: "Sidecar packer (#784)".into(),
            size_bytes: merged_bytes.len() as u64,
            rel_path: "entries/entries.json".into(),
            bytes: merged_bytes,
            rebuild: None,
        };
        results.push(v3::stage_push(state, entries_item)?);
    }

    Ok(results)
}

#[tauri::command]
pub async fn studio_inspect_dds(path: String) -> Result<DdsInspectDto> {
    tauri::async_runtime::spawn_blocking(move || inspect_dds_file(Path::new(&path)))
        .await
        .map_err(|e| e.to_string())?
}

#[tauri::command]
pub async fn studio_stage_dds_dgtex(
    pool_rel: String,
    texture_key: String,
    dds_path: String,
    action: String,
    state: tauri::State<'_, StudioState>,
) -> Result<StagedChangeDto> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        stage_dds_dgtex(&pool_rel, &texture_key, Path::new(&dds_path), &action, &state)
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
pub fn studio_validate_textures_sidecar(raw_text: String) -> TexturesSidecarValidationDto {
    validate_textures_sidecar(&raw_text)
}

#[tauri::command]
pub fn studio_list_staged_texture_keys(
    state: tauri::State<'_, StudioState>,
) -> Result<StagedTextureKeysDto> {
    list_staged_texture_keys(&state)
}

#[tauri::command]
pub fn studio_stage_textures_sidecar(
    model_rel_path: String,
    keys: Vec<String>,
    also_entries_json: bool,
    state: tauri::State<'_, StudioState>,
) -> Result<Vec<StagedChangeDto>> {
    stage_textures_sidecar(&model_rel_path, &keys, also_entries_json, &state)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicU64, Ordering};

    fn temp_dds_path(tag: &str) -> PathBuf {
        static SEQ: AtomicU64 = AtomicU64::new(1);
        let id = SEQ.fetch_add(1, Ordering::Relaxed);
        std::env::temp_dir().join(format!("vise_studio_v8_{tag}_{}_{id}.dds", std::process::id()))
    }

    fn synthetic_bc7_dds(width: u32, height: u32, mips: u32) -> Vec<u8> {
        let mut out = vec![0u8; 128];
        out[0..4].copy_from_slice(b"DDS ");
        out[4..8].copy_from_slice(&124u32.to_le_bytes());
        out[8..12].copy_from_slice(&0x0002_1007u32.to_le_bytes());
        out[12..16].copy_from_slice(&height.to_le_bytes());
        out[16..20].copy_from_slice(&width.to_le_bytes());
        out[28..32].copy_from_slice(&mips.to_le_bytes());
        out[76..80].copy_from_slice(&32u32.to_le_bytes());
        out[80..84].copy_from_slice(&4u32.to_le_bytes());
        out[84..88].copy_from_slice(b"DX10");
        out.extend_from_slice(&ttpf::BC7_UNORM.to_le_bytes());
        out.extend_from_slice(&3u32.to_le_bytes());
        out.extend_from_slice(&0u32.to_le_bytes());
        out.extend_from_slice(&1u32.to_le_bytes());
        out.extend_from_slice(&0u32.to_le_bytes());
        for level in 0..mips {
            let mw = (width >> level).max(1);
            let mh = (height >> level).max(1);
            let rgba = vec![192u8; (mw * mh * 4) as usize];
            out.extend_from_slice(&ttpf::encode_bc7(&rgba, mw, mh).unwrap());
        }
        out
    }

    #[test]
    fn sidecar_validation_enforces_784_contract() {
        let good = "\u{feff}# header comment\n\n0x0123456789ABCDEF # inline\n  abcdef0123456789  \n0x0123456789abcdef\n";
        let res = validate_textures_sidecar(good);
        assert!(res.ok, "{:?}", res.errors);
        assert_eq!(res.key_count, 2);
        assert_eq!(res.duplicate_count, 1);
        assert_eq!(
            res.keys,
            vec!["0x0123456789abcdef".to_string(), "0xabcdef0123456789".to_string()]
        );
        assert_eq!(
            res.formatted_text,
            "0x0123456789abcdef\n0xabcdef0123456789\n"
        );

        // Zero key rejected
        let zero = validate_textures_sidecar("0x0000000000000000\n");
        assert!(!zero.ok);
        assert!(zero.errors.iter().any(|e| e.contains("Line 1")));

        // Bare 0x and malformed keys rejected
        let bad = validate_textures_sidecar("0x\nnot_hex\n0x1234567890abcdef0\n");
        assert!(!bad.ok);
        assert_eq!(bad.errors.len(), 3);

        // Empty / comments only rejected
        let empty = validate_textures_sidecar("# only comments\n   \n");
        assert!(!empty.ok);
        assert!(empty.errors.iter().any(|e| e.contains("no texture keys")));

        // > 4096 unique keys rejected
        let too_many: String = (1u64..=4097).map(|i| format!("0x{i:016x}\n")).collect();
        let over_keys = validate_textures_sidecar(&too_many);
        assert!(!over_keys.ok);
        assert!(over_keys.errors.iter().any(|e| e.contains("4096")));

        // > 256 KiB rejected
        let huge = "#".repeat(MAX_TEXTURES_SIDECAR_BYTES + 1) + "\n0x1\n";
        let over_bytes = validate_textures_sidecar(&huge);
        assert!(!over_bytes.ok);
        assert!(over_bytes.errors.iter().any(|e| e.contains("256 KiB")));
    }

    #[test]
    fn inspect_and_stage_dds_then_scan_and_stage_sidecar_and_entries_json() {
        let state = StudioState::new();
        let dds_path = temp_dds_path("bc7_livery");
        let dds_bytes = synthetic_bc7_dds(16, 16, 3);
        fs::write(&dds_path, &dds_bytes).unwrap();

        // 1. Inspect DDS
        let inspected = inspect_dds_file(&dds_path).unwrap();
        assert_eq!((inspected.width, inspected.height, inspected.mip_count), (16, 16, 3));
        assert_eq!(inspected.dxgi_format, ttpf::BC7_UNORM);
        assert!(inspected.is_dx10);
        assert!(inspected.is_lossless_dgtex);

        // 2. Stage lossless DGTEX
        let staged_tex = stage_dds_dgtex(
            r"data\ttdb\vehicles\ttdb_vehicles.ttpf",
            "0x1234abcd5678ef01",
            &dds_path,
            "add",
            &state,
        )
        .unwrap();
        assert_eq!(staged_tex.kind, "texture");
        assert!(staged_tex.title.contains("1234ABCD5678EF01"));

        // 3. Stage a dummy .zft model so scanner sees both dgtex and model
        let _ = v3::stage_push(
            &state,
            StagedChange {
                id: "stream/addon/comet_custom.zft".into(),
                kind: "model".into(),
                title: "comet_custom.zft".into(),
                target: "stream/addon".into(),
                source: "test".into(),
                size_bytes: 16,
                rel_path: "stream/addon/comet_custom.zft".into(),
                bytes: vec![0u8; 16],
                rebuild: None,
            },
        )
        .unwrap();

        let scanned = list_staged_texture_keys(&state).unwrap();
        assert_eq!(scanned.dgtex_textures.len(), 1);
        assert_eq!(scanned.dgtex_textures[0].key_hex, "0x1234abcd5678ef01");
        assert_eq!(scanned.dgtex_textures[0].action, "add");
        assert_eq!(scanned.models.len(), 1);
        assert_eq!(scanned.models[0].rel_path, "stream/addon/comet_custom.zft");
        assert!(!scanned.models[0].has_sidecar);
        assert_eq!(scanned.unique_keys, vec!["0x1234abcd5678ef01"]);

        // 4. Stage sidecar + entries/entries.json
        let staged_sidecar = stage_textures_sidecar(
            "stream/addon/comet_custom.zft",
            &["0x1234abcd5678ef01".into(), "0xFEDCBA9876543210".into()],
            true,
            &state,
        )
        .unwrap();
        assert_eq!(staged_sidecar.len(), 2);
        assert_eq!(staged_sidecar[0].title, "comet_custom.zft.textures");
        assert_eq!(staged_sidecar[1].title, "entries.json");

        // Verify entries/entries.json merges instead of clobbering on second call
        let _ = stage_textures_sidecar(
            "stream/addon/comet_custom.zft",
            &["0x00000000000000AA".into()],
            true,
            &state,
        )
        .unwrap();

        let entries_bytes = state
            .staged
            .lock()
            .unwrap()
            .iter()
            .find(|i| i.rel_path == "entries/entries.json")
            .unwrap()
            .bytes
            .clone();
        let parsed_json: Value = serde_json::from_slice(&entries_bytes).unwrap();
        assert_eq!(parsed_json["schema"], STOCK_ENTRIES_SCHEMA);
        let entry = &parsed_json["entries"][0];
        assert_eq!(entry["name"], "comet_custom");
        assert_eq!(entry["ext"], "zft");
        let textures = entry["textures"].as_array().unwrap();
        assert_eq!(textures.len(), 3);
        assert_eq!(textures[0], "0x1234abcd5678ef01");
        assert_eq!(textures[1], "0xfedcba9876543210");
        assert_eq!(textures[2], "0x00000000000000aa");

        // Scanner now sees has_sidecar = true and has_entries_json = true
        let scanned_after = list_staged_texture_keys(&state).unwrap();
        assert!(scanned_after.models[0].has_sidecar);
        assert!(scanned_after.has_entries_json);

        // Reject non-model extension for sidecar
        assert!(stage_textures_sidecar("stream/foo.ztd", &["0x1".into()], false, &state).is_err());
        // Reject path traversal
        assert!(stage_textures_sidecar("../evil.zft", &["0x1".into()], false, &state).is_err());

        // Named add-on DDS staging + replace action validation
        let named = stage_dds_dgtex(
            "data/ttdb/props/ttdb_props.ttpf",
            "custom_decal",
            &dds_path,
            "add",
            &state,
        )
        .unwrap();
        assert!(named.title.contains("custom_decal.dgtex"));
        assert!(stage_dds_dgtex("data/ttdb/props/ttdb_props.ttpf", "0x1", &dds_path, "bogus", &state).is_err());

        let _ = fs::remove_file(&dds_path);
    }
}
