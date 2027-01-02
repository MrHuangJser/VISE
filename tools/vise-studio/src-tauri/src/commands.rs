//! Tauri command surface for the VISE Studio v2 IPC contract.
//! Handlers are also callable from `--self-test` without a webview.

use std::cmp::Ordering;
use std::fs::{self, File};
use std::io::{Read, Seek, SeekFrom};
use std::path::{Component, Path, PathBuf};
use std::sync::Arc;
use crate::state::{DevBridgeConfig, StudioState, APP_VERSION};

use serde::Serialize;
use tauri::State;
use vise_clip::inspect_mrf;
use vise_drawable::{inspect_drawable, parse_obj_to_mesh};
use vise_gltf::{export_glb, import_glb};
use vise_hash::{hash64_ascii_lower, joaat32};
use vise_meta::{
    detect_magic, inspect_zbn, inspect_zmap, inspect_ztyp, psin_to_meta_tree, rbf0_to_meta_tree,
};
use vise_push::{detect_runners, DevBridgeSettings};
use vise_rsc8::parse_header as parse_rsc8;
use vise_rpf9::{parse_header as parse_rpf_header, parse_plain, read_hex_preview, report_file, scan_nested_rpf9, NoKey, TocKeySource};
use vise_studio_api::MeshBuffers;
use vise_ttpf::{
    decode_dgtex_to_rgba, descriptor_fields, read_dgtex, rgba_to_dgtex, ACTION_REPLACE, BC1_UNORM,
    BC1_UNORM_SRGB, BC3_UNORM, BC3_UNORM_SRGB, BC5_SNORM, BC5_UNORM, BC7_UNORM, BC7_UNORM_SRGB,
};

use crate::state::{lock_err, TtpfCache, GAME_BUILD};

fn e<T: ToString>(err: T) -> String {
    err.to_string()
}

const HEX_PAGE_MAX: usize = 4096;
const TEXT_PREVIEW_MAX: usize = 128 * 1024;
const META_READ_MAX: u64 = 8 * 1024 * 1024;
const NESTED_SCAN: u64 = 32 * 1024 * 1024;

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct RunnerDto {
    pub id: String,
    pub label: String,
    pub version: String,
    pub path: String,
    pub game_dir: Option<String>,
    pub mods_dir: Option<String>,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct QuickPlace {
    pub id: String,
    pub label: String,
    pub path: String,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct BootstrapResponse {
    pub version: String,
    pub build: String,
    pub runners: Vec<RunnerDto>,
    pub game_dir: Option<String>,
    pub default_root: Option<String>,
    pub quick_places: Vec<QuickPlace>,
    pub exe_found: bool,
    pub rpf_unlocked: bool,
    pub rpf_status: String,
    pub rpf_count: usize,
    pub ttpf_count: usize,
    pub featured_models: Vec<crate::v3::FeaturedModel>,
    pub ttpf_pools: Vec<crate::v3::TtpfPoolDto>,
    pub rpf_archives: Vec<crate::v3::RpfArchiveDto>,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Crumb {
    pub label: String,
    pub path: String,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct DirEntryDto {
    pub name: String,
    pub path: String,
    pub is_dir: bool,
    pub ext: String,
    pub kind: String,
    pub size: u64,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct DirectoryListing {
    pub cwd: String,
    pub parent: Option<String>,
    pub breadcrumbs: Vec<Crumb>,
    pub entries: Vec<DirEntryDto>,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct SummaryField {
    pub label: String,
    pub value: String,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct OpenEntryDto {
    pub name: String,
    pub hash64: String,
    pub is_dir: bool,
    pub offset: u64,
    pub stored_size: u64,
    pub uncompressed_size: u64,
    pub codec: String,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct NestedArchiveDto {
    pub offset: u64,
    pub entry_count: u32,
    pub toc_size: u32,
    pub crypt_flag: u8,
    pub is_encrypted: bool,
    pub platform: String,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct RpfInspectDto {
    pub entry_count: u32,
    pub toc_size: u32,
    pub crypt_flag: u8,
    pub is_encrypted: bool,
    pub platform: String,
    pub open_entries: Vec<OpenEntryDto>,
    pub nested_archives: Vec<NestedArchiveDto>,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct TtpfPoolInfoDto {
    pub path: String,
    pub file_size: u64,
    pub magic: String,
    pub version: u32,
    pub platform: String,
    pub chunk_count: usize,
    pub texture_count: usize,
    pub etpf_offset: u64,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct AssetInspection {
    pub path: String,
    pub name: String,
    pub ext: String,
    pub kind: String,
    pub size: u64,
    pub joaat32: String,
    pub hash64: String,
    pub magic: Option<String>,
    pub version: Option<String>,
    pub platform: Option<String>,
    pub summary_fields: Vec<SummaryField>,
    pub rpf: Option<RpfInspectDto>,
    pub ttpf: Option<TtpfPoolInfoDto>,
    pub text_preview: Option<String>,
    pub hex_offset: u64,
    pub hex_bytes: Vec<u8>,
    pub detail_error: Option<String>,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct HexPage {
    pub path: String,
    pub offset: u64,
    pub total_size: u64,
    pub bytes: Vec<u8>,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct TtpfEntryDto {
    pub index: usize,
    pub key_hex: String,
    pub width: u32,
    pub height: u32,
    pub mip_count: u8,
    pub dxgi_format: u32,
    pub format_name: String,
    pub byte_size: u64,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct TtpfEntryPage {
    pub total: usize,
    pub offset: usize,
    pub limit: usize,
    pub formats: Vec<String>,
    pub entries: Vec<TtpfEntryDto>,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ExportResult {
    pub saved: bool,
    pub path: Option<String>,
    pub width: u32,
    pub height: u32,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct HashResult {
    pub input: String,
    pub joaat32: String,
    pub hash64: String,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct DevBridgeStatus {
    pub connected: bool,
    pub endpoint: String,
    pub detail: String,
}

fn field(label: &str, value: impl ToString) -> SummaryField {
    SummaryField {
        label: label.into(),
        value: value.to_string(),
    }
}

fn hex32(v: u32) -> String {
    format!("0x{v:08x}")
}

fn hex64(v: u64) -> String {
    format!("0x{v:016x}")
}

fn strip_verbatim(path: PathBuf) -> PathBuf {
    let text = path.display().to_string();
    let trimmed = text
        .strip_prefix(r"\\?\UNC\")
        .map(|rest| format!(r"\\{rest}"))
        .or_else(|| text.strip_prefix(r"\\?\").map(|rest| rest.to_string()));
    match trimmed {
        Some(plain) => PathBuf::from(plain),
        None => path,
    }
}

pub(crate) fn canonical_path(path: &Path) -> Result<PathBuf, String> {
    let canon = fs::canonicalize(path).map_err(|err| format!("{}: {err}", path.display()))?;
    Ok(strip_verbatim(canon))
}

fn display_path(path: &Path) -> String {
    path.display().to_string()
}

fn file_ext(name: &str) -> String {
    Path::new(name)
        .extension()
        .and_then(|s| s.to_str())
        .unwrap_or("")
        .to_ascii_lowercase()
}

fn kind_for(is_dir: bool, ext: &str) -> String {
    if is_dir {
        return "folder".into();
    }
    match ext {
        "rpf" => "rpf9",
        "ttpf" => "ttpf",
        "dgtex" => "dgtex",
        "glb" | "gltf" | "obj" | "zdr" | "zdd" | "zft" => "model",
        "zmap" | "ztyp" | "zmt" | "mrf" | "zbn" | "psin" => "meta",
        "png" | "jpg" | "jpeg" | "webp" | "bmp" | "tga" => "image",
        "luau" | "lua" => "script",
        "json" | "xml" | "ini" | "txt" | "md" | "toml" | "yaml" | "yml" | "cfg" => "text",
        _ => "other",
    }
    .into()
}

fn runner_label(id: &str, version: &str) -> String {
    let name = match id {
        "darner-native" => "Darner Native",
        "vodka" => "VODKA",
        "tequila" => "Tequila",
        "bogdy" => "Bogdy",
        "larpcity" => "LarpCity",
        "revictory" => "ReVIctory",
        "anachronic" => "Anachronic",
        "lmb" => "LMB",
        "hustler" => "Hustler",
        "cointosser" => "CoinTosser",
        "larpsandwich" => "LarpSandwich",
        "custom" => "Custom",
        other => other,
    };
    format!("{name} ({version})")
}

fn existing_dir(path: &str) -> Option<String> {
    let path = path.trim();
    if path.is_empty() {
        return None;
    }
    let p = Path::new(path);
    if !p.is_dir() {
        return None;
    }
    canonical_path(p).ok().map(|c| display_path(&c))
}

fn manager_game_dir() -> Option<String> {
    let local = std::env::var_os("LOCALAPPDATA")?;
    let path = PathBuf::from(local).join("VISE").join("manager-settings.json");
    let text = fs::read_to_string(path).ok()?;
    let value: serde_json::Value = serde_json::from_str(&text).ok()?;
    let raw = value.get("game_dir").or_else(|| value.get("gameDir"))?.as_str()?;
    existing_dir(raw)
}

fn prefer_build(candidates: impl IntoIterator<Item = String>) -> Option<String> {
    let items: Vec<String> = candidates.into_iter().collect();
    items
        .iter()
        .find(|p| p.contains("1.0.2.1"))
        .cloned()
        .or_else(|| items.into_iter().next())
}

pub(crate) fn bootstrap_base(game_override: Option<String>) -> BootstrapResponse {
    let detected = detect_runners();
    let mut game_candidates = Vec::new();
    for runner in &detected {
        if let Some(dir) = runner.game_dir.as_deref().and_then(existing_dir) {
            game_candidates.push(dir);
        }
        if runner.runner_id == "game" {
            if let Some(dir) = existing_dir(&runner.path) {
                game_candidates.push(dir);
            }
        }
    }
    if let Some(dir) = manager_game_dir() {
        game_candidates.push(dir);
    }
    let game_dir = game_override.clone().or_else(|| {
        if let Some(hint) = crate::v3::hint_game() {
            game_candidates.push(display_path(&hint));
        }
        prefer_build(game_candidates)
    });

    let mut runners = Vec::new();
    for runner in detected {
        if runner.runner_id == "game" {
            continue;
        }
        let Some(path) = existing_dir(&runner.path) else {
            continue;
        };
        let mods = {
            let candidate = Path::new(&path).join("mods");
            existing_dir(&display_path(&candidate))
        };
        let game = game_override.clone().or_else(|| {
            runner.game_dir.as_deref().and_then(existing_dir).or_else(|| game_dir.clone())
        });
        runners.push(RunnerDto {
            id: runner.runner_id.clone(),
            label: runner_label(&runner.runner_id, &runner.version),
            version: runner.version,
            path,
            game_dir: game,
            mods_dir: mods,
        });
    }

    let default_root = game_dir.clone().or_else(|| runners.first().map(|r| r.path.clone()));
    let mut quick_places = Vec::new();
    if let Some(game) = game_dir.clone() {
        quick_places.push(QuickPlace {
            id: "game".into(),
            label: "Game Install".into(),
            path: game.clone(),
        });
        if let Some(ttdb) = existing_dir(&display_path(&Path::new(&game).join("data").join("ttdb"))) {
            quick_places.push(QuickPlace {
                id: "ttdb".into(),
                label: "Texture Pools".into(),
                path: ttdb,
            });
        }
    }
    if let Some(mods) = runners.first().and_then(|r| r.mods_dir.clone()) {
        quick_places.push(QuickPlace {
            id: "mods".into(),
            label: "Runner Mods".into(),
            path: mods,
        });
    }

    BootstrapResponse {
        version: APP_VERSION.into(),
        build: GAME_BUILD.into(),
        runners,
        game_dir,
        default_root,
        quick_places,
        exe_found: false,
        rpf_unlocked: false,
        rpf_status: String::new(),
        rpf_count: 0,
        ttpf_count: 0,
        featured_models: Vec::new(),
        ttpf_pools: Vec::new(),
        rpf_archives: Vec::new(),
    }
}

pub fn studio_bootstrap_owned(state: &crate::state::StudioState) -> BootstrapResponse {
    let over = state.game_override.lock().ok().and_then(|g| g.as_ref().map(|p| display_path(p)));
    let mut boot = bootstrap_base(over);
    if let Some(dir) = boot.game_dir.clone() {
        let extra = crate::v3::extras(state, Some(Path::new(&dir)));
        boot.exe_found = extra.exe_found;
        boot.rpf_unlocked = extra.rpf_unlocked;
        boot.rpf_status = extra.rpf_status;
        boot.rpf_count = extra.rpf_count;
        boot.ttpf_count = extra.ttpf_count;
        boot.featured_models = extra.featured_models;
        boot.ttpf_pools = extra.ttpf_pools;
        boot.rpf_archives = extra.rpf_archives;
    }
    boot
}

#[tauri::command]
pub async fn studio_bootstrap(
    state: tauri::State<'_, crate::state::StudioState>,
) -> Result<BootstrapResponse, String> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || studio_bootstrap_owned(&state))
        .await
        .map_err(|err| err.to_string())
}

#[tauri::command]
pub async fn set_game_folder(
    path: String,
    state: tauri::State<'_, crate::state::StudioState>,
) -> Result<BootstrapResponse, String> {
    let state = state.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        crate::v3::set_game_dir(&state, Path::new(&path))?;
        Ok(studio_bootstrap_owned(&state))
    })
    .await
    .map_err(|err| err.to_string())?
}

fn breadcrumbs(path: &Path) -> Vec<Crumb> {
    let mut out = Vec::new();
    let mut acc = PathBuf::new();
    let mut saw_root = false;
    for component in path.components() {
        match component {
            Component::Prefix(prefix) => {
                acc.push(prefix.as_os_str());
            }
            Component::RootDir => {
                acc.push(component.as_os_str());
                saw_root = true;
                let text = display_path(&acc);
                let label = if text.ends_with('\\') || text.ends_with('/') {
                    text.clone()
                } else {
                    format!("{text}\\")
                };
                out.push(Crumb {
                    label,
                    path: display_path(&acc),
                });
            }
            Component::Normal(name) => {
                acc.push(name);
                out.push(Crumb {
                    label: name.to_string_lossy().into_owned(),
                    path: display_path(&acc),
                });
            }
            _ => {}
        }
    }
    if !saw_root && out.is_empty() {
        out.push(Crumb {
            label: display_path(path),
            path: display_path(path),
        });
    }
    out
}

fn parent_of(path: &Path) -> Option<String> {
    let parent = path.parent()?;
    if parent.as_os_str().is_empty() || parent == path {
        return None;
    }
    Some(display_path(parent))
}

#[tauri::command]
pub async fn browse_directory(path: String) -> Result<DirectoryListing, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let cwd = canonical_path(Path::new(&path))?;
        if !cwd.is_dir() {
            return Err(format!("not a folder: {}", cwd.display()));
        }
        let mut entries = Vec::new();
        let rd = fs::read_dir(&cwd).map_err(|err| format!("{}: {err}", cwd.display()))?;
        for item in rd.flatten() {
            let name = item.file_name().to_string_lossy().into_owned();
            if name == ".git" || name == "node_modules" || name == "target" {
                continue;
            }
            let child = canonical_path(&item.path()).unwrap_or_else(|_| item.path());
            let meta = match item.metadata() {
                Ok(meta) => meta,
                Err(_) => continue,
            };
            let is_dir = meta.is_dir();
            let ext = if is_dir { String::new() } else { file_ext(&name) };
            entries.push(DirEntryDto {
                name,
                path: display_path(&child),
                is_dir,
                ext: ext.clone(),
                kind: kind_for(is_dir, &ext),
                size: if is_dir { 0 } else { meta.len() },
            });
        }
        entries.sort_by(|a, b| match (a.is_dir, b.is_dir) {
            (true, false) => Ordering::Less,
            (false, true) => Ordering::Greater,
            _ => a.name.to_ascii_lowercase().cmp(&b.name.to_ascii_lowercase()),
        });
        Ok(DirectoryListing {
            cwd: display_path(&cwd),
            parent: parent_of(&cwd),
            breadcrumbs: breadcrumbs(&cwd),
            entries,
        })
    })
    .await
    .map_err(|err| err.to_string())?
}

#[tauri::command]
pub fn pick_folder() -> Option<String> {
    rfd::FileDialog::new()
        .set_title("Open folder")
        .pick_folder()
        .and_then(|path| canonical_path(&path).ok())
        .map(|path| display_path(&path))
}

#[tauri::command]
pub fn pick_file(title: Option<String>, extensions: Option<Vec<String>>) -> Option<String> {
    let mut dialog = rfd::FileDialog::new().set_title(title.unwrap_or_else(|| "Open file".into()));
    if let Some(exts) = extensions.as_ref() {
        let cleaned: Vec<&str> = exts
            .iter()
            .map(|ext| ext.trim().trim_start_matches('.'))
            .filter(|ext| !ext.is_empty())
            .collect();
        if !cleaned.is_empty() {
            dialog = dialog.add_filter("Files", &cleaned);
        }
    }
    dialog
        .pick_file()
        .and_then(|path| canonical_path(&path).ok())
        .map(|path| display_path(&path))
}

fn read_bounded(path: &Path, offset: u64, length: usize) -> Result<Vec<u8>, String> {
    let mut file = File::open(path).map_err(|err| format!("{}: {err}", path.display()))?;
    let total = file.metadata().map_err(|err| err.to_string())?.len();
    if offset >= total || length == 0 {
        return Ok(Vec::new());
    }
    let available = (total - offset) as usize;
    let take = length.min(available);
    file.seek(SeekFrom::Start(offset)).map_err(|err| err.to_string())?;
    let mut buf = vec![0u8; take];
    file.read_exact(&mut buf).map_err(|err| err.to_string())?;
    Ok(buf)
}

fn hex_head(path: &Path) -> Vec<u8> {
    let len = fs::metadata(path).map(|m| m.len()).unwrap_or(0);
    let take = (len.min(2048)) as usize;
    if take == 0 {
        return Vec::new();
    }
    if (take as u64) <= len {
        if let Ok(bytes) = read_hex_preview(path, 0, take) {
            return bytes;
        }
    }
    read_bounded(path, 0, take).unwrap_or_default()
}

fn hash_name(name: &str) -> (String, String) {
    (hex32(joaat32(name)), hex64(hash64_ascii_lower(name)))
}

fn codec_name(chunks_codec: Option<u8>, stored: u64, size: u64) -> String {
    match chunks_codec {
        Some(0) => "stored".into(),
        Some(3) => "zlib".into(),
        Some(other) => format!("codec/{other}"),
        None if size > stored => "deflate".into(),
        None => "stored".into(),
    }
}

fn inspect_rpf(path: &Path, report_err: &mut Option<String>) -> Result<(String, RpfInspectDto), String> {
    let report = report_file(path).map_err(e)?;
    let nested = match scan_nested_rpf9(path, NESTED_SCAN) {
        Ok(hits) => hits,
        Err(err) => {
            *report_err = Some(err.to_string());
            Vec::new()
        }
    };
    let mut open_entries = Vec::new();
    if !report.is_encrypted {
        let toc = report.toc_size as u64;
        if toc > 0 && toc <= META_READ_MAX {
            match read_bounded(path, 0, toc as usize) {
                Ok(front) => match parse_rpf_header(&front).and_then(|header| NoKey.open_toc(&header, &front)) {
                    Ok(_) => match parse_plain(&front) {
                        Ok(entries) => {
                            open_entries = entries
                                .into_iter()
                                .map(|entry| OpenEntryDto {
                                    name: format!("{:016x}", entry.name),
                                    hash64: hex64(entry.name),
                                    is_dir: entry.ty == Some(0),
                                    offset: entry.offset,
                                    stored_size: entry.stored,
                                    uncompressed_size: entry.size,
                                    codec: codec_name(entry.chunks.first().map(|c| c.codec), entry.stored, entry.size),
                                })
                                .collect();
                        }
                        Err(err) => *report_err = Some(err.to_string()),
                    },
                    Err(err) => *report_err = Some(err.to_string()),
                },
                Err(err) => *report_err = Some(err),
            }
        }
    }
    let dto = RpfInspectDto {
        entry_count: report.entry_count,
        toc_size: report.toc_size,
        crypt_flag: report.crypt_flag,
        is_encrypted: report.is_encrypted,
        platform: report.platform.clone(),
        open_entries,
        nested_archives: nested
            .into_iter()
            .map(|hit| NestedArchiveDto {
                offset: hit.offset,
                entry_count: hit.entry_count,
                toc_size: hit.toc_size,
                crypt_flag: hit.crypt_flag,
                is_encrypted: hit.is_encrypted,
                platform: hit.platform,
            })
            .collect(),
    };
    Ok((report.platform, dto))
}

fn dxgi_label(format: u32) -> String {
    match format {
        BC1_UNORM => "BC1_UNORM".into(),
        BC1_UNORM_SRGB => "BC1_UNORM_SRGB".into(),
        BC3_UNORM => "BC3_UNORM".into(),
        BC3_UNORM_SRGB => "BC3_UNORM_SRGB".into(),
        BC5_UNORM => "BC5_UNORM".into(),
        BC5_SNORM => "BC5_SNORM".into(),
        95 => "BC6H_UF16".into(),
        BC7_UNORM => "BC7_UNORM".into(),
        BC7_UNORM_SRGB => "BC7_UNORM_SRGB".into(),
        other => format!("DXGI_{other}"),
    }
}

pub(crate) fn parse_format(name: &str) -> Result<u32, String> {
    match name.trim().to_ascii_uppercase().as_str() {
        "BC1" | "BC1_UNORM" => Ok(BC1_UNORM),
        "BC1_UNORM_SRGB" => Ok(BC1_UNORM_SRGB),
        "BC3" | "BC3_UNORM" => Ok(BC3_UNORM),
        "BC3_UNORM_SRGB" => Ok(BC3_UNORM_SRGB),
        "BC5" | "BC5_UNORM" => Ok(BC5_UNORM),
        "BC5_SNORM" => Ok(BC5_SNORM),
        "BC7" | "BC7_UNORM" => Ok(BC7_UNORM),
        "BC7_UNORM_SRGB" => Ok(BC7_UNORM_SRGB),
        other => Err(format!("unsupported texture format '{other}'")),
    }
}

pub(crate) fn parse_key_hex(raw: &str) -> Result<u64, String> {
    let trimmed = raw.trim();
    let hex = trimmed
        .strip_prefix("0x")
        .or_else(|| trimmed.strip_prefix("0X"))
        .unwrap_or(trimmed);
    u64::from_str_radix(hex, 16).map_err(|err| format!("bad key '{raw}': {err}"))
}

fn pool_info_dto(info: &vise_ttpf::TtpfPoolInfo) -> TtpfPoolInfoDto {
    TtpfPoolInfoDto {
        path: info.path.clone(),
        file_size: info.file_size,
        magic: info.magic.clone(),
        version: info.version,
        platform: info.platform.to_string(),
        chunk_count: info.chunk_count,
        texture_count: info.texture_count,
        etpf_offset: info.etpf_offset,
    }
}

fn entry_dto(entry: &vise_ttpf::TtpfTextureEntry) -> TtpfEntryDto {
    TtpfEntryDto {
        index: entry.index,
        key_hex: hex64(entry.key),
        width: entry.width,
        height: entry.height,
        mip_count: entry.mip_count,
        dxgi_format: entry.dxgi_format,
        format_name: entry.format_name.clone(),
        byte_size: entry.byte_size,
    }
}

fn cache_key(path: &Path) -> Result<String, String> {
    Ok(display_path(&canonical_path(path)?))
}

fn get_or_open_pool(cache: &TtpfCache, path: &str) -> Result<Arc<vise_ttpf::TtpfPool>, String> {
    let key = cache_key(Path::new(path))?;
    {
        let pools = cache.0.lock().map_err(lock_err)?;
        if let Some(pool) = pools.get(&key) {
            return Ok(Arc::clone(pool));
        }
    }
    let opened = Arc::new(vise_ttpf::TtpfPool::open(Path::new(&key)).map_err(e)?);
    let mut pools = cache.0.lock().map_err(lock_err)?;
    let pool = pools.entry(key).or_insert_with(|| Arc::clone(&opened));
    Ok(Arc::clone(pool))
}

fn with_pool<T>(
    cache: &TtpfCache,
    path: &str,
    body: impl FnOnce(&vise_ttpf::TtpfPool) -> Result<T, String>,
) -> Result<T, String> {
    let pool = get_or_open_pool(cache, path)?;
    body(&pool)
}

fn lossy_text(bytes: &[u8]) -> String {
    let take = bytes.len().min(TEXT_PREVIEW_MAX);
    String::from_utf8_lossy(&bytes[..take]).into_owned()
}

fn read_capped(path: &Path, cap: u64) -> Result<Vec<u8>, String> {
    let len = fs::metadata(path).map_err(|err| err.to_string())?.len();
    read_bounded(path, 0, len.min(cap) as usize)
}

fn ascii_magic(bytes: &[u8]) -> Option<String> {
    if bytes.len() < 4 || !bytes[..4].iter().all(|b| b.is_ascii_graphic()) {
        return None;
    }
    Some(String::from_utf8_lossy(&bytes[..4]).into_owned())
}

fn note(slot: &mut Option<String>, err: impl ToString) {
    if slot.is_none() {
        *slot = Some(err.to_string());
    }
}

#[tauri::command]
pub async fn inspect_asset(path: String) -> Result<AssetInspection, String> {
    tauri::async_runtime::spawn_blocking(move || inspect_asset_sync(path))
        .await
        .map_err(|err| err.to_string())?
}

fn inspect_asset_sync(path: String) -> Result<AssetInspection, String> {
    let abs = canonical_path(Path::new(&path))?;
    if !abs.is_file() {
        return Err(format!("not a file: {}", abs.display()));
    }
    let name = abs.file_name().and_then(|s| s.to_str()).unwrap_or("").to_string();
    let ext = file_ext(&name);
    let kind = kind_for(false, &ext);
    let size = fs::metadata(&abs).map_err(|err| err.to_string())?.len();
    let (joaat32, hash64) = hash_name(&name);
    let hex_bytes = hex_head(&abs);
    let mut inspection = AssetInspection {
        path: display_path(&abs),
        name,
        ext: ext.clone(),
        kind,
        size,
        joaat32,
        hash64,
        magic: ascii_magic(&hex_bytes),
        version: None,
        platform: None,
        summary_fields: Vec::new(),
        rpf: None,
        ttpf: None,
        text_preview: None,
        hex_offset: 0,
        hex_bytes,
        detail_error: None,
    };

    match ext.as_str() {
        "rpf" => match inspect_rpf(&abs, &mut inspection.detail_error) {
            Ok((platform, dto)) => {
                inspection.magic = Some("9FPR".into());
                inspection.version = Some("RPF9".into());
                inspection.platform = Some(platform.clone());
                let encryption = if dto.is_encrypted {
                    format!("sealed/{:#04x}", dto.crypt_flag)
                } else {
                    "none".into()
                };
                inspection.summary_fields = vec![
                    field("Entries", dto.entry_count),
                    field("TOC Size", dto.toc_size),
                    field("Platform", &platform),
                    field("Encryption", encryption),
                    field("Nested Archives", dto.nested_archives.len()),
                ];
                inspection.rpf = Some(dto);
            }
            Err(err) => note(&mut inspection.detail_error, err),
        },
        "ttpf" => match vise_ttpf::TtpfPool::open(&abs) {
            Ok(pool) => {
                let info = pool_info_dto(&pool.info());
                inspection.magic = Some("RDS5".into());
                inspection.version = Some(format!("ETPF v{}", info.version));
                inspection.platform = Some(info.platform.clone());
                inspection.summary_fields = vec![
                    field("Textures", info.texture_count),
                    field("Chunks", info.chunk_count),
                    field("Platform", &info.platform),
                    field("ETPF Offset", info.etpf_offset),
                ];
                inspection.ttpf = Some(info);
            }
            Err(err) => note(&mut inspection.detail_error, err),
        },
        "dgtex" => {
            let head = read_bounded(&abs, 0, 512).unwrap_or_default();
            if head.starts_with(b"DGTX") && head.len() >= 40 {
                inspection.magic = Some("DGTX".into());
                let version = u32::from_le_bytes(head[4..8].try_into().unwrap());
                inspection.version = Some(version.to_string());
                let mut record = [0u8; 16];
                record.copy_from_slice(&head[24..40]);
                let (width, height, mips, format, _, _, _, _) = descriptor_fields(&record);
                inspection.summary_fields = vec![
                    field("Width", width),
                    field("Height", height),
                    field("Mips", mips),
                    field("Format", dxgi_label(format)),
                ];
            } else {
                note(&mut inspection.detail_error, "not a DGTX header");
            }
        }
        "png" | "jpg" | "jpeg" | "webp" | "bmp" | "tga" => match image::image_dimensions(&abs) {
            Ok((width, height)) => {
                inspection.summary_fields = vec![
                    field("Width", width),
                    field("Height", height),
                    field("Color", ext.to_ascii_uppercase()),
                ];
            }
            Err(err) => note(&mut inspection.detail_error, err),
        },
        "glb" | "gltf" => {
            if inspection.hex_bytes.starts_with(b"glTF") && inspection.hex_bytes.len() >= 8 {
                inspection.magic = Some("glTF".into());
                let version = u32::from_le_bytes(inspection.hex_bytes[4..8].try_into().unwrap());
                inspection.version = Some(version.to_string());
                inspection.summary_fields = vec![field("Container", "GLB"), field("Version", version)];
            } else if ext == "gltf" {
                inspection.magic = Some("glTF".into());
                inspection.version = Some("JSON".into());
                let text = read_capped(&abs, TEXT_PREVIEW_MAX as u64).unwrap_or_default();
                inspection.text_preview = Some(lossy_text(&text));
                inspection.summary_fields = vec![field("Container", "glTF JSON")];
            }
        }
        "obj" => {
            let text = read_capped(&abs, TEXT_PREVIEW_MAX as u64).unwrap_or_default();
            let preview = lossy_text(&text);
            let verts = preview.lines().filter(|l| l.starts_with("v ")).count();
            let faces = preview.lines().filter(|l| l.starts_with("f ")).count();
            inspection.magic = Some("OBJ".into());
            inspection.summary_fields = vec![field("Vertices", verts), field("Faces", faces)];
            inspection.text_preview = Some(preview);
        }
        "zdr" | "zdd" | "zft" => {
            let bytes = read_capped(&abs, META_READ_MAX).unwrap_or_default();
            if bytes.starts_with(b"RSC8") {
                inspection.magic = Some("RSC8".into());
                if let Ok(header) = parse_rsc8(&bytes) {
                    inspection.version = Some(header.version.to_string());
                    inspection.summary_fields.push(field("Resource", &header.resource_type));
                }
            }
            match inspect_drawable(&bytes, &inspection.name) {
                Ok(info) => {
                    inspection.summary_fields.extend([
                        field("LODs", info.summary.lod_count),
                        field("Vertices", info.summary.vertex_count),
                        field("Indices", info.summary.index_count),
                        field("Bones", info.summary.bone_count),
                        field("Materials", info.summary.material_count),
                    ]);
                }
                Err(err) => note(&mut inspection.detail_error, err),
            }
        }
        "zmap" | "ztyp" | "zmt" | "mrf" | "zbn" | "psin" => {
            let bytes = read_capped(&abs, META_READ_MAX).unwrap_or_default();
            if let Some(magic) = detect_magic(&bytes) {
                inspection.magic = Some(magic.as_str().into());
            }
            if bytes.starts_with(b"RSC8") {
                if let Ok(header) = parse_rsc8(&bytes) {
                    inspection.magic = Some("RSC8".into());
                    inspection.version = Some(header.version.to_string());
                    inspection.summary_fields.push(field("Resource", header.resource_type));
                    inspection.summary_fields.push(field("Virtual", header.virtual_size));
                    inspection.summary_fields.push(field("Physical", header.physical_size));
                }
            }
            match ext.as_str() {
                "zmap" => match inspect_zmap(&bytes) {
                    Ok(map) => {
                        inspection.magic = Some(map.magic);
                        inspection.version = Some(map.version.to_string());
                        inspection.summary_fields.push(field("Entities", map.entities.len()));
                        if let Ok(text) = serde_json::to_string_pretty(&map.entities) {
                            inspection.text_preview = Some(lossy_text(text.as_bytes()));
                        }
                    }
                    Err(err) => note(&mut inspection.detail_error, err),
                },
                "ztyp" => match inspect_ztyp(&bytes) {
                    Ok(summary) => {
                        inspection.summary_fields.extend([
                            field("Structs", summary.struct_count),
                            field("Enums", summary.enum_count),
                            field("Blocks", summary.block_count),
                        ]);
                    }
                    Err(err) => note(&mut inspection.detail_error, err),
                },
                "zbn" => match inspect_zbn(&bytes) {
                    Ok(header) => {
                        inspection.magic = Some(header.magic);
                        inspection.version = Some(header.version.to_string());
                        inspection.summary_fields.push(field("Bound", format!("{:#04x}", header.bound_type)));
                    }
                    Err(err) => note(&mut inspection.detail_error, err),
                },
                "mrf" => match inspect_mrf(&bytes, &inspection.name) {
                    Ok(graph) => {
                        inspection.magic = Some("MOVE".into());
                        inspection.summary_fields.extend([
                            field("Nodes", graph.nodes.len()),
                            field("Edges", graph.edges.len()),
                        ]);
                        if let Ok(text) = serde_json::to_string_pretty(&graph) {
                            inspection.text_preview = Some(lossy_text(text.as_bytes()));
                        }
                    }
                    Err(err) => note(&mut inspection.detail_error, err),
                },
                "psin" => match psin_to_meta_tree(&bytes) {
                    Ok((tree, info)) => {
                        inspection.magic = Some("PSIN".into());
                        inspection.version = Some(info.layout);
                        inspection.summary_fields.push(field("Platform", info.platform));
                        if let Ok(text) = serde_json::to_string_pretty(&tree) {
                            inspection.text_preview = Some(lossy_text(text.as_bytes()));
                        }
                    }
                    Err(err) => note(&mut inspection.detail_error, err),
                },
                _ => {
                    if bytes.starts_with(b"RBF0") {
                        match rbf0_to_meta_tree(&bytes) {
                            Ok((tree, info)) => {
                                inspection.magic = Some("RBF0".into());
                                inspection.version = Some(info.version.to_string());
                                if let Ok(text) = serde_json::to_string_pretty(&tree) {
                                    inspection.text_preview = Some(lossy_text(text.as_bytes()));
                                }
                            }
                            Err(err) => note(&mut inspection.detail_error, err),
                        }
                    }
                }
            }
        }
        "json" | "luau" | "lua" | "xml" | "ini" | "txt" | "md" | "toml" | "yaml" | "yml" | "cfg" => {
            let bytes = read_capped(&abs, TEXT_PREVIEW_MAX as u64).unwrap_or_default();
            inspection.text_preview = Some(lossy_text(&bytes));
            inspection.summary_fields = vec![field("Preview", format!("{} bytes", bytes.len()))];
        }
        _ => {}
    }

    Ok(inspection)
}

#[tauri::command]
pub async fn read_file_hex(path: String, offset: u64, length: usize) -> Result<HexPage, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let abs = canonical_path(Path::new(&path))?;
        let total = fs::metadata(&abs).map_err(|err| err.to_string())?.len();
        let length = length.min(HEX_PAGE_MAX);
        let bytes = if offset >= total {
            Vec::new()
        } else if length <= 64 * 1024 && offset + length as u64 <= total {
            read_hex_preview(&abs, offset, length).map_err(e)?
        } else {
            read_bounded(&abs, offset, length)?
        };
        Ok(HexPage {
            path: display_path(&abs),
            offset,
            total_size: total,
            bytes,
        })
    })
    .await
    .map_err(|err| err.to_string())?
}

#[tauri::command]
pub async fn open_ttpf_pool(path: String, cache: State<'_, TtpfCache>) -> Result<TtpfPoolInfoDto, String> {
    let cache = cache.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        with_pool(&cache, &path, |pool| Ok(pool_info_dto(&pool.info())))
    })
    .await
    .map_err(|err| err.to_string())?
}

#[tauri::command]
pub async fn list_ttpf_entries(
    path: String,
    offset: usize,
    limit: usize,
    query: Option<String>,
    format_filter: Option<String>,
    cache: State<'_, TtpfCache>,
) -> Result<TtpfEntryPage, String> {
    let cache = cache.inner().clone();
    tauri::async_runtime::spawn_blocking(move || {
        with_pool(&cache, &path, |pool| {
            let pool_key = pool.info().path;
            let formats = {
                let cached = cache.1.lock().map_err(lock_err)?;
                cached.get(&pool_key).cloned()
            };
            let formats = match formats {
                Some(names) => names,
                None => {
                    let names = pool.format_names();
                    let mut cached = cache.1.lock().map_err(lock_err)?;
                    cached.entry(pool_key).or_insert_with(|| names.clone());
                    names
                }
            };
            let (total, page) = pool.list_entries(
                offset,
                limit,
                query.as_deref(),
                format_filter.as_deref(),
            );
            Ok(TtpfEntryPage {
                total,
                offset,
                limit,
                formats,
                entries: page.iter().map(entry_dto).collect(),
            })
        })
    })
    .await
    .map_err(|err| err.to_string())?
}

pub(crate) fn pack_vimg1(width: u32, height: u32, mip_level: u32, mip_count: u32, format: &str, rgba: &[u8]) -> Vec<u8> {
    let name = format.as_bytes();
    let mut out = Vec::with_capacity(28 + name.len() + rgba.len());
    out.extend_from_slice(b"VIMG");
    out.extend_from_slice(&1u32.to_le_bytes());
    out.extend_from_slice(&width.to_le_bytes());
    out.extend_from_slice(&height.to_le_bytes());
    out.extend_from_slice(&mip_level.to_le_bytes());
    out.extend_from_slice(&mip_count.to_le_bytes());
    out.extend_from_slice(&(name.len() as u32).to_le_bytes());
    out.extend_from_slice(name);
    out.extend_from_slice(rgba);
    out
}

#[tauri::command]
pub async fn decode_ttpf_entry_vimg1(
    path: String,
    index: usize,
    mip_level: Option<u8>,
    max_dim: Option<u32>,
    cache: State<'_, TtpfCache>,
) -> Result<tauri::ipc::Response, String> {
    let cache = cache.inner().clone();
    let bytes = tauri::async_runtime::spawn_blocking(move || {
        let (image, mip_count) = with_pool(&cache, &path, |pool| {
            let info = pool.list_entries(index, 1, None, None);
            let mip_count = info.1.first().map(|e| e.mip_count).unwrap_or(1);
            let image = pool.decode_rgba(index, mip_level, max_dim).map_err(e)?;
            Ok((image, mip_count))
        })?;
        Ok::<_, String>(pack_vimg1(
            image.width,
            image.height,
            u32::from(image.mip_level),
            u32::from(mip_count),
            &image.format_name,
            &image.rgba,
        ))
    })
    .await
    .map_err(|err| err.to_string())??;
    Ok(tauri::ipc::Response::new(bytes))
}

pub(crate) fn resize_rgba_to_max_dim(
    width: u32,
    height: u32,
    rgba: Vec<u8>,
    max_dim: Option<u32>,
) -> Result<(u32, u32, Vec<u8>), String> {
    let Some(cap) = max_dim.filter(|&c| c > 0) else {
        return Ok((width, height, rgba));
    };
    if width.max(height) <= cap {
        return Ok((width, height, rgba));
    }
    let img = image::RgbaImage::from_raw(width, height, rgba)
        .ok_or("invalid decoded image dimensions")?;
    let factor = cap as f32 / width.max(height) as f32;
    let nw = ((width as f32 * factor).round() as u32).max(1).min(cap);
    let nh = ((height as f32 * factor).round() as u32).max(1).min(cap);
    let resized = image::imageops::resize(&img, nw, nh, image::imageops::FilterType::Triangle);
    Ok((resized.width(), resized.height(), resized.into_raw()))
}

#[tauri::command]
pub async fn load_image_vimg1(
    path: String,
    max_dim: Option<u32>,
) -> Result<tauri::ipc::Response, String> {
    let bytes = tauri::async_runtime::spawn_blocking(move || {
        let abs = canonical_path(Path::new(&path))?;
        let ext = file_ext(abs.file_name().and_then(|s| s.to_str()).unwrap_or(""));
        let (width, height, mip_count, format, rgba) = if ext == "dgtex" {
            let bytes = fs::read(&abs).map_err(|err| format!("{}: {err}", abs.display()))?;
            let image = decode_dgtex_to_rgba(&bytes).map_err(e)?;
            let format = read_dgtex(&bytes)
                .ok()
                .map(|file| {
                    let (_, _, _, format, _, _, _, _) = descriptor_fields(&file.record);
                    dxgi_label(format)
                })
                .unwrap_or_else(|| image.codec.clone());
            (image.width, image.height, image.mip_count.max(1), format, image.rgba)
        } else if ext == "dds" {
            let bytes = fs::read(&abs).map_err(|err| format!("{}: {err}", abs.display()))?;
            let info = vise_ttpf::dds::inspect_dds(&bytes).map_err(e)?;
            let image = vise_ttpf::dds::decode_dds_mip_to_rgba(&bytes, 0).map_err(e)?;
            (image.width, image.height, info.mip_count.max(1), info.format_name, image.rgba)
        } else if matches!(ext.as_str(), "png" | "jpg" | "jpeg" | "webp" | "bmp" | "tga") {
            let image = image::open(&abs).map_err(|err| err.to_string())?.to_rgba8();
            let (width, height) = image.dimensions();
            (width, height, 1, "RGBA8".into(), image.into_raw())
        } else {
            return Err(format!("cannot decode '{ext}' as an image"));
        };
        let (width, height, rgba) = resize_rgba_to_max_dim(width, height, rgba, max_dim)?;
        Ok::<_, String>(pack_vimg1(width, height, 0, mip_count, &format, &rgba))
    })
    .await
    .map_err(|err| err.to_string())??;
    Ok(tauri::ipc::Response::new(bytes))
}

pub(crate) fn save_dialog(title: &str, file_name: &str, filter_name: &str, ext: &str) -> Option<PathBuf> {
    rfd::FileDialog::new()
        .set_title(title)
        .set_file_name(file_name)
        .add_filter(filter_name, &[ext])
        .save_file()
}

fn write_png(path: &Path, rgba: &[u8], width: u32, height: u32) -> Result<(), String> {
    if let Some(parent) = path.parent() {
        if !parent.as_os_str().is_empty() {
            fs::create_dir_all(parent).map_err(|err| err.to_string())?;
        }
    }
    image::save_buffer(path, rgba, width, height, image::ExtendedColorType::Rgba8).map_err(e)
}

#[tauri::command]
pub async fn export_ttpf_png(
    path: String,
    index: usize,
    mip_level: Option<u8>,
    out_path: Option<String>,
    cache: State<'_, TtpfCache>,
) -> Result<ExportResult, String> {
    let cache = cache.inner().clone();
    let (image, key) = tauri::async_runtime::spawn_blocking(move || {
        with_pool(&cache, &path, |pool| {
            let image = pool.decode_rgba(index, mip_level, None).map_err(e)?;
            let (_, page) = pool.list_entries(index, 1, None, None);
            let key = page.first().map(|e| hex64(e.key)).unwrap_or_else(|| format!("tex_{index}"));
            Ok((image, key))
        })
    })
    .await
    .map_err(|err| err.to_string())??;
    let dest = match out_path {
        Some(path) => PathBuf::from(path),
        None => {
            let Some(picked) = save_dialog("Save PNG", &format!("{key}.png"), "PNG", "png") else {
                return Ok(ExportResult {
                    saved: false,
                    path: None,
                    width: image.width,
                    height: image.height,
                });
            };
            picked
        }
    };
    let (w, h) = (image.width, image.height);
    let shown = display_path(&dest);
    tauri::async_runtime::spawn_blocking(move || write_png(&dest, &image.rgba, w, h))
        .await
        .map_err(|err| err.to_string())??;
    Ok(ExportResult {
        saved: true,
        path: Some(shown),
        width: w,
        height: h,
    })
}

#[tauri::command]
pub async fn encode_dgtex_file(
    png_path: String,
    format: String,
    pool: String,
    key_hex: String,
    out_path: Option<String>,
) -> Result<ExportResult, String> {
    let (stem, width, height, bytes) = tauri::async_runtime::spawn_blocking(move || {
        let src = canonical_path(Path::new(&png_path))?;
        let image = image::open(&src).map_err(e)?.to_rgba8();
        let (width, height) = image.dimensions();
        let dxgi = parse_format(&format)?;
        let key = parse_key_hex(&key_hex)?;
        let bytes = rgba_to_dgtex(&image.into_raw(), width, height, dxgi, ACTION_REPLACE, key, &pool, 0).map_err(e)?;
        let stem = src.file_stem().and_then(|s| s.to_str()).unwrap_or("texture").to_string();
        Ok::<_, String>((stem, width, height, bytes))
    })
    .await
    .map_err(|err| err.to_string())??;
    let dest = match out_path {
        Some(path) => PathBuf::from(path),
        None => {
            let Some(picked) = save_dialog("Save dgtex", &format!("{stem}.dgtex"), "dgtex", "dgtex") else {
                return Ok(ExportResult {
                    saved: false,
                    path: None,
                    width,
                    height,
                });
            };
            picked
        }
    };
    let shown = display_path(&dest);
    tauri::async_runtime::spawn_blocking(move || {
        if let Some(parent) = dest.parent() {
            if !parent.as_os_str().is_empty() {
                fs::create_dir_all(parent).map_err(|err| err.to_string())?;
            }
        }
        fs::write(&dest, bytes).map_err(|err| err.to_string())
    })
    .await
    .map_err(|err| err.to_string())??;
    Ok(ExportResult {
        saved: true,
        path: Some(shown),
        width,
        height,
    })
}

fn mesh_from_path(path: &Path) -> Result<MeshBuffers, String> {
    let ext = file_ext(path.file_name().and_then(|s| s.to_str()).unwrap_or(""));
    let bytes = fs::read(path).map_err(|err| format!("{}: {err}", path.display()))?;
    if ext == "obj" {
        let text = String::from_utf8_lossy(&bytes);
        let stem = path.file_stem().and_then(|s| s.to_str()).unwrap_or("obj");
        return parse_obj_to_mesh(&text, stem).map_err(e);
    }
    if ext == "glb" || bytes.starts_with(b"glTF") {
        return import_glb(&bytes).map_err(e);
    }
    if ext == "gltf" {
        return Err("glTF JSON with external buffers is not a single mesh blob; save a .glb".into());
    }
    if matches!(ext.as_str(), "zdr" | "zdd" | "zft") || bytes.starts_with(b"RSC8") {
        let name = path.file_stem().and_then(|s| s.to_str()).unwrap_or("drawable");
        let info = inspect_drawable(&bytes, name).map_err(e)?;
        let (min, max) = match (info.aabb_min, info.aabb_max) {
            (Some(min), Some(max)) => (min, max),
            _ => return Err("drawable has no extracted bounds to mesh".into()),
        };
        return box_from_bounds(name, min, max);
    }
    Err(format!("cannot mesh '{}'", path.display()))
}

fn box_from_bounds(name: &str, min: [f32; 3], max: [f32; 3]) -> Result<MeshBuffers, String> {
    let obj = format!(
        "o {name}\nv {} {} {}\nv {} {} {}\nv {} {} {}\nv {} {} {}\nv {} {} {}\nv {} {} {}\nv {} {} {}\nv {} {} {}\n\
         f 1 2 3 4\nf 5 6 7 8\nf 1 5 6 2\nf 2 6 7 3\nf 3 7 8 4\nf 4 8 5 1\n",
        min[0], min[1], min[2], max[0], min[1], min[2], max[0], max[1], min[2], min[0], max[1], min[2], min[0], min[1],
        max[2], max[0], min[1], max[2], max[0], max[1], max[2], min[0], max[1], max[2],
    );
    parse_obj_to_mesh(&obj, name).map_err(e)
}

#[tauri::command]
pub async fn load_mesh_vmesh1(path: String) -> Result<tauri::ipc::Response, String> {
    let bytes = tauri::async_runtime::spawn_blocking(move || {
        let abs = canonical_path(Path::new(&path))?;
        let mesh = mesh_from_path(&abs)?;
        mesh.to_vmesh1_bytes().map_err(e)
    })
    .await
    .map_err(|err| err.to_string())??;
    Ok(tauri::ipc::Response::new(bytes))
}

#[tauri::command]
pub async fn export_mesh_glb(source_path: String, out_path: Option<String>) -> Result<ExportResult, String> {
    let (stem, bytes) = tauri::async_runtime::spawn_blocking(move || {
        let abs = canonical_path(Path::new(&source_path))?;
        let mesh = mesh_from_path(&abs)?;
        let bytes = export_glb(&mesh).map_err(e)?;
        let stem = abs.file_stem().and_then(|s| s.to_str()).unwrap_or("mesh").to_string();
        Ok::<_, String>((stem, bytes))
    })
    .await
    .map_err(|err| err.to_string())??;
    let dest = match out_path {
        Some(path) => PathBuf::from(path),
        None => {
            let Some(picked) = save_dialog("Save GLB", &format!("{stem}.glb"), "glTF", "glb") else {
                return Ok(ExportResult {
                    saved: false,
                    path: None,
                    width: 0,
                    height: 0,
                });
            };
            picked
        }
    };
    let shown = display_path(&dest);
    tauri::async_runtime::spawn_blocking(move || {
        if let Some(parent) = dest.parent() {
            if !parent.as_os_str().is_empty() {
                fs::create_dir_all(parent).map_err(|err| err.to_string())?;
            }
        }
        fs::write(&dest, &bytes).map_err(|err| err.to_string())
    })
    .await
    .map_err(|err| err.to_string())??;
    Ok(ExportResult {
        saved: true,
        path: Some(shown),
        width: 0,
        height: 0,
    })
}

#[tauri::command]
pub fn reveal_in_explorer(path: String) -> Result<(), String> {
    let abs = canonical_path(Path::new(&path))?;
    let shown = display_path(&abs);
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        const CREATE_NO_WINDOW: u32 = 0x0800_0000;
        std::process::Command::new("explorer.exe")
            .raw_arg(format!("/select,\"{shown}\""))
            .creation_flags(CREATE_NO_WINDOW)
            .spawn()
            .map_err(|err| err.to_string())?;
        return Ok(());
    }
    #[cfg(not(windows))]
    {
        let _ = shown;
        Err("reveal_in_explorer is implemented for Windows".into())
    }
}

#[tauri::command]
pub fn hash_lookup(input: String) -> HashResult {
    HashResult {
        joaat32: hex32(joaat32(&input)),
        hash64: hex64(hash64_ascii_lower(&input)),
        input,
    }
}

pub(crate) fn fallback_bridge() -> DevBridgeConfig {
    let mut config = DevBridgeConfig::default();
    if let Ok(url) = std::env::var("VISE_DEV_BRIDGE_URL") {
        if let Some((host, port)) = url.trim_end_matches('/').strip_prefix("http://")
            .and_then(|s| s.rsplit_once(':'))
        {
            config.host = host.trim_matches(['[', ']']).into();
            config.port = port.parse().unwrap_or(config.port);
        }
    }
    if let Ok(host) = std::env::var("VISE_DEV_BRIDGE_HOST") {
        config.host = host;
    }
    if let Ok(port) = std::env::var("VISE_DEV_BRIDGE_PORT") {
        config.port = port.parse().unwrap_or(config.port);
    }
    config.token = std::env::var("VISE_DEV_BRIDGE_TOKEN").ok();
    config
}

pub fn active_devbridge_settings(state: &StudioState, runner_override: Option<&str>) -> DevBridgeSettings {
    let selected = state.runner.lock().ok().and_then(|runner| runner.clone());
    let root = runner_override.map(Path::new).or(selected.as_deref());
    if let Some(settings) = root.and_then(|path| vise_push::dev_bridge_settings_from_ini(path).ok()) {
        return settings;
    }
    let config = if runner_override.is_some() && root != selected.as_deref() {
        fallback_bridge()
    } else {
        state.bridge.lock().map(|cfg| cfg.clone()).unwrap_or_else(|_| fallback_bridge())
    };
    DevBridgeSettings {
        host: config.host,
        port: config.port,
        token: config.token,
        enabled: true,
    }
}

#[tauri::command]
pub fn studio_select_runner_folder(path: Option<String>, state: State<'_, StudioState>) -> Result<Option<RunnerDto>, String> {
    let Some(path) = path.or_else(pick_folder) else { return Ok(None) };
    let runner = vise_push::inspect_runner_dir(Path::new(&path)).map_err(e)?;
    let root = PathBuf::from(&runner.path);
    let settings = active_devbridge_settings(&state, Some(&runner.path));
    let mut selected = state.runner.lock().map_err(lock_err)?;
    *state.bridge.lock().map_err(lock_err)? = DevBridgeConfig {
        host: settings.host,
        port: settings.port,
        token: settings.token,
    };
    *selected = Some(root.clone());
    Ok(Some(RunnerDto {
        label: runner_label(&runner.runner_id, &runner.version),
        id: runner.runner_id,
        version: runner.version,
        path: runner.path,
        game_dir: runner.game_dir,
        mods_dir: existing_dir(&display_path(&root.join("mods"))),
    }))
}

fn ping_bridge(settings: DevBridgeSettings) -> DevBridgeStatus {
    let health = settings.ping();
    DevBridgeStatus {
        connected: health.reachable,
        endpoint: format!("{}:{}", settings.host, settings.port),
        detail: health.detail.or(health.version).unwrap_or_default(),
    }
}

// The install path in v3 calls these two zero-argument functions directly.
pub static APP_HANDLE: std::sync::OnceLock<tauri::AppHandle> = std::sync::OnceLock::new();

fn install_bridge() -> DevBridgeSettings {
    use tauri::Manager;
    if let Some(app) = APP_HANDLE.get() {
        return active_devbridge_settings(&app.state::<StudioState>(), None);
    }
    active_devbridge_settings(&StudioState::new(), None)
}

pub fn devbridge_ping() -> DevBridgeStatus {
    ping_bridge(install_bridge())
}

pub fn devbridge_reload() -> Result<String, String> {
    install_bridge().reload().map_err(e)
}

pub mod bridge_ipc {
    use super::*;

    #[tauri::command]
    pub async fn devbridge_ping(state: State<'_, StudioState>, runner_root: Option<String>) -> Result<DevBridgeStatus, String> {
        let settings = active_devbridge_settings(&state, runner_root.as_deref());
        tauri::async_runtime::spawn_blocking(move || ping_bridge(settings))
            .await
            .map_err(|err| err.to_string())
    }

    #[tauri::command]
    pub async fn devbridge_reload(state: State<'_, StudioState>, runner_root: Option<String>) -> Result<String, String> {
        let settings = active_devbridge_settings(&state, runner_root.as_deref());
        tauri::async_runtime::spawn_blocking(move || settings.reload().map_err(e))
            .await
            .map_err(|err| err.to_string())?
    }
}

#[tauri::command]
pub async fn studio_devbridge_logs(state: State<'_, StudioState>, limit: Option<usize>, runner_root: Option<String>) -> Result<serde_json::Value, String> {
    let settings = active_devbridge_settings(&state, runner_root.as_deref());
    let cap = limit.unwrap_or(200);
    tauri::async_runtime::spawn_blocking(move || settings.get_logs(cap).map_err(e))
        .await
        .map_err(|err| err.to_string())?
}

#[tauri::command]
pub async fn studio_devbridge_perf(state: State<'_, StudioState>, runner_root: Option<String>) -> Result<serde_json::Value, String> {
    let settings = active_devbridge_settings(&state, runner_root.as_deref());
    tauri::async_runtime::spawn_blocking(move || settings.get_perf().map_err(e))
        .await
        .map_err(|err| err.to_string())?
}

#[tauri::command]
pub async fn studio_devbridge_eval(state: State<'_, StudioState>, code: String, runner_root: Option<String>) -> Result<String, String> {
    let settings = active_devbridge_settings(&state, runner_root.as_deref());
    tauri::async_runtime::spawn_blocking(move || settings.eval_luau(&code).map_err(e))
        .await
        .map_err(|err| err.to_string())?
}

pub fn run_self_test() -> Result<String, String> {
    let mut lines = Vec::new();

    let state = crate::state::StudioState::new();
    let boot = studio_bootstrap_owned(&state);
    lines.push(format!(
        "studio_bootstrap runners={} gameDir={} defaultRoot={}",
        boot.runners.len(),
        boot.game_dir.clone().unwrap_or_else(|| "-".into()),
        boot.default_root.clone().unwrap_or_else(|| "-".into())
    ));
    for runner in &boot.runners {
        lines.push(format!("  runner {} {} {}", runner.id, runner.version, runner.path));
    }

    let anim = Path::new(r"F:\gta6\GTA6.Xbox.v1.0.2.1-CYBERLEEK\anim.rpf");
    if anim.is_file() {
        let inspected = inspect_asset_sync(display_path(anim))?;
        let rpf = inspected.rpf.as_ref().ok_or("anim.rpf missing rpf block")?;
        if inspected.magic.as_deref() != Some("9FPR") || rpf.entry_count != 265 || rpf.nested_archives.len() != 7 {
            return Err(format!(
                "anim.rpf inspect mismatch magic={:?} entries={} nested={}",
                inspected.magic,
                rpf.entry_count,
                rpf.nested_archives.len()
            ));
        }
        lines.push(format!(
            "inspect anim.rpf magic=9FPR entryCount={} nested={}",
            rpf.entry_count,
            rpf.nested_archives.len()
        ));
    } else {
        lines.push("inspect anim.rpf skipped (file missing)".into());
    }

    let ttpf = Path::new(r"F:\gta6\GTA6.Xbox.v1.0.2.1-CYBERLEEK\data\ttdb\ui\ttdb_ui.ttpf");
    if ttpf.is_file() {
        let pool = vise_ttpf::TtpfPool::open(ttpf).map_err(e)?;
        let info = pool.info();
        if info.texture_count != 10013 {
            return Err(format!("ttdb_ui.ttpf textureCount={}", info.texture_count));
        }
        let decoded = pool.decode_rgba(0, None, Some(64)).map_err(e)?;
        if decoded.rgba.is_empty() || decoded.rgba.len() != (decoded.width * decoded.height * 4) as usize {
            return Err("ttdb index 0 decoded empty RGBA".into());
        }
        lines.push(format!(
            "open_ttpf_pool textureCount={} decode0 {}x{} rgba={}",
            info.texture_count,
            decoded.width,
            decoded.height,
            decoded.rgba.len()
        ));
    } else {
        lines.push("open_ttpf_pool skipped (file missing)".into());
    }

    let mesh = vise_drawable::make_calibration_prop_mesh("cube");
    let vmesh = mesh.to_vmesh1_bytes().map_err(e)?;
    if &vmesh[..6] != b"VMESH1" {
        return Err("calibration mesh did not encode VMESH1".into());
    }
    lines.push(format!("calibration cube VMESH1 ({} bytes) OK", vmesh.len()));

    let w = 4u32;
    let h = 4u32;
    let rgba = vec![180u8, 40, 90, 255].repeat((w * h) as usize);
    let dgtex = rgba_to_dgtex(&rgba, w, h, BC7_UNORM, ACTION_REPLACE, 0x15, r"data\ttdb\ui\ttdb_ui.ttpf", 2).map_err(e)?;
    let image = decode_dgtex_to_rgba(&dgtex).map_err(e)?;
    let packed = pack_vimg1(image.width, image.height, 0, 1, "BC7_UNORM", &image.rgba);
    if &packed[..4] != b"VIMG" || image.rgba.is_empty() {
        return Err("VIMG1 magic missing".into());
    }
    lines.push(format!("BC7 dgtex ({} bytes) -> VIMG1 ({} bytes) OK", dgtex.len(), packed.len()));

    let mut rpf = vec![0u8; 0x40];
    rpf[0..4].copy_from_slice(b"9FPR");
    rpf[4..8].copy_from_slice(&0x40u32.to_le_bytes());
    if parse_rpf_header(&rpf).is_err() {
        return Err("RPF9 header parse failed".into());
    }
    lines.push("RPF9 header OK".into());

    let packed_rsc = vise_rsc8::pack_uncompressed(0x2F, b"system-page!!", b"gfx");
    let unpacked = vise_rsc8::unpack_loose(&packed_rsc).map_err(e)?;
    if &unpacked.system_bytes[..13] != b"system-page!!" {
        return Err("RSC8 roundtrip mismatch".into());
    }
    lines.push("RSC8 roundtrip OK".into());

    let out = std::env::temp_dir().join("vise-studio-selftest-mod.zip");
    let built = vise_project::packager::package(vise_project::PackageRequest {
        id: "studio.selftest".into(),
        name: "Studio Self Test".into(),
        version: APP_VERSION.into(),
        author: "vise-studio".into(),
        allow_executables: false,
        output: out.clone(),
        files: vec![("textures/calib.dgtex".into(), dgtex)],
    });
    if !built.dto.ok {
        return Err(format!("package failed: {}", built.dto.errors.join("; ")));
    }
    let zip = fs::read(&out).map_err(|err| err.to_string())?;
    let text = String::from_utf8_lossy(&zip);
    if !text.contains("vise.mod.json") {
        return Err("vise.mod.json missing from package".into());
    }
    lines.push(format!("vise.mod.json ZIP OK ({} bytes)", zip.len()));
    let _ = fs::remove_file(&out);

    if let Err(err) = crate::v3::append_real_tests(&mut lines, &state) {
        lines.push(format!("REAL FILE FAILURE: {err}"));
        return Err(lines.join("\n"));
    }
    lines.push(format!(
        "bootstrap rpfUnlocked={} rpfCount={} ttpfCount={} featured={}",
        boot.rpf_unlocked, boot.rpf_count, boot.ttpf_count, boot.featured_models.len()
    ));
    lines.push("self-test OK".into());
    Ok(lines.join("\n"))
}
