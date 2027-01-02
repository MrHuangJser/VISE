//! Pure-Rust DirectDraw Surface (`.dds`) + DX10 parser, mip decoder, and
//! lossless BCn-to-DGTEX (`.dgtex`) block-preserving tiler.
//!
//! Supports standard FourCC headers (`DXT1`, `DXT3`, `DXT5`, `ATI1`/`BC4U`,
//! `BC4S`, `ATI2`/`BC5U`, `BC5S`, uncompressed 32-bit RGBA/BGRA) as well as
//! `DX10` extended headers (`BC1`/`BC2`/`BC3`/`BC4`/`BC5`/`BC7` UNORM/SRGB/SNORM
//! and `R8G8B8A8`/`B8G8R8A8`).

use crate::bc;
use crate::dgtex::{self, DgtexFile, ACTION_ADD, ACTION_REPLACE};
use crate::rds5;
use crate::swizzle;
use serde::{Deserialize, Serialize};
use vise_studio_api::{ImageRgba, StudioError, StudioResult};

pub const DDS_MAGIC: &[u8; 4] = b"DDS ";
const DDS_HEADER_LEN: usize = 124;
const DDS_PIXELFORMAT_LEN: u32 = 32;
const DDS_DX10_LEN: usize = 20;
const DDS_BASE_DATA_OFFSET: usize = 4 + DDS_HEADER_LEN;

const DDPF_ALPHAPIXELS: u32 = 0x0000_0001;
const DDPF_FOURCC: u32 = 0x0000_0004;
const DDPF_RGB: u32 = 0x0000_0040;

const DDSCAPS2_CUBEMAP: u32 = 0x0000_0200;
const DDSCAPS2_VOLUME: u32 = 0x0020_0000;

const D3D10_RESOURCE_DIMENSION_TEXTURE2D: u32 = 3;
const DDS_RESOURCE_MISC_TEXTURECUBE: u32 = 0x0000_0004;

pub const DXGI_R8G8B8A8_TYPELESS: u32 = 27;
pub const DXGI_R8G8B8A8_UNORM: u32 = 28;
pub const DXGI_R8G8B8A8_UNORM_SRGB: u32 = 29;
pub const DXGI_BC1_TYPELESS: u32 = 70;
pub const DXGI_BC1_UNORM: u32 = bc::BC1_UNORM;
pub const DXGI_BC1_UNORM_SRGB: u32 = bc::BC1_UNORM_SRGB;
pub const DXGI_BC2_TYPELESS: u32 = 73;
pub const DXGI_BC2_UNORM: u32 = 74;
pub const DXGI_BC2_UNORM_SRGB: u32 = 75;
pub const DXGI_BC3_TYPELESS: u32 = 76;
pub const DXGI_BC3_UNORM: u32 = bc::BC3_UNORM;
pub const DXGI_BC3_UNORM_SRGB: u32 = bc::BC3_UNORM_SRGB;
pub const DXGI_BC4_TYPELESS: u32 = 79;
pub const DXGI_BC4_UNORM: u32 = bc::BC4_UNORM;
pub const DXGI_BC4_SNORM: u32 = bc::BC4_SNORM;
pub const DXGI_BC5_TYPELESS: u32 = 82;
pub const DXGI_BC5_UNORM: u32 = bc::BC5_UNORM;
pub const DXGI_BC5_SNORM: u32 = bc::BC5_SNORM;
pub const DXGI_B8G8R8A8_UNORM: u32 = 87;
pub const DXGI_B8G8R8A8_TYPELESS: u32 = 90;
pub const DXGI_B8G8R8A8_UNORM_SRGB: u32 = 91;
pub const DXGI_BC7_TYPELESS: u32 = 97;
pub const DXGI_BC7_UNORM: u32 = bc::BC7_UNORM;
pub const DXGI_BC7_UNORM_SRGB: u32 = bc::BC7_UNORM_SRGB;

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct DdsMipSpan {
    pub level: u32,
    pub width: u32,
    pub height: u32,
    pub offset: usize,
    pub size: usize,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct DdsInfo {
    pub width: u32,
    pub height: u32,
    pub mip_count: u32,
    pub dxgi_format: u32,
    pub format_name: String,
    pub is_dx10: bool,
    pub is_lossless_dgtex: bool,
    pub data_offset: usize,
    pub payload_bytes: usize,
    pub mip_spans: Vec<DdsMipSpan>,
}

#[derive(Debug, Clone, Copy)]
enum PixelKind {
    Bc { block_bytes: usize },
    Rgba8 { bgra: bool, force_opaque_alpha: bool },
}

#[derive(Debug, Clone)]
struct ParsedDds {
    info: DdsInfo,
    pixel_kind: PixelKind,
}

fn u32_at(bytes: &[u8], offset: usize) -> u32 {
    u32::from_le_bytes(bytes[offset..offset + 4].try_into().unwrap())
}

pub fn dxgi_format_name(dxgi: u32) -> String {
    let label = match dxgi {
        DXGI_R8G8B8A8_TYPELESS => "R8G8B8A8_TYPELESS",
        DXGI_R8G8B8A8_UNORM => "R8G8B8A8_UNORM",
        DXGI_R8G8B8A8_UNORM_SRGB => "R8G8B8A8_UNORM_SRGB",
        DXGI_BC1_TYPELESS => "BC1_TYPELESS",
        DXGI_BC1_UNORM => "BC1_UNORM",
        DXGI_BC1_UNORM_SRGB => "BC1_UNORM_SRGB",
        DXGI_BC2_TYPELESS => "BC2_TYPELESS",
        DXGI_BC2_UNORM => "BC2_UNORM",
        DXGI_BC2_UNORM_SRGB => "BC2_UNORM_SRGB",
        DXGI_BC3_TYPELESS => "BC3_TYPELESS",
        DXGI_BC3_UNORM => "BC3_UNORM",
        DXGI_BC3_UNORM_SRGB => "BC3_UNORM_SRGB",
        DXGI_BC4_TYPELESS => "BC4_TYPELESS",
        DXGI_BC4_UNORM => "BC4_UNORM",
        DXGI_BC4_SNORM => "BC4_SNORM",
        DXGI_BC5_TYPELESS => "BC5_TYPELESS",
        DXGI_BC5_UNORM => "BC5_UNORM",
        DXGI_BC5_SNORM => "BC5_SNORM",
        DXGI_B8G8R8A8_UNORM => "B8G8R8A8_UNORM",
        DXGI_B8G8R8A8_TYPELESS => "B8G8R8A8_TYPELESS",
        DXGI_B8G8R8A8_UNORM_SRGB => "B8G8R8A8_UNORM_SRGB",
        DXGI_BC7_TYPELESS => "BC7_TYPELESS",
        DXGI_BC7_UNORM => "BC7_UNORM",
        DXGI_BC7_UNORM_SRGB => "BC7_UNORM_SRGB",
        _ => return format!("DXGI_{dxgi}"),
    };
    label.to_string()
}

fn pixel_kind_for_dxgi(dxgi: u32, force_opaque_alpha: bool) -> StudioResult<PixelKind> {
    match dxgi {
        DXGI_BC1_TYPELESS
        | DXGI_BC1_UNORM
        | DXGI_BC1_UNORM_SRGB
        | DXGI_BC4_TYPELESS
        | DXGI_BC4_UNORM
        | DXGI_BC4_SNORM => Ok(PixelKind::Bc { block_bytes: 8 }),
        DXGI_BC2_TYPELESS
        | DXGI_BC2_UNORM
        | DXGI_BC2_UNORM_SRGB
        | DXGI_BC3_TYPELESS
        | DXGI_BC3_UNORM
        | DXGI_BC3_UNORM_SRGB
        | DXGI_BC5_TYPELESS
        | DXGI_BC5_UNORM
        | DXGI_BC5_SNORM
        | DXGI_BC7_TYPELESS
        | DXGI_BC7_UNORM
        | DXGI_BC7_UNORM_SRGB => Ok(PixelKind::Bc { block_bytes: 16 }),
        DXGI_R8G8B8A8_TYPELESS | DXGI_R8G8B8A8_UNORM | DXGI_R8G8B8A8_UNORM_SRGB => {
            Ok(PixelKind::Rgba8 {
                bgra: false,
                force_opaque_alpha,
            })
        }
        DXGI_B8G8R8A8_TYPELESS | DXGI_B8G8R8A8_UNORM | DXGI_B8G8R8A8_UNORM_SRGB => {
            Ok(PixelKind::Rgba8 {
                bgra: true,
                force_opaque_alpha,
            })
        }
        _ => Err(StudioError::invalid_format(format!(
            "unsupported DDS DXGI format {} ({})",
            dxgi,
            dxgi_format_name(dxgi)
        ))),
    }
}

fn target_dgtex_format(dxgi: u32) -> StudioResult<(u32, bool)> {
    match dxgi {
        DXGI_BC1_TYPELESS | DXGI_BC1_UNORM => Ok((bc::BC1_UNORM, true)),
        DXGI_BC1_UNORM_SRGB => Ok((bc::BC1_UNORM_SRGB, true)),
        DXGI_BC3_TYPELESS | DXGI_BC3_UNORM => Ok((bc::BC3_UNORM, true)),
        DXGI_BC3_UNORM_SRGB => Ok((bc::BC3_UNORM_SRGB, true)),
        DXGI_BC4_TYPELESS | DXGI_BC4_UNORM => Ok((bc::BC4_UNORM, true)),
        DXGI_BC4_SNORM => Ok((bc::BC4_SNORM, true)),
        DXGI_BC5_TYPELESS | DXGI_BC5_UNORM => Ok((bc::BC5_UNORM, true)),
        DXGI_BC5_SNORM => Ok((bc::BC5_SNORM, true)),
        DXGI_BC7_TYPELESS | DXGI_BC7_UNORM => Ok((bc::BC7_UNORM, true)),
        DXGI_BC7_UNORM_SRGB => Ok((bc::BC7_UNORM_SRGB, true)),
        // BC2 (DXT3) and uncompressed RGBA8/BGRA8 are transcoded per mip directly without PNG round-trip.
        DXGI_BC2_TYPELESS | DXGI_BC2_UNORM => Ok((bc::BC3_UNORM, false)),
        DXGI_BC2_UNORM_SRGB => Ok((bc::BC3_UNORM_SRGB, false)),
        DXGI_R8G8B8A8_TYPELESS
        | DXGI_R8G8B8A8_UNORM
        | DXGI_B8G8R8A8_TYPELESS
        | DXGI_B8G8R8A8_UNORM => Ok((bc::BC7_UNORM, false)),
        DXGI_R8G8B8A8_UNORM_SRGB | DXGI_B8G8R8A8_UNORM_SRGB => Ok((bc::BC7_UNORM_SRGB, false)),
        _ => Err(StudioError::invalid_argument(format!(
            "unsupported DDS format {} for .dgtex encoding",
            dxgi_format_name(dxgi)
        ))),
    }
}

fn parse_dds(bytes: &[u8]) -> StudioResult<ParsedDds> {
    if bytes.len() < DDS_BASE_DATA_OFFSET || &bytes[0..4] != DDS_MAGIC {
        return Err(StudioError::invalid_format("not a DDS file (missing 'DDS ' magic or truncated header)"));
    }
    let header_size = u32_at(bytes, 4);
    if header_size != DDS_HEADER_LEN as u32 {
        return Err(StudioError::invalid_format(format!(
            "invalid DDS_HEADER dwSize {header_size} (expected {DDS_HEADER_LEN})"
        )));
    }
    let height = u32_at(bytes, 12);
    let width = u32_at(bytes, 16);
    if width == 0 || height == 0 || width > 16384 || height > 16384 {
        return Err(StudioError::invalid_format(format!(
            "DDS dimensions {width}x{height} out of supported 1..=16384 range"
        )));
    }
    let raw_mips = u32_at(bytes, 28);
    let mip_count = if raw_mips == 0 { 1 } else { raw_mips };
    let max_mips = width.max(height).ilog2() + 1;
    if mip_count > max_mips || mip_count > 16 {
        return Err(StudioError::invalid_format(format!(
            "DDS mip count {mip_count} exceeds maximum {max_mips} for {width}x{height}"
        )));
    }

    let pf_size = u32_at(bytes, 76);
    if pf_size != DDS_PIXELFORMAT_LEN {
        return Err(StudioError::invalid_format(format!(
            "invalid DDS_PIXELFORMAT dwSize {pf_size} (expected {DDS_PIXELFORMAT_LEN})"
        )));
    }
    let pf_flags = u32_at(bytes, 80);
    let fourcc: [u8; 4] = bytes[84..88].try_into().unwrap();
    let rgb_bit_count = u32_at(bytes, 88);
    let r_mask = u32_at(bytes, 92);
    let g_mask = u32_at(bytes, 96);
    let b_mask = u32_at(bytes, 100);
    let a_mask = u32_at(bytes, 104);

    let caps2 = u32_at(bytes, 112);
    if caps2 & DDSCAPS2_CUBEMAP != 0 {
        return Err(StudioError::invalid_format("DDS cubemaps are not supported for 2D .dgtex conversion"));
    }
    if caps2 & DDSCAPS2_VOLUME != 0 {
        return Err(StudioError::invalid_format("DDS 3D volume textures are not supported"));
    }

    let mut is_dx10 = false;
    let mut data_offset = DDS_BASE_DATA_OFFSET;
    let mut force_opaque_alpha = false;

    let dxgi_format = if pf_flags & DDPF_FOURCC != 0 {
        match &fourcc {
            b"DXT1" => DXGI_BC1_UNORM,
            b"DXT2" | b"DXT3" => DXGI_BC2_UNORM,
            b"DXT4" | b"DXT5" => DXGI_BC3_UNORM,
            b"ATI1" | b"BC4U" => DXGI_BC4_UNORM,
            b"BC4S" => DXGI_BC4_SNORM,
            b"ATI2" | b"BC5U" => DXGI_BC5_UNORM,
            b"BC5S" => DXGI_BC5_SNORM,
            b"DX10" => {
                is_dx10 = true;
                data_offset = DDS_BASE_DATA_OFFSET + DDS_DX10_LEN;
                if bytes.len() < data_offset {
                    return Err(StudioError::invalid_format("truncated DDS DX10 extended header"));
                }
                let dxgi = u32_at(bytes, 128);
                let resource_dim = u32_at(bytes, 132);
                let misc_flag = u32_at(bytes, 136);
                let array_size = u32_at(bytes, 140);
                if resource_dim != D3D10_RESOURCE_DIMENSION_TEXTURE2D {
                    return Err(StudioError::invalid_format(format!(
                        "unsupported DX10 resourceDimension {resource_dim} (expected Texture2D = 3)"
                    )));
                }
                if misc_flag & DDS_RESOURCE_MISC_TEXTURECUBE != 0 {
                    return Err(StudioError::invalid_format("DX10 cubemaps are not supported"));
                }
                if array_size != 1 {
                    return Err(StudioError::invalid_format(format!(
                        "unsupported DX10 arraySize {array_size} (expected 1)"
                    )));
                }
                dxgi
            }
            other => {
                let tag = String::from_utf8_lossy(other);
                return Err(StudioError::invalid_format(format!(
                    "unsupported DDS FourCC '{tag}'"
                )));
            }
        }
    } else if pf_flags & DDPF_RGB != 0 {
        if rgb_bit_count != 32 {
            return Err(StudioError::invalid_format(format!(
                "unsupported uncompressed DDS bit depth {rgb_bit_count} (expected 32-bit RGBA/BGRA)"
            )));
        }
        let has_alpha = (pf_flags & DDPF_ALPHAPIXELS != 0) && a_mask == 0xFF00_0000;
        force_opaque_alpha = !has_alpha;
        if r_mask == 0x0000_00FF && g_mask == 0x0000_FF00 && b_mask == 0x00FF_0000 && (has_alpha || a_mask == 0) {
            DXGI_R8G8B8A8_UNORM
        } else if r_mask == 0x00FF_0000 && g_mask == 0x0000_FF00 && b_mask == 0x0000_00FF && (has_alpha || a_mask == 0) {
            DXGI_B8G8R8A8_UNORM
        } else {
            return Err(StudioError::invalid_format(format!(
                "unsupported 32-bit DDS channel masks R={r_mask:#010X} G={g_mask:#010X} B={b_mask:#010X} A={a_mask:#010X}"
            )));
        }
    } else {
        return Err(StudioError::invalid_format(format!(
            "unsupported DDS pixel format flags {pf_flags:#010X}"
        )));
    };

    let pixel_kind = pixel_kind_for_dxgi(dxgi_format, force_opaque_alpha)?;
    let (_, is_lossless_dgtex) = target_dgtex_format(dxgi_format)?;

    let mut mip_spans = Vec::with_capacity(mip_count as usize);
    let mut cursor = data_offset;
    for level in 0..mip_count {
        let mw = (width >> level).max(1);
        let mh = (height >> level).max(1);
        let mip_bytes = match pixel_kind {
            PixelKind::Bc { block_bytes } => {
                let bx = mw.div_ceil(4) as usize;
                let by = mh.div_ceil(4) as usize;
                bx.checked_mul(by)
                    .and_then(|blocks| blocks.checked_mul(block_bytes))
                    .ok_or_else(|| StudioError::out_of_bounds("DDS mip size overflow"))?
            }
            PixelKind::Rgba8 { .. } => (mw as usize)
                .checked_mul(mh as usize)
                .and_then(|px| px.checked_mul(4))
                .ok_or_else(|| StudioError::out_of_bounds("DDS mip size overflow"))?,
        };
        let end = cursor
            .checked_add(mip_bytes)
            .ok_or_else(|| StudioError::out_of_bounds("DDS payload offset overflow"))?;
        if end > bytes.len() {
            return Err(StudioError::out_of_bounds(format!(
                "truncated DDS payload at mip {level}: need {end} bytes, file has {}",
                bytes.len()
            )));
        }
        mip_spans.push(DdsMipSpan {
            level,
            width: mw,
            height: mh,
            offset: cursor,
            size: mip_bytes,
        });
        cursor = end;
    }

    Ok(ParsedDds {
        info: DdsInfo {
            width,
            height,
            mip_count,
            dxgi_format,
            format_name: dxgi_format_name(dxgi_format),
            is_dx10,
            is_lossless_dgtex,
            data_offset,
            payload_bytes: cursor - data_offset,
            mip_spans,
        },
        pixel_kind,
    })
}

/// Inspect a DDS file header, DX10 metadata, and validated mip byte spans.
pub fn inspect_dds(bytes: &[u8]) -> StudioResult<DdsInfo> {
    Ok(parse_dds(bytes)?.info)
}

fn expand5(v: u32) -> u32 {
    (v << 3) | (v >> 2)
}

fn expand6(v: u32) -> u32 {
    (v << 2) | (v >> 4)
}

fn decode_bc2_block(block: &[u8; 16]) -> [[u8; 4]; 16] {
    let alpha_bits = u64::from_le_bytes(block[0..8].try_into().unwrap());
    let c0 = u16::from_le_bytes([block[8], block[9]]);
    let c1 = u16::from_le_bytes([block[10], block[11]]);
    let idx = u32::from_le_bytes([block[12], block[13], block[14], block[15]]);

    let a = [
        expand5(((c0 >> 11) & 31) as u32),
        expand6(((c0 >> 5) & 63) as u32),
        expand5((c0 & 31) as u32),
    ];
    let b = [
        expand5(((c1 >> 11) & 31) as u32),
        expand6(((c1 >> 5) & 63) as u32),
        expand5((c1 & 31) as u32),
    ];
    // D3D11 BC2 always uses 4-color interpolation regardless of endpoint order.
    let pal = [
        [a[0] as u8, a[1] as u8, a[2] as u8],
        [b[0] as u8, b[1] as u8, b[2] as u8],
        [
            ((2 * a[0] + b[0] + 1) / 3) as u8,
            ((2 * a[1] + b[1] + 1) / 3) as u8,
            ((2 * a[2] + b[2] + 1) / 3) as u8,
        ],
        [
            ((a[0] + 2 * b[0] + 1) / 3) as u8,
            ((a[1] + 2 * b[1] + 1) / 3) as u8,
            ((a[2] + 2 * b[2] + 1) / 3) as u8,
        ],
    ];
    let mut px = [[0u8; 4]; 16];
    for p in 0..16 {
        let rgb = pal[((idx >> (2 * p)) & 3) as usize];
        let a4 = ((alpha_bits >> (4 * p)) & 0xF) as u8;
        px[p] = [rgb[0], rgb[1], rgb[2], a4 | (a4 << 4)];
    }
    px
}

fn decode_bc2_to_rgba(width: u32, height: u32, blocks: &[u8]) -> StudioResult<Vec<u8>> {
    let bx = width.div_ceil(4);
    let by = height.div_ceil(4);
    let need = (bx as usize) * (by as usize) * 16;
    if blocks.len() < need {
        return Err(StudioError::out_of_bounds(format!(
            "BC2 payload is {} bytes, need {need}",
            blocks.len()
        )));
    }
    let mut rgba = vec![0u8; (width as usize) * (height as usize) * 4];
    for by_i in 0..by {
        for bx_i in 0..bx {
            let at = ((by_i * bx + bx_i) as usize) * 16;
            let mut b = [0u8; 16];
            b.copy_from_slice(&blocks[at..at + 16]);
            let pix = decode_bc2_block(&b);
            for py in 0..4 {
                let y = by_i * 4 + py;
                if y >= height {
                    break;
                }
                for px_i in 0..4 {
                    let x = bx_i * 4 + px_i;
                    if x >= width {
                        break;
                    }
                    let dst = ((y * width + x) * 4) as usize;
                    rgba[dst..dst + 4].copy_from_slice(&pix[(py * 4 + px_i) as usize]);
                }
            }
        }
    }
    Ok(rgba)
}

fn canonical_bc_decode_format(dxgi: u32) -> Option<u32> {
    Some(match dxgi {
        DXGI_BC1_TYPELESS | DXGI_BC1_UNORM => bc::BC1_UNORM,
        DXGI_BC1_UNORM_SRGB => bc::BC1_UNORM_SRGB,
        DXGI_BC3_TYPELESS | DXGI_BC3_UNORM => bc::BC3_UNORM,
        DXGI_BC3_UNORM_SRGB => bc::BC3_UNORM_SRGB,
        DXGI_BC4_TYPELESS | DXGI_BC4_UNORM => bc::BC4_UNORM,
        DXGI_BC4_SNORM => bc::BC4_SNORM,
        DXGI_BC5_TYPELESS | DXGI_BC5_UNORM => bc::BC5_UNORM,
        DXGI_BC5_SNORM => bc::BC5_SNORM,
        DXGI_BC7_TYPELESS | DXGI_BC7_UNORM => bc::BC7_UNORM,
        DXGI_BC7_UNORM_SRGB => bc::BC7_UNORM_SRGB,
        _ => return None,
    })
}

fn decode_parsed_mip(parsed: &ParsedDds, bytes: &[u8], mip_level: u32) -> StudioResult<ImageRgba> {
    let span = parsed.info.mip_spans.get(mip_level as usize).ok_or_else(|| {
        StudioError::out_of_bounds(format!(
            "DDS mip level {mip_level} out of range (texture has {} mip(s))",
            parsed.info.mip_count
        ))
    })?;
    let payload = &bytes[span.offset..span.offset + span.size];

    let mut image = if let Some(bc_fmt) = canonical_bc_decode_format(parsed.info.dxgi_format) {
        bc::decode_bc_to_rgba(bc_fmt, span.width, span.height, payload, "")?
    } else if matches!(
        parsed.info.dxgi_format,
        DXGI_BC2_TYPELESS | DXGI_BC2_UNORM | DXGI_BC2_UNORM_SRGB
    ) {
        let rgba = decode_bc2_to_rgba(span.width, span.height, payload)?;
        ImageRgba {
            name: String::new(),
            width: span.width,
            height: span.height,
            mip: mip_level,
            mip_count: parsed.info.mip_count,
            codec: "rgba8".to_string(),
            fallback: String::new(),
            rgba,
        }
    } else {
        match parsed.pixel_kind {
            PixelKind::Rgba8 {
                bgra,
                force_opaque_alpha,
            } => {
                let mut rgba = payload.to_vec();
                for px in rgba.chunks_exact_mut(4) {
                    if bgra {
                        px.swap(0, 2);
                    }
                    if force_opaque_alpha {
                        px[3] = 255;
                    }
                }
                ImageRgba {
                    name: String::new(),
                    width: span.width,
                    height: span.height,
                    mip: mip_level,
                    mip_count: parsed.info.mip_count,
                    codec: "rgba8".to_string(),
                    fallback: String::new(),
                    rgba,
                }
            }
            PixelKind::Bc { .. } => {
                return Err(StudioError::invalid_argument(format!(
                    "no RGBA decoder for DDS format {}",
                    parsed.info.format_name
                )));
            }
        }
    };
    image.mip = mip_level;
    image.mip_count = parsed.info.mip_count;
    Ok(image)
}

/// Decode one mip level of a DDS texture into straight RGBA8 pixels.
pub fn decode_dds_mip_to_rgba(bytes: &[u8], mip_level: u32) -> StudioResult<ImageRgba> {
    let parsed = parse_dds(bytes)?;
    decode_parsed_mip(&parsed, bytes, mip_level)
}

/// Fit linear block rows from a DDS mip (`src_across` × `src_down`) into the
/// swizzle layout's expected grid (`dst_across` × `dst_down`), replicating the
/// edge block/row when NPOT halving rounds up.
fn fit_block_grid(
    src: &[u8],
    src_across: u32,
    src_down: u32,
    dst_across: u32,
    dst_down: u32,
    element: usize,
) -> StudioResult<Vec<u8>> {
    let expect_src = (src_across as usize) * (src_down as usize) * element;
    if src.len() != expect_src {
        return Err(StudioError::invalid_argument(format!(
            "DDS mip block buffer is {} bytes, expected {expect_src}",
            src.len()
        )));
    }
    if src_across == dst_across && src_down == dst_down {
        return Ok(src.to_vec());
    }
    let src_row_bytes = src_across as usize * element;
    let dst_row_bytes = dst_across as usize * element;
    let mut out = Vec::with_capacity(dst_row_bytes * dst_down as usize);
    for y in 0..dst_down {
        let sy = y.min(src_down - 1) as usize;
        let row = &src[sy * src_row_bytes..(sy + 1) * src_row_bytes];
        let copy_cols = src_across.min(dst_across) as usize;
        out.extend_from_slice(&row[..copy_cols * element]);
        if dst_across > src_across {
            let edge = &row[(src_across as usize - 1) * element..];
            for _ in src_across..dst_across {
                out.extend_from_slice(edge);
            }
        }
    }
    Ok(out)
}

/// Convert a `.dds` image into a Gfx10-tiled DGTX v2 (`.dgtex`) file.
///
/// For BC1/BC3/BC4/BC5/BC7 DDS inputs, every mip's compressed blocks are tiled
/// losslessly straight into the `.dgtex` payload with zero decoding or PNG
/// round-trip. Uncompressed RGBA8/BGRA8 and legacy BC2 inputs are encoded
/// directly per mip into BC7 / BC3 while preserving the full DDS mipchain.
pub fn dds_to_dgtex(
    bytes: &[u8],
    action: u32,
    key: u64,
    pool_rel: &str,
    mode_override: Option<u32>,
) -> StudioResult<Vec<u8>> {
    if action != ACTION_REPLACE && action != ACTION_ADD {
        return Err(StudioError::invalid_argument("unknown texture action (expected ACTION_REPLACE or ACTION_ADD)"));
    }
    if key == 0 {
        return Err(StudioError::invalid_argument("texture key must be non-zero"));
    }
    let mode = mode_override.unwrap_or(0);
    if mode > 511 {
        return Err(StudioError::invalid_argument(format!(
            "invalid descriptor tile mode {mode} (must be 0..=511)"
        )));
    }
    let pool_rel = dgtex::normalize_pool_rel(pool_rel, None)?;
    let parsed = parse_dds(bytes)?;
    let info = &parsed.info;
    let (target_dxgi, is_lossless) = target_dgtex_format(info.dxgi_format)?;
    let element = swizzle::element_bytes(target_dxgi).ok_or_else(|| {
        StudioError::invalid_argument(format!("unsupported target DGTEX format {target_dxgi}"))
    })?;
    let tile = swizzle::tile_for_mode(mode);
    let layout = swizzle::layout(info.width, info.height, info.mip_count, element, 4, tile)?;
    if layout.size > 32 << 20 {
        return Err(StudioError::invalid_argument("texture needs more than 32 pieces"));
    }

    let mut levels = Vec::with_capacity(layout.levels.len());
    for (idx, (span, level)) in info.mip_spans.iter().zip(layout.levels.iter()).enumerate() {
        let src_across = span.width.div_ceil(4);
        let src_down = span.height.div_ceil(4);
        let raw_blocks = if is_lossless {
            &bytes[span.offset..span.offset + span.size]
        } else {
            &[]
        };
        let level_blocks = if is_lossless {
            fit_block_grid(
                raw_blocks,
                src_across,
                src_down,
                level.across,
                level.down,
                element,
            )?
        } else {
            let decoded = decode_parsed_mip(&parsed, bytes, idx as u32)?;
            let encoded = bc::encode_rgba(target_dxgi, &decoded.rgba, span.width, span.height)?;
            fit_block_grid(
                &encoded,
                src_across,
                src_down,
                level.across,
                level.down,
                element,
            )?
        };
        levels.push(level_blocks);
    }

    let tiled = swizzle::tile_chain(&layout, &levels)?;
    if tiled.len() % 4096 != 0 {
        return Err(StudioError::invalid_argument("tiled payload is not a multiple of 4 KiB"));
    }
    let mut pieces = Vec::new();
    let mut left = tiled.len();
    while left > 0 {
        let take = left.min(1 << 20);
        let take = take - take % 4096;
        let take = if take == 0 { left } else { take.min(left) };
        pieces.push(take as u32);
        left -= take;
    }
    if pieces.len() > 32 {
        return Err(StudioError::invalid_argument("texture needs more than 32 pieces"));
    }

    let record = rds5::pack_descriptor(info.width, info.height, info.mip_count, target_dxgi, mode, 0);
    dgtex::write_dgtex(&DgtexFile {
        action,
        align: tile,
        key,
        record,
        pieces,
        pool_rel,
        data: tiled,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use vise_studio_api::StudioErrorKind;

    fn make_standard_dds(
        width: u32,
        height: u32,
        mips: u32,
        fourcc: &[u8; 4],
        payload: &[u8],
    ) -> Vec<u8> {
        let mut out = vec![0u8; DDS_BASE_DATA_OFFSET];
        out[0..4].copy_from_slice(DDS_MAGIC);
        out[4..8].copy_from_slice(&(DDS_HEADER_LEN as u32).to_le_bytes());
        out[8..12].copy_from_slice(&0x0002_1007u32.to_le_bytes()); // CAPS|HEIGHT|WIDTH|PIXELFORMAT|MIPMAPCOUNT
        out[12..16].copy_from_slice(&height.to_le_bytes());
        out[16..20].copy_from_slice(&width.to_le_bytes());
        out[28..32].copy_from_slice(&mips.to_le_bytes());
        out[76..80].copy_from_slice(&DDS_PIXELFORMAT_LEN.to_le_bytes());
        out[80..84].copy_from_slice(&DDPF_FOURCC.to_le_bytes());
        out[84..88].copy_from_slice(fourcc);
        out[108..112].copy_from_slice(&0x0040_1008u32.to_le_bytes());
        out.extend_from_slice(payload);
        out
    }

    fn make_dx10_dds(
        width: u32,
        height: u32,
        mips: u32,
        dxgi_format: u32,
        payload: &[u8],
    ) -> Vec<u8> {
        let mut out = make_standard_dds(width, height, mips, b"DX10", &[]);
        out.extend_from_slice(&dxgi_format.to_le_bytes());
        out.extend_from_slice(&D3D10_RESOURCE_DIMENSION_TEXTURE2D.to_le_bytes());
        out.extend_from_slice(&0u32.to_le_bytes()); // miscFlag
        out.extend_from_slice(&1u32.to_le_bytes()); // arraySize
        out.extend_from_slice(&0u32.to_le_bytes()); // miscFlags2
        out.extend_from_slice(payload);
        out
    }

    fn make_uncompressed_rgba_dds(
        width: u32,
        height: u32,
        mips: u32,
        bgra: bool,
        payload: &[u8],
    ) -> Vec<u8> {
        let mut out = vec![0u8; DDS_BASE_DATA_OFFSET];
        out[0..4].copy_from_slice(DDS_MAGIC);
        out[4..8].copy_from_slice(&(DDS_HEADER_LEN as u32).to_le_bytes());
        out[8..12].copy_from_slice(&0x0002_1007u32.to_le_bytes());
        out[12..16].copy_from_slice(&height.to_le_bytes());
        out[16..20].copy_from_slice(&width.to_le_bytes());
        out[28..32].copy_from_slice(&mips.to_le_bytes());
        out[76..80].copy_from_slice(&DDS_PIXELFORMAT_LEN.to_le_bytes());
        out[80..84].copy_from_slice(&(DDPF_RGB | DDPF_ALPHAPIXELS).to_le_bytes());
        out[88..92].copy_from_slice(&32u32.to_le_bytes());
        if bgra {
            out[92..96].copy_from_slice(&0x00FF_0000u32.to_le_bytes());
            out[96..100].copy_from_slice(&0x0000_FF00u32.to_le_bytes());
            out[100..104].copy_from_slice(&0x0000_00FFu32.to_le_bytes());
        } else {
            out[92..96].copy_from_slice(&0x0000_00FFu32.to_le_bytes());
            out[96..100].copy_from_slice(&0x0000_FF00u32.to_le_bytes());
            out[100..104].copy_from_slice(&0x00FF_0000u32.to_le_bytes());
        }
        out[104..108].copy_from_slice(&0xFF00_0000u32.to_le_bytes());
        out.extend_from_slice(payload);
        out
    }

    fn solid_rgba(w: u32, h: u32, px: [u8; 4]) -> Vec<u8> {
        let mut v = Vec::with_capacity((w * h * 4) as usize);
        for _ in 0..w * h {
            v.extend_from_slice(&px);
        }
        v
    }

    #[test]
    fn standard_dxt1_multimip_lossless_block_preserving_roundtrip() {
        let w = 16u32;
        let h = 16u32;
        let mips = 3u32; // 16x16, 8x8, 4x4
        let mip0 = bc::encode_bc1(&solid_rgba(16, 16, [240, 40, 60, 255]), 16, 16).unwrap();
        let mip1 = bc::encode_bc1(&solid_rgba(8, 8, [40, 220, 80, 255]), 8, 8).unwrap();
        let mip2 = bc::encode_bc1(&solid_rgba(4, 4, [50, 90, 240, 255]), 4, 4).unwrap();
        let mut payload = Vec::new();
        payload.extend_from_slice(&mip0);
        payload.extend_from_slice(&mip1);
        payload.extend_from_slice(&mip2);

        let dds = make_standard_dds(w, h, mips, b"DXT1", &payload);
        let info = inspect_dds(&dds).unwrap();
        assert_eq!(info.width, 16);
        assert_eq!(info.height, 16);
        assert_eq!(info.mip_count, 3);
        assert_eq!(info.dxgi_format, DXGI_BC1_UNORM);
        assert_eq!(info.format_name, "BC1_UNORM");
        assert!(!info.is_dx10);
        assert!(info.is_lossless_dgtex);
        assert_eq!(info.mip_spans.len(), 3);
        assert_eq!(info.mip_spans[0].size, mip0.len());
        assert_eq!(info.mip_spans[1].size, mip1.len());
        assert_eq!(info.mip_spans[2].size, mip2.len());

        // Decode mip 0 and mip 2 to RGBA and verify distinct colors.
        let img0 = decode_dds_mip_to_rgba(&dds, 0).unwrap();
        assert_eq!((img0.width, img0.height, img0.mip, img0.mip_count), (16, 16, 0, 3));
        assert!(img0.rgba[0] > 210 && img0.rgba[1] < 80);
        let img2 = decode_dds_mip_to_rgba(&dds, 2).unwrap();
        assert_eq!((img2.width, img2.height, img2.mip, img2.mip_count), (4, 4, 2, 3));
        assert!(img2.rgba[2] > 210 && img2.rgba[0] < 90);

        // Lossless block-preserving conversion into .dgtex.
        let key = 0x1122_3344_5566_7788u64;
        let dgtex_bytes = dds_to_dgtex(
            &dds,
            ACTION_ADD,
            key,
            r"data\ttdb\vehicles\ttdb_vehicles.ttpf",
            Some(0),
        )
        .unwrap();
        let parsed = dgtex::read_dgtex(&dgtex_bytes).unwrap();
        assert_eq!(parsed.key, key);
        assert_eq!(parsed.action, ACTION_ADD);
        assert_eq!(parsed.align, 65536);

        let (dw, dh, dmips, dfmt, _, _, dmode, _) = rds5::descriptor_fields(&parsed.record);
        assert_eq!((dw, dh, dmips, dfmt, dmode), (16, 16, 3, DXGI_BC1_UNORM, 0));

        // Detile EVERY mip and prove exact bit-for-bit preservation of the BC1 blocks.
        let layout = swizzle::layout(16, 16, 3, 8, 4, 65536).unwrap();
        assert_eq!(swizzle::detile_mip(&layout, 0, &parsed.data).unwrap(), mip0);
        assert_eq!(swizzle::detile_mip(&layout, 1, &parsed.data).unwrap(), mip1);
        assert_eq!(swizzle::detile_mip(&layout, 2, &parsed.data).unwrap(), mip2);
    }

    #[test]
    fn dx10_bc7_srgb_and_4k_tile_mode_roundtrip() {
        let w = 32u32;
        let h = 16u32;
        let mips = 2u32;
        // Distinct bytes per block to verify exact lossless preservation under 4 KiB tiling (mode = 2).
        let mut mip0 = bc::encode_bc7(&solid_rgba(32, 16, [180, 90, 210, 200]), 32, 16).unwrap();
        let mip1 = bc::encode_bc7(&solid_rgba(16, 8, [60, 175, 130, 255]), 16, 8).unwrap();
        // Perturb a block to confirm bit-identity survives tiling/detiling untouched.
        mip0[16..32].copy_from_slice(&bc::encode_bc7(&solid_rgba(4, 4, [15, 240, 100, 128]), 4, 4).unwrap());
        let mut payload = Vec::new();
        payload.extend_from_slice(&mip0);
        payload.extend_from_slice(&mip1);

        let dds = make_dx10_dds(w, h, mips, DXGI_BC7_UNORM_SRGB, &payload);
        let info = inspect_dds(&dds).unwrap();
        assert!(info.is_dx10);
        assert!(info.is_lossless_dgtex);
        assert_eq!(info.dxgi_format, DXGI_BC7_UNORM_SRGB);
        assert_eq!(info.format_name, "BC7_UNORM_SRGB");
        assert_eq!(info.data_offset, 148);

        let dgtex_bytes = dds_to_dgtex(
            &dds,
            ACTION_REPLACE,
            0xABCD_EF01_2345_6789,
            "data/ttdb/ui/ttdb_ui.ttpf",
            Some(2),
        )
        .unwrap();
        let parsed = dgtex::read_dgtex(&dgtex_bytes).unwrap();
        assert_eq!(parsed.align, 4096);
        let layout = swizzle::layout(w, h, mips, 16, 4, 4096).unwrap();
        assert_eq!(swizzle::detile_mip(&layout, 0, &parsed.data).unwrap(), mip0);
        assert_eq!(swizzle::detile_mip(&layout, 1, &parsed.data).unwrap(), mip1);

        let decoded_dgtex = dgtex::decode_dgtex_to_rgba(&dgtex_bytes).unwrap();
        let decoded_dds = decode_dds_mip_to_rgba(&dds, 0).unwrap();
        assert_eq!(decoded_dgtex.rgba, decoded_dds.rgba);
    }

    #[test]
    fn dx10_rgba8_and_legacy_bgra_and_dxt3_roundtrip() {
        // 1. DX10 R8G8B8A8_UNORM -> BC7_UNORM .dgtex
        let px0 = solid_rgba(8, 8, [220, 48, 120, 255]);
        let px1 = solid_rgba(4, 4, [220, 48, 120, 255]);
        let mut payload = px0.clone();
        payload.extend_from_slice(&px1);
        let dds = make_dx10_dds(8, 8, 2, DXGI_R8G8B8A8_UNORM, &payload);
        let info = inspect_dds(&dds).unwrap();
        assert!(!info.is_lossless_dgtex);
        assert_eq!(info.format_name, "R8G8B8A8_UNORM");
        let img = decode_dds_mip_to_rgba(&dds, 0).unwrap();
        assert_eq!(img.rgba, px0);

        let dgtex_bytes = dds_to_dgtex(&dds, ACTION_ADD, 0xCAFE_BABE_0000_0001, "pack/test.ttpf", None).unwrap();
        let decoded = dgtex::decode_dgtex_to_rgba(&dgtex_bytes).unwrap();
        assert_eq!((decoded.width, decoded.height, decoded.mip_count), (8, 8, 2));
        for ch in decoded.rgba.chunks_exact(4) {
            assert!((ch[0] as i32 - 220).abs() <= 4);
            assert!((ch[1] as i32 - 48).abs() <= 4);
            assert!((ch[2] as i32 - 120).abs() <= 4);
            assert!((ch[3] as i32 - 255).abs() <= 4);
        }

        // 2. Legacy uncompressed BGRA8 swaps channels to RGBA8 on decode.
        let bgra_px = solid_rgba(4, 4, [10, 20, 230, 180]); // B=10, G=20, R=230, A=180
        let bgra_dds = make_uncompressed_rgba_dds(4, 4, 1, true, &bgra_px);
        let decoded_bgra = decode_dds_mip_to_rgba(&bgra_dds, 0).unwrap();
        assert_eq!(&decoded_bgra.rgba[0..4], &[230, 20, 10, 180]);

        // 3. Standard DXT3 (BC2) decodes explicit 4-bit alpha and transcodes to BC3 .dgtex.
        let mut bc2_block = [0u8; 16];
        bc2_block[0..8].copy_from_slice(&0x8888_8888_8888_8888u64.to_le_bytes()); // alpha 0x88 = 136
        bc2_block[8..10].copy_from_slice(&0xF800u16.to_le_bytes()); // pure red RGB565
        bc2_block[10..12].copy_from_slice(&0x001Fu16.to_le_bytes()); // pure blue RGB565
        // all indices = 0 -> pure red
        let dxt3 = make_standard_dds(4, 4, 1, b"DXT3", &bc2_block);
        let img3 = decode_dds_mip_to_rgba(&dxt3, 0).unwrap();
        assert_eq!(&img3.rgba[0..4], &[255, 0, 0, 0x88]);
        let dgtex3 = dds_to_dgtex(&dxt3, ACTION_ADD, 0xBEEF_0001, "pack/test.ttpf", None).unwrap();
        let dec3 = dgtex::decode_dgtex_to_rgba(&dgtex3).unwrap();
        assert!((dec3.rgba[0] as i32 - 255).abs() <= 4);
        assert!((dec3.rgba[3] as i32 - 0x88).abs() <= 4);
    }

    #[test]
    fn standard_ati1_ati2_dxt5_and_npot_mips_work() {
        let ati1 = make_standard_dds(4, 4, 1, b"ATI1", &bc::encode_bc4(&solid_rgba(4, 4, [150, 150, 150, 255]), 4, 4, false).unwrap());
        assert_eq!(inspect_dds(&ati1).unwrap().dxgi_format, DXGI_BC4_UNORM);
        let ati2 = make_standard_dds(4, 4, 1, b"ATI2", &bc::encode_bc5(&solid_rgba(4, 4, [128, 128, 255, 255]), 4, 4, false).unwrap());
        assert_eq!(inspect_dds(&ati2).unwrap().dxgi_format, DXGI_BC5_UNORM);
        let dxt5 = make_standard_dds(4, 4, 1, b"DXT5", &bc::encode_bc3(&solid_rgba(4, 4, [10, 200, 30, 90]), 4, 4).unwrap());
        assert_eq!(inspect_dds(&dxt5).unwrap().dxgi_format, DXGI_BC3_UNORM);

        // NPOT 17x17 with 2 mips: mip0 is 5x5 blocks, mip1 is 8x8 -> 2x2 DDS blocks vs 3x3 swizzle grid.
        let m0 = vec![0xAAu8; 5 * 5 * 8];
        let m1 = vec![0x55u8; 2 * 2 * 8];
        let mut pay = m0;
        pay.extend_from_slice(&m1);
        let npot = make_standard_dds(17, 17, 2, b"DXT1", &pay);
        let out = dds_to_dgtex(&npot, ACTION_ADD, 0x9999, "pack/npot.ttpf", None).unwrap();
        assert_eq!(dgtex::read_dgtex(&out).unwrap().key, 0x9999);
    }

    #[test]
    fn malformed_and_truncated_dds_rejected() {
        // Bad magic
        assert_eq!(inspect_dds(b"NOT_DDS_DATA").unwrap_err().kind, StudioErrorKind::InvalidFormat);
        // Truncated base header
        assert_eq!(inspect_dds(&[b'D', b'D', b'S', b' ', 0, 0]).unwrap_err().kind, StudioErrorKind::InvalidFormat);
        // Bad header dwSize
        let mut bad_sz = make_standard_dds(4, 4, 1, b"DXT1", &[0u8; 8]);
        bad_sz[4..8].copy_from_slice(&100u32.to_le_bytes());
        assert_eq!(inspect_dds(&bad_sz).unwrap_err().kind, StudioErrorKind::InvalidFormat);
        // Truncated DX10 header
        let mut bad_dx10 = make_standard_dds(4, 4, 1, b"DX10", &[]);
        bad_dx10.extend_from_slice(&[0u8; 10]);
        assert_eq!(inspect_dds(&bad_dx10).unwrap_err().kind, StudioErrorKind::InvalidFormat);
        // Truncated pixel payload
        let trunc = make_standard_dds(8, 8, 1, b"DXT1", &[0u8; 16]); // needs 4*8 = 32 bytes
        assert_eq!(inspect_dds(&trunc).unwrap_err().kind, StudioErrorKind::OutOfBounds);
        // Cubemap rejected
        let mut cube = make_standard_dds(4, 4, 1, b"DXT1", &[0u8; 8]);
        cube[112..116].copy_from_slice(&DDSCAPS2_CUBEMAP.to_le_bytes());
        assert_eq!(inspect_dds(&cube).unwrap_err().kind, StudioErrorKind::InvalidFormat);
        // DX10 arraySize > 1 rejected
        let mut arr = make_dx10_dds(4, 4, 1, DXGI_BC7_UNORM, &[0u8; 16]);
        arr[140..144].copy_from_slice(&2u32.to_le_bytes());
        assert_eq!(inspect_dds(&arr).unwrap_err().kind, StudioErrorKind::InvalidFormat);
        // Zero dimensions rejected
        let zero = make_standard_dds(0, 4, 1, b"DXT1", &[]);
        assert_eq!(inspect_dds(&zero).unwrap_err().kind, StudioErrorKind::InvalidFormat);
        // Excessive mip count rejected
        let too_many_mips = make_standard_dds(4, 4, 6, b"DXT1", &[0u8; 128]);
        assert_eq!(inspect_dds(&too_many_mips).unwrap_err().kind, StudioErrorKind::InvalidFormat);
        // Out-of-range mip decode rejected
        let ok_dds = make_standard_dds(4, 4, 1, b"DXT1", &[0u8; 8]);
        assert_eq!(decode_dds_mip_to_rgba(&ok_dds, 1).unwrap_err().kind, StudioErrorKind::OutOfBounds);
        // Zero key rejected for dds_to_dgtex
        assert_eq!(
            dds_to_dgtex(&ok_dds, ACTION_ADD, 0, "pack/a.ttpf", None).unwrap_err().kind,
            StudioErrorKind::InvalidArgument
        );
    }
}
