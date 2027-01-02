//! Clean-room MIT reader and writer for VISE texture pools.
//!
//! RDS5/ETPF directories, Gfx10 64 KiB (and 4 KiB) tiling, BC1/BC3/BC5/BC7,
//! and DGTX v2 `.dgtex` files. [`TtpfPool`] reads a real RDS5 file without
//! loading it, and decodes stored, zlib and Xbox Series BCPack chunks.
//! [`decompress_chunk`] still reports BCPack as unsupported so older callers
//! keep their existing error.

mod bc;
mod bcpack;
pub mod dds;
mod dgtex;
mod pool;
mod rds5;
mod swizzle;
mod zlib;

pub use dds::{dds_to_dgtex, decode_dds_mip_to_rgba, inspect_dds, DdsInfo, DdsMipSpan};
pub use pool::{DecodedRgba, TtpfError, TtpfPool, TtpfPoolInfo, TtpfTextureEntry};

pub use bc::{
    decode_bc_to_rgba, decode_bc1_block, decode_bc3_block, decode_bc4_rgba_block, decode_bc5_block,
    decode_bc7_block, encode_bc1, encode_bc3, encode_bc4, encode_bc5, encode_bc7, encode_rgba,
    BC1_UNORM, BC1_UNORM_SRGB, BC3_UNORM, BC3_UNORM_SRGB, BC4_SNORM, BC4_UNORM, BC5_SNORM,
    BC5_UNORM, BC7_UNORM, BC7_UNORM_SRGB,
};
pub use dgtex::{
    normalize_pool_rel, rgba_to_dgtex_with_mips,
    decode_dgtex_to_rgba, read_dgtex, rgba_to_dgtex, valid_pool_rel, write_dgtex, DgtexFile, ACTION_ADD,
    ACTION_REPLACE, HEAD_BYTES, VERSION,
};
pub use rds5::{
    decompress_chunk, descriptor_fields, inspect_ttpf, pack_chunk_word, pack_descriptor, read_virtual, EtpfTexture,
    Rds5Chunk, TtpInspect, CODEC_BCPACK_FLAG, CODEC_STORED, CODEC_ZLIB,
};
pub use swizzle::{detile_blocks, layout, tile_blocks, tile_chain, tile_for_mode, Layout, Level};
pub use vise_studio_api as api;

use vise_studio_api::ImageRgba;
use vise_studio_api::StudioResult;

/// Inspect an `.ttpf` / RDS5 image: header, chunk index, ETPF textures.
pub fn inspect(bytes: &[u8]) -> StudioResult<TtpInspect> {
    inspect_ttpf(bytes)
}

/// Decode a linear BCn mip to straight RGBA8.
pub fn decode_bc(format: u32, width: u32, height: u32, blocks: &[u8]) -> StudioResult<ImageRgba> {
    decode_bc_to_rgba(format, width, height, blocks, "")
}

#[cfg(test)]
mod tests {
    use super::*;
    use vise_studio_api::StudioErrorKind;

    fn solid(w: u32, h: u32, rgba: [u8; 4]) -> Vec<u8> {
        let mut v = Vec::with_capacity((w * h * 4) as usize);
        for _ in 0..w * h {
            v.extend_from_slice(&rgba);
        }
        v
    }

    fn max_err(a: &[u8], b: &[u8]) -> i32 {
        a.iter().zip(b).map(|(x, y)| (*x as i32 - *y as i32).abs()).max().unwrap_or(0)
    }

    #[test]
    fn bc1_bc3_bc5_bc7_roundtrip_is_close() {
        let w = 8u32;
        let h = 8u32;
        // Two colours, split on a 4×4 boundary so each BC block has a real pair of endpoints.
        let mut img = solid(w, h, [32, 48, 200, 255]);
        for y in 0..h {
            for x in 4..w {
                let i = ((y * w + x) * 4) as usize;
                img[i..i + 4].copy_from_slice(&[220, 24, 24, 255]);
            }
        }

        let b1 = encode_bc1(&img, w, h).unwrap();
        let d1 = decode_bc(BC1_UNORM, w, h, &b1).unwrap();
        assert!(max_err(&d1.rgba, &img) <= 16, "bc1 err {}", max_err(&d1.rgba, &img));

        let mut img3 = img.clone();
        for px in img3.chunks_exact_mut(4) {
            if px[0] > 200 {
                px[3] = 180;
            }
        }
        let b3 = encode_bc3(&img3, w, h).unwrap();
        let d3 = decode_bc(BC3_UNORM, w, h, &b3).unwrap();
        assert!(max_err(&d3.rgba, &img3) <= 16, "bc3 err {}", max_err(&d3.rgba, &img3));

        let mut nrm = solid(w, h, [180, 70, 128, 255]);
        nrm[0..4].copy_from_slice(&[128, 128, 255, 255]);
        let b5 = encode_bc5(&nrm, w, h, false).unwrap();
        let d5 = decode_bc(BC5_UNORM, w, h, &b5).unwrap();
        for i in (0..d5.rgba.len()).step_by(4) {
            let dx = d5.rgba[i] as i32 - nrm[i] as i32;
            let dy = d5.rgba[i + 1] as i32 - nrm[i + 1] as i32;
            assert!(dx.abs() <= 4 && dy.abs() <= 4, "bc5 xy {dx},{dy}");
            assert!(d5.rgba[i + 3] == 255);
            assert!(d5.rgba[i + 2] > 128, "z should be positive");
        }

        let b7 = encode_bc7(&img3, w, h).unwrap();
        let d7 = decode_bc(BC7_UNORM, w, h, &b7).unwrap();
        assert!(max_err(&d7.rgba, &img3) <= 4, "bc7 err {}", max_err(&d7.rgba, &img3));
    }

    #[test]
    fn bc7_mode6_block_and_reserved() {
        let px = [[200u8, 10, 10, 255]; 16];
        let block = bc::encode_bc7_block(&px);
        assert_eq!(block[0] & 0x7F, 0x40, "mode 6 bit");
        let decoded = decode_bc7_block(&block);
        for p in decoded {
            assert!((p[0] as i32 - 200).abs() <= 2);
            assert!(p[3] > 250);
        }
        assert_eq!(decode_bc7_block(&[0u8; 16]), [[0u8; 4]; 16]);
    }

    #[test]
    fn tile_detile_64k_roundtrip() {
        let w = 32u32;
        let h = 16u32;
        let element = 16usize;
        let across = w / 4;
        let down = h / 4;
        let mut linear = vec![0u8; (across * down) as usize * element];
        for (i, b) in linear.iter_mut().enumerate() {
            *b = (i * 17 + 3) as u8;
        }
        let tiled = tile_blocks(&linear, w, h, element, 4, 65536).unwrap();
        assert!(tiled.len() >= 65536);
        let back = detile_blocks(&tiled, w, h, element, 4, 65536).unwrap();
        assert_eq!(back, linear);

        let tiled4 = tile_blocks(&linear, w, h, element, 4, 4096).unwrap();
        let back4 = detile_blocks(&tiled4, w, h, element, 4, 4096).unwrap();
        assert_eq!(back4, linear);
    }

    fn chunk_row(off: u64, va: u64, codec: u32, pad: u64) -> [u8; 8] {
        pack_chunk_word(off, va, codec, pad).to_le_bytes()
    }

    #[test]
    fn synthetic_rds5_etpf_stored_zlib_and_bcpack() {
        let stored = vec![0xABu8; 4096];
        let logical_z = vec![0x5Au8; 4096];
        let zstream = zlib::zlib_store(&logical_z).unwrap();

        let entry_count = 4u32;
        let etpf = (16u64 + entry_count as u64 * 8).div_ceil(256) * 256;
        assert_eq!(etpf, 256);
        // directory: 16 + 1*24 = 40, payload starts at 512
        let stored_off = 512u64;
        let zlib_off = 512 + 4096;
        // pad zlib file span up to 256-byte alignment
        let z_span = (zstream.len() as u64).div_ceil(256) * 256;
        let pad = z_span - zstream.len() as u64;
        let bc_off = zlib_off + z_span;
        let bc_payload = vec![0u8; 256];
        let end_off = bc_off + 256;

        let mut file = vec![0u8; end_off as usize];
        file[0..4].copy_from_slice(b"RDS5");
        file[4..8].copy_from_slice(&entry_count.to_le_bytes());
        let logical_end = 4096u64 * 4;
        let flags = 0x11u64;
        let size_word = logical_end | (flags << 56);
        file[8..16].copy_from_slice(&size_word.to_le_bytes());
        let rows = [
            chunk_row(stored_off, 0, CODEC_STORED, 0),
            chunk_row(zlib_off, 4096, CODEC_ZLIB, pad),
            chunk_row(bc_off, 8192, CODEC_BCPACK_FLAG | 0x18, 0), // 0x1C BC7
            chunk_row(end_off, logical_end, 0, 0),
        ];
        for (i, row) in rows.iter().enumerate() {
            file[16 + i * 8..24 + i * 8].copy_from_slice(row);
        }
        file[etpf as usize..etpf as usize + 4].copy_from_slice(b"ETPF");
        file[etpf as usize + 4..etpf as usize + 8].copy_from_slice(&634u32.to_le_bytes());
        file[etpf as usize + 8..etpf as usize + 12].copy_from_slice(&1u32.to_le_bytes());
        let rec = pack_descriptor(32, 16, 1, BC7_UNORM, 0, 1); // base page 1 → VA 4096
        let dir = etpf as usize + 16;
        file[dir..dir + 16].copy_from_slice(&rec);
        let key = 0x0123_4567_89AB_CDEFu64;
        file[dir + 16..dir + 24].copy_from_slice(&key.to_le_bytes());
        file[stored_off as usize..stored_off as usize + 4096].copy_from_slice(&stored);
        file[zlib_off as usize..zlib_off as usize + zstream.len()].copy_from_slice(&zstream);
        file[bc_off as usize..bc_off as usize + 256].copy_from_slice(&bc_payload);

        let info = inspect_ttpf(&file).unwrap();
        assert_eq!(info.entry_count, 4);
        assert_eq!(info.logical_end, logical_end);
        assert_eq!(info.flags, flags as u32);
        assert_eq!(info.etpf_offset, 256);
        assert_eq!(info.textures.len(), 1);
        assert_eq!(info.textures[0].key, key);
        assert_eq!(info.textures[0].width, 32);
        assert_eq!(info.textures[0].height, 16);
        assert_eq!(info.textures[0].format, BC7_UNORM);
        assert_eq!(info.textures[0].mip_count, 1);
        assert_eq!(info.textures[0].data_offset, Some(4096));
        assert!(info.chunks[2].is_bcpack());
        assert_eq!(decompress_chunk(&file, &info.chunks[0]).unwrap(), stored);
        assert_eq!(decompress_chunk(&file, &info.chunks[1]).unwrap(), logical_z);
        let err = decompress_chunk(&file, &info.chunks[2]).unwrap_err();
        assert_eq!(err.kind, StudioErrorKind::UnsupportedCompression);
    }

    #[test]
    fn dgtex_write_read_decode() {
        let w = 8u32;
        let h = 8u32;
        let rgba = solid(w, h, [220, 30, 40, 255]);
        let bytes = rgba_to_dgtex(&rgba, w, h, BC7_UNORM, ACTION_ADD, 0x55, r"data\ttdb\ui\ttdb_ui.ttpf", 0).unwrap();
        let parsed = read_dgtex(&bytes).unwrap();
        assert_eq!(parsed.action, ACTION_ADD);
        assert_eq!(parsed.align, 65536);
        assert_eq!(parsed.key, 0x55);
        assert_eq!(parsed.pool_rel, r"data\ttdb\ui\ttdb_ui.ttpf");
        assert_eq!(parsed.pieces.iter().sum::<u32>() as usize, parsed.data.len());
        let image = decode_dgtex_to_rgba(&bytes).unwrap();
        assert_eq!(image.width, w);
        assert_eq!(image.height, h);
        assert_eq!(image.codec, "rgba8");
        assert!(max_err(&image.rgba, &rgba) <= 4);
        let again = write_dgtex(&parsed).unwrap();
        assert_eq!(read_dgtex(&again).unwrap().data, parsed.data);
    }

    #[test]
    fn bc4_unorm_snorm_and_multimip_dgtex_roundtrip() {
        let w = 16u32;
        let h = 16u32;
        let rgba = solid(w, h, [196, 196, 196, 255]);
        let enc_u = encode_bc4(&rgba, w, h, false).unwrap();
        let dec_u = decode_bc(BC4_UNORM, w, h, &enc_u).unwrap();
        assert!(max_err(&dec_u.rgba, &rgba) <= 4);

        let enc_s = encode_bc4(&rgba, w, h, true).unwrap();
        let dec_s = decode_bc(BC4_SNORM, w, h, &enc_s).unwrap();
        assert!(max_err(&dec_s.rgba, &rgba) <= 6);

        let dgtex = rgba_to_dgtex_with_mips(
            &rgba,
            w,
            h,
            BC4_UNORM,
            ACTION_REPLACE,
            0x77,
            r"data\ttdb\ui\ttdb_ui.ttpf",
            2,
            5,
        )
        .unwrap();
        let img = decode_dgtex_to_rgba(&dgtex).unwrap();
        assert_eq!((img.width, img.height, img.mip_count), (w, h, 5));
        assert!(max_err(&img.rgba, &rgba) <= 4);
    }
}
