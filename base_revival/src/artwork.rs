//! Zero-dependency local `.mtb` -> `.tbody` (DDS) -> PNG data-URL artwork loader.
//!
//! Reads official Disney Infinity 3.0 UI textures directly from the user's local
//! installation (`assets/ui/**/*.mtb` -> `assets/textures/<hash>.tbody`) with an
//! in-memory cache — zero copyrighted artwork bundled in `Infinity Online Revival.exe`,
//! and automatic support for modded characters installed in `assets/ui/`.

use std::collections::HashMap;
use std::fs;
use std::path::{Path, PathBuf};

/// Subfolders under `<game_dir>/assets/ui/` searched for `<icon>.mtb`.
const UI_SUBDIRS: &[&str] = &[
    "icons",
    "virtualreadercharacters",
    "charactericons",
    "worldicons",
    "felargeigps",
];

/// In-memory cache mapping `icon_name` -> `Option<String>` (`"data:image/png;base64,..."`).
#[derive(Default)]
pub struct ArtworkCache {
    cache: HashMap<String, Option<String>>,
}

impl ArtworkCache {
    pub fn new() -> Self {
        Self::default()
    }

    /// Resolve and decode `<icon_name>` from `<game_dir>` into a PNG data URL (cached).
    pub fn get_or_load(&mut self, game_dir: &Path, icon_name: &str) -> Option<String> {
        let key = icon_name.trim().to_ascii_lowercase();
        if key.is_empty() {
            return None;
        }
        if let Some(cached) = self.cache.get(&key) {
            return cached.clone();
        }
        let loaded = load_icon_as_png_data_url(game_dir, &key);
        self.cache.insert(key, loaded.clone());
        loaded
    }
}

/// Find `<icon>.mtb`, extract its 64-bit big-endian texture hash, read
/// `assets/textures/<hash:016x>.tbody` (standard DDS), decode to RGBA8, and return
/// `"data:image/png;base64,..."`.
pub fn load_icon_as_png_data_url(game_dir: &Path, icon_name: &str) -> Option<String> {
    let mtb_path = find_mtb_path(game_dir, icon_name)?;
    let mtb_bytes = fs::read(&mtb_path).ok()?;
    let hash = parse_mtb_texture_hash(&mtb_bytes)?;

    let tbody_path = game_dir
        .join("assets")
        .join("textures")
        .join(format!("{hash:016x}.tbody"));
    let dds_bytes = fs::read(&tbody_path).ok()?;
    let (w, h, rgba) = decode_dds_to_rgba(&dds_bytes)?;
    let png = encode_rgba_png(w, h, &rgba);
    Some(format!("data:image/png;base64,{}", base64_encode(&png)))
}

fn find_mtb_path(game_dir: &Path, icon_name: &str) -> Option<PathBuf> {
    let ui_root = game_dir.join("assets").join("ui");
    let filename = format!("{icon_name}.mtb");
    for sub in UI_SUBDIRS {
        let p = ui_root.join(sub).join(&filename);
        if p.is_file() {
            return Some(p);
        }
    }
    None
}

/// Parse the 8-byte big-endian `.tbody` hash from a Disney Infinity `BNDL`/`TEXB` `.mtb` file.
pub fn parse_mtb_texture_hash(mtb: &[u8]) -> Option<u64> {
    if mtb.len() < 48 || &mtb[0..4] != b"BNDL" || &mtb[16..20] != b"TEXB" {
        return None;
    }
    let name_len = u32::from_le_bytes([mtb[32], mtb[33], mtb[34], mtb[35]]) as usize;
    let hash_off = (36 + name_len + 3) & !3;
    if hash_off + 8 > mtb.len() {
        return None;
    }
    let h = u64::from_be_bytes([
        mtb[hash_off],
        mtb[hash_off + 1],
        mtb[hash_off + 2],
        mtb[hash_off + 3],
        mtb[hash_off + 4],
        mtb[hash_off + 5],
        mtb[hash_off + 6],
        mtb[hash_off + 7],
    ]);
    Some(h)
}

// ============================================================================
// Pure-Rust DDS Decoder (DXT1, DXT3, DXT5, uncompressed RGBA8/BGRA8)
// ============================================================================

pub fn decode_dds_to_rgba(dds: &[u8]) -> Option<(u32, u32, Vec<u8>)> {
    if dds.len() < 128 || &dds[0..4] != b"DDS " {
        return None;
    }
    let height = u32::from_le_bytes([dds[12], dds[13], dds[14], dds[15]]);
    let width = u32::from_le_bytes([dds[16], dds[17], dds[18], dds[19]]);
    if width == 0 || height == 0 || width > 2048 || height > 2048 {
        return None;
    }

    let pf_flags = u32::from_le_bytes([dds[80], dds[81], dds[82], dds[83]]);
    let fourcc = &dds[84..88];
    let data = &dds[128..];

    let mut rgba = vec![0u8; (width * height * 4) as usize];

    if (pf_flags & 0x04) != 0 {
        // DDPF_FOURCC
        match fourcc {
            b"DXT1" => decode_bc1(width, height, data, &mut rgba)?,
            b"DXT3" => decode_bc2(width, height, data, &mut rgba)?,
            b"DXT5" => decode_bc3(width, height, data, &mut rgba)?,
            _ => return None,
        }
    } else if (pf_flags & 0x40) != 0 {
        // DDPF_RGB (uncompressed 32-bit BGRA/RGBA)
        let bpp = u32::from_le_bytes([dds[88], dds[89], dds[90], dds[91]]);
        let r_mask = u32::from_le_bytes([dds[92], dds[93], dds[94], dds[95]]);
        if bpp != 32 || data.len() < rgba.len() {
            return None;
        }
        let is_bgra = r_mask == 0x00FF_0000;
        for i in 0..(width * height) as usize {
            let p = i * 4;
            if is_bgra {
                rgba[p] = data[p + 2];
                rgba[p + 1] = data[p + 1];
                rgba[p + 2] = data[p];
                rgba[p + 3] = data[p + 3];
            } else {
                rgba[p..p + 4].copy_from_slice(&data[p..p + 4]);
            }
        }
    } else {
        return None;
    }

    Some((width, height, rgba))
}

#[inline]
fn rgb565_to_rgb888(c: u16) -> [u8; 3] {
    let r = (((c >> 11) & 0x1F) * 255 / 31) as u8;
    let g = (((c >> 5) & 0x3F) * 255 / 63) as u8;
    let b = ((c & 0x1F) * 255 / 31) as u8;
    [r, g, b]
}

fn decode_color_block(block: &[u8], four_color_always: bool) -> [[u8; 4]; 4] {
    let c0 = u16::from_le_bytes([block[0], block[1]]);
    let c1 = u16::from_le_bytes([block[2], block[3]]);
    let p0 = rgb565_to_rgb888(c0);
    let p1 = rgb565_to_rgb888(c1);

    let mut pal = [[0u8; 4]; 4];
    pal[0] = [p0[0], p0[1], p0[2], 255];
    pal[1] = [p1[0], p1[1], p1[2], 255];

    if four_color_always || c0 > c1 {
        pal[2] = [
            ((2 * p0[0] as u16 + p1[0] as u16) / 3) as u8,
            ((2 * p0[1] as u16 + p1[1] as u16) / 3) as u8,
            ((2 * p0[2] as u16 + p1[2] as u16) / 3) as u8,
            255,
        ];
        pal[3] = [
            ((p0[0] as u16 + 2 * p1[0] as u16) / 3) as u8,
            ((p0[1] as u16 + 2 * p1[1] as u16) / 3) as u8,
            ((p0[2] as u16 + 2 * p1[2] as u16) / 3) as u8,
            255,
        ];
    } else {
        pal[2] = [
            ((p0[0] as u16 + p1[0] as u16) / 2) as u8,
            ((p0[1] as u16 + p1[1] as u16) / 2) as u8,
            ((p0[2] as u16 + p1[2] as u16) / 2) as u8,
            255,
        ];
        pal[3] = [0, 0, 0, 0];
    }
    pal
}

fn decode_bc1(w: u32, h: u32, data: &[u8], out: &mut [u8]) -> Option<()> {
    let bx = (w + 3) / 4;
    let by = (h + 3) / 4;
    if data.len() < (bx * by * 8) as usize {
        return None;
    }
    for ty in 0..by {
        for tx in 0..bx {
            let blk = &data[((ty * bx + tx) * 8) as usize..];
            let pal = decode_color_block(blk, false);
            let bits = u32::from_le_bytes([blk[4], blk[5], blk[6], blk[7]]);
            for py in 0..4 {
                let y = ty * 4 + py;
                if y >= h {
                    continue;
                }
                for px in 0..4 {
                    let x = tx * 4 + px;
                    if x >= w {
                        continue;
                    }
                    let code = ((bits >> (2 * (py * 4 + px))) & 3) as usize;
                    let dst = ((y * w + x) * 4) as usize;
                    out[dst..dst + 4].copy_from_slice(&pal[code]);
                }
            }
        }
    }
    Some(())
}

fn decode_bc2(w: u32, h: u32, data: &[u8], out: &mut [u8]) -> Option<()> {
    let bx = (w + 3) / 4;
    let by = (h + 3) / 4;
    if data.len() < (bx * by * 16) as usize {
        return None;
    }
    for ty in 0..by {
        for tx in 0..bx {
            let blk = &data[((ty * bx + tx) * 16) as usize..];
            let pal = decode_color_block(&blk[8..], true);
            let bits = u32::from_le_bytes([blk[12], blk[13], blk[14], blk[15]]);
            for py in 0..4 {
                let y = ty * 4 + py;
                if y >= h {
                    continue;
                }
                let a_row = u16::from_le_bytes([blk[(py * 2) as usize], blk[(py * 2 + 1) as usize]]);
                for px in 0..4 {
                    let x = tx * 4 + px;
                    if x >= w {
                        continue;
                    }
                    let code = ((bits >> (2 * (py * 4 + px))) & 3) as usize;
                    let a4 = ((a_row >> (px * 4)) & 0xF) as u8;
                    let dst = ((y * w + x) * 4) as usize;
                    out[dst] = pal[code][0];
                    out[dst + 1] = pal[code][1];
                    out[dst + 2] = pal[code][2];
                    out[dst + 3] = (a4 << 4) | a4;
                }
            }
        }
    }
    Some(())
}

fn decode_bc3(w: u32, h: u32, data: &[u8], out: &mut [u8]) -> Option<()> {
    let bx = (w + 3) / 4;
    let by = (h + 3) / 4;
    if data.len() < (bx * by * 16) as usize {
        return None;
    }
    for ty in 0..by {
        for tx in 0..bx {
            let blk = &data[((ty * bx + tx) * 16) as usize..];
            let a0 = blk[0] as u16;
            let a1 = blk[1] as u16;
            let mut apal = [0u8; 8];
            apal[0] = a0 as u8;
            apal[1] = a1 as u8;
            if a0 > a1 {
                for i in 1..=6 {
                    apal[i + 1] = (((7 - i as u16) * a0 + (i as u16) * a1) / 7) as u8;
                }
            } else {
                for i in 1..=4 {
                    apal[i + 1] = (((5 - i as u16) * a0 + (i as u16) * a1) / 5) as u8;
                }
                apal[6] = 0;
                apal[7] = 255;
            }
            let abits: u64 = (blk[2] as u64)
                | ((blk[3] as u64) << 8)
                | ((blk[4] as u64) << 16)
                | ((blk[5] as u64) << 24)
                | ((blk[6] as u64) << 32)
                | ((blk[7] as u64) << 40);

            let pal = decode_color_block(&blk[8..], true);
            let bits = u32::from_le_bytes([blk[12], blk[13], blk[14], blk[15]]);
            for py in 0..4 {
                let y = ty * 4 + py;
                if y >= h {
                    continue;
                }
                for px in 0..4 {
                    let x = tx * 4 + px;
                    if x >= w {
                        continue;
                    }
                    let idx = py * 4 + px;
                    let c_code = ((bits >> (2 * idx)) & 3) as usize;
                    let a_code = ((abits >> (3 * idx)) & 7) as usize;
                    let dst = ((y * w + x) * 4) as usize;
                    out[dst] = pal[c_code][0];
                    out[dst + 1] = pal[c_code][1];
                    out[dst + 2] = pal[c_code][2];
                    out[dst + 3] = apal[a_code];
                }
            }
        }
    }
    Some(())
}

// ============================================================================
// Pure-Rust RGBA8 -> PNG Encoder (uncompressed zlib stored blocks) + Base64
// ============================================================================

fn crc32(data: &[u8]) -> u32 {
    let mut crc = 0xFFFF_FFFFu32;
    for &b in data {
        crc ^= b as u32;
        for _ in 0..8 {
            if (crc & 1) != 0 {
                crc = (crc >> 1) ^ 0xEDB8_8320;
            } else {
                crc >>= 1;
            }
        }
    }
    !crc
}

fn adler32(data: &[u8]) -> u32 {
    let mut a = 1u32;
    let mut b = 0u32;
    for &byte in data {
        a = (a + byte as u32) % 65521;
        b = (b + a) % 65521;
    }
    (b << 16) | a
}

fn push_png_chunk(out: &mut Vec<u8>, kind: &[u8; 4], payload: &[u8]) {
    out.extend_from_slice(&(payload.len() as u32).to_be_bytes());
    let start = out.len();
    out.extend_from_slice(kind);
    out.extend_from_slice(payload);
    let c = crc32(&out[start..]);
    out.extend_from_slice(&c.to_be_bytes());
}

pub fn encode_rgba_png(width: u32, height: u32, rgba: &[u8]) -> Vec<u8> {
    let row_bytes = (width as usize) * 4;
    let mut raw = Vec::with_capacity((row_bytes + 1) * (height as usize));
    for y in 0..height as usize {
        raw.push(0u8); // PNG filter type 0 (None)
        let s = y * row_bytes;
        raw.extend_from_slice(&rgba[s..s + row_bytes]);
    }

    // Wrap raw scanlines in valid zlib stored-DEFLATE stream
    let mut zlib = Vec::with_capacity(raw.len() + 64);
    zlib.push(0x78);
    zlib.push(0x01);
    let mut pos = 0usize;
    while pos < raw.len() {
        let len = (raw.len() - pos).min(65535);
        let is_last = pos + len >= raw.len();
        zlib.push(if is_last { 0x01 } else { 0x00 });
        let l16 = len as u16;
        zlib.extend_from_slice(&l16.to_le_bytes());
        zlib.extend_from_slice(&(!l16).to_le_bytes());
        zlib.extend_from_slice(&raw[pos..pos + len]);
        pos += len;
    }
    zlib.extend_from_slice(&adler32(&raw).to_be_bytes());

    let mut png = Vec::with_capacity(zlib.len() + 64);
    png.extend_from_slice(&[137, 80, 78, 71, 13, 10, 26, 10]);

    let mut ihdr = [0u8; 13];
    ihdr[0..4].copy_from_slice(&width.to_be_bytes());
    ihdr[4..8].copy_from_slice(&height.to_be_bytes());
    ihdr[8] = 8; // 8-bit depth
    ihdr[9] = 6; // RGBA
    push_png_chunk(&mut png, b"IHDR", &ihdr);
    push_png_chunk(&mut png, b"IDAT", &zlib);
    push_png_chunk(&mut png, b"IEND", &[]);
    png
}

fn base64_encode(input: &[u8]) -> String {
    const TABLE: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let mut out = String::with_capacity(((input.len() + 2) / 3) * 4);
    for chunk in input.chunks(3) {
        let b0 = chunk[0] as u32;
        let b1 = if chunk.len() > 1 { chunk[1] as u32 } else { 0 };
        let b2 = if chunk.len() > 2 { chunk[2] as u32 } else { 0 };
        let n = (b0 << 16) | (b1 << 8) | b2;
        out.push(TABLE[((n >> 18) & 63) as usize] as char);
        out.push(TABLE[((n >> 12) & 63) as usize] as char);
        out.push(if chunk.len() > 1 {
            TABLE[((n >> 6) & 63) as usize] as char
        } else {
            '='
        });
        out.push(if chunk.len() > 2 {
            TABLE[(n & 63) as usize] as char
        } else {
            '='
        });
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_decode_real_local_anakin_mtb_if_present() {
        let game_root = Path::new(env!("CARGO_MANIFEST_DIR")).join("..").join("..");
        if game_root
            .join("assets")
            .join("ui")
            .join("icons")
            .join("hud_playericons_anakin.mtb")
            .is_file()
        {
            let url = load_icon_as_png_data_url(&game_root, "HUD_PlayerIcons_Anakin")
                .expect("should decode HUD_PlayerIcons_Anakin.mtb -> .tbody -> PNG");
            assert!(url.starts_with("data:image/png;base64,iVBORw0KGgo"));
        }
    }
}
