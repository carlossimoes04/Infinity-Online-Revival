//! Read-only NFC decryption for Disney Infinity tags (SHA-1 key derivation + AES-128-ECB).
//!
//! Only Sector 0, Block 1 is decrypted to extract the numeric toy Model ID.
//! Progression sectors (Sectors 1..4) are never read or written.

/// 16-byte Disney Infinity Block 1 AES-128 SHA-1 KDF prefix.
pub const DI_KDF_PREFIX: [u8; 16] = [
    0xAF, 0x62, 0xD2, 0xEC, 0x04, 0x91, 0x96, 0x8C,
    0xC5, 0x2A, 0x1A, 0x71, 0x65, 0xF8, 0x65, 0xFE,
];

/// 15-byte Disney Infinity SHA-1 KDF middle string: ASCII "(c) Disney 2013".
pub const DI_KDF_COPYRIGHT: [u8; 15] = *b"(c) Disney 2013";

/// Derive the 16-byte AES-128-ECB key for Block 1 from a 7-byte NFC UID.
///
/// Algorithm (verified on real PS4 Disney Infinity Base hardware):
/// 1. Assemble 38-byte buffer: `DI_KDF_PREFIX (16) || "(c) Disney 2013" (15) || uid (7)`.
/// 2. Compute `digest = SHA-1(buffer)` (20 bytes).
/// 3. Take first 16 bytes of `digest` and byte-swap each 4-byte 32-bit word.
pub fn derive_block1_aes_key(uid: &[u8; 7]) -> [u8; 16] {
    let mut seed = [0u8; 38];
    seed[0..16].copy_from_slice(&DI_KDF_PREFIX);
    seed[16..31].copy_from_slice(&DI_KDF_COPYRIGHT);
    seed[31..38].copy_from_slice(uid);

    let digest = sha1(&seed);
    let mut key = [0u8; 16];
    for w in 0..4 {
        let base = w * 4;
        key[base] = digest[base + 3];
        key[base + 1] = digest[base + 2];
        key[base + 2] = digest[base + 1];
        key[base + 3] = digest[base];
    }
    key
}

/// Decrypt a 16-byte encrypted Block 1 payload using the tag's 7-byte UID.
pub fn decrypt_block1(uid: &[u8; 7], encrypted_block1: &[u8; 16]) -> [u8; 16] {
    let key = derive_block1_aes_key(uid);
    aes128_ecb_decrypt(&key, encrypted_block1)
}

/// Encrypt a 16-byte Block 1 payload (used ONLY by MockTransport and unit tests).
pub fn encrypt_block1_for_mock(uid: &[u8; 7], plaintext_block1: &[u8; 16]) -> [u8; 16] {
    let key = derive_block1_aes_key(uid);
    aes128_ecb_encrypt(&key, plaintext_block1)
}

/// Extract the numeric toy Model ID from decrypted Block 1 plaintext.
///
/// Bytes `1..4` (24-bit big-endian, equivalent to `u32::from_be_bytes([0, b[1], b[2], b[3]])`)
/// store the numeric Disney Infinity Model ID (e.g., 1000201 for Anakin Skywalker).
pub fn extract_model_id(decrypted_block1: &[u8; 16]) -> u32 {
    ((decrypted_block1[1] as u32) << 16)
        | ((decrypted_block1[2] as u32) << 8)
        | (decrypted_block1[3] as u32)
}

/// Build a synthetic plaintext Block 1 for a given Model ID (used ONLY by MockTransport / tests).
pub fn make_mock_block1_plaintext(model_id: u32) -> [u8; 16] {
    let mut blk = [0u8; 16];
    blk[0] = 0x00;
    blk[1] = ((model_id >> 16) & 0xFF) as u8;
    blk[2] = ((model_id >> 8) & 0xFF) as u8;
    blk[3] = (model_id & 0xFF) as u8;
    blk
}

// ============================================================================
// Pure-Rust SHA-1 (FIPS 180-4)
// ============================================================================

pub fn sha1(data: &[u8]) -> [u8; 20] {
    let mut h: [u32; 5] = [
        0x6745_2301,
        0xEFCD_AB89,
        0x98BA_DCFE,
        0x1032_5476,
        0xC3D2_E1F0,
    ];

    let bit_len = (data.len() as u64) * 8;
    let mut msg = data.to_vec();
    msg.push(0x80);
    while (msg.len() % 64) != 56 {
        msg.push(0x00);
    }
    msg.extend_from_slice(&bit_len.to_be_bytes());

    for chunk in msg.chunks_exact(64) {
        let mut w = [0u32; 80];
        for i in 0..16 {
            w[i] = u32::from_be_bytes([
                chunk[i * 4],
                chunk[i * 4 + 1],
                chunk[i * 4 + 2],
                chunk[i * 4 + 3],
            ]);
        }
        for i in 16..80 {
            w[i] = (w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16]).rotate_left(1);
        }

        let (mut a, mut b, mut c, mut d, mut e) = (h[0], h[1], h[2], h[3], h[4]);
        for i in 0..80 {
            let (f, k) = match i {
                0..=19 => ((b & c) | ((!b) & d), 0x5A82_7999u32),
                20..=39 => (b ^ c ^ d, 0x6ED9_EBA1u32),
                40..=59 => ((b & c) | (b & d) | (c & d), 0x8F1B_BCDC_u32),
                _ => (b ^ c ^ d, 0xCA62_C1D6u32),
            };
            let temp = a
                .rotate_left(5)
                .wrapping_add(f)
                .wrapping_add(e)
                .wrapping_add(k)
                .wrapping_add(w[i]);
            e = d;
            d = c;
            c = b.rotate_left(30);
            b = a;
            a = temp;
        }

        h[0] = h[0].wrapping_add(a);
        h[1] = h[1].wrapping_add(b);
        h[2] = h[2].wrapping_add(c);
        h[3] = h[3].wrapping_add(d);
        h[4] = h[4].wrapping_add(e);
    }

    let mut out = [0u8; 20];
    for (i, word) in h.iter().enumerate() {
        out[i * 4..i * 4 + 4].copy_from_slice(&word.to_be_bytes());
    }
    out
}

// ============================================================================
// Pure-Rust AES-128-ECB (FIPS 197)
// ============================================================================

const SBOX: [u8; 256] = [
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
];

const INV_SBOX: [u8; 256] = [
    0x52, 0x09, 0x6a, 0xd5, 0x30, 0x36, 0xa5, 0x38, 0xbf, 0x40, 0xa3, 0x9e, 0x81, 0xf3, 0xd7, 0xfb,
    0x7c, 0xe3, 0x39, 0x82, 0x9b, 0x2f, 0xff, 0x87, 0x34, 0x8e, 0x43, 0x44, 0xc4, 0xde, 0xe9, 0xcb,
    0x54, 0x7b, 0x94, 0x32, 0xa6, 0xc2, 0x23, 0x3d, 0xee, 0x4c, 0x95, 0x0b, 0x42, 0xfa, 0xc3, 0x4e,
    0x08, 0x2e, 0xa1, 0x66, 0x28, 0xd9, 0x24, 0xb2, 0x76, 0x5b, 0xa2, 0x49, 0x6d, 0x8b, 0xd1, 0x25,
    0x72, 0xf8, 0xf6, 0x64, 0x86, 0x68, 0x98, 0x16, 0xd4, 0xa4, 0x5c, 0xcc, 0x5d, 0x65, 0xb6, 0x92,
    0x6c, 0x70, 0x48, 0x50, 0xfd, 0xed, 0xb9, 0xda, 0x5e, 0x15, 0x46, 0x57, 0xa7, 0x8d, 0x9d, 0x84,
    0x90, 0xd8, 0xab, 0x00, 0x8c, 0xbc, 0xd3, 0x0a, 0xf7, 0xe4, 0x58, 0x05, 0xb8, 0xb3, 0x45, 0x06,
    0xd0, 0x2c, 0x1e, 0x8f, 0xca, 0x3f, 0x0f, 0x02, 0xc1, 0xaf, 0xbd, 0x03, 0x01, 0x13, 0x8a, 0x6b,
    0x3a, 0x91, 0x11, 0x41, 0x4f, 0x67, 0xdc, 0xea, 0x97, 0xf2, 0xcf, 0xce, 0xf0, 0xb4, 0xe6, 0x73,
    0x96, 0xac, 0x74, 0x22, 0xe7, 0xad, 0x35, 0x85, 0xe2, 0xf9, 0x37, 0xe8, 0x1c, 0x75, 0xdf, 0x6e,
    0x47, 0xf1, 0x1a, 0x71, 0x1d, 0x29, 0xc5, 0x89, 0x6f, 0xb7, 0x62, 0x0e, 0xaa, 0x18, 0xbe, 0x1b,
    0xfc, 0x56, 0x3e, 0x4b, 0xc6, 0xd2, 0x79, 0x20, 0x9a, 0xdb, 0xc0, 0xfe, 0x78, 0xcd, 0x5a, 0xf4,
    0x1f, 0xdd, 0xa8, 0x33, 0x88, 0x07, 0xc7, 0x31, 0xb1, 0x12, 0x10, 0x59, 0x27, 0x80, 0xec, 0x5f,
    0x60, 0x51, 0x7f, 0xa9, 0x19, 0xb5, 0x4a, 0x0d, 0x2d, 0xe5, 0x7a, 0x9f, 0x93, 0xc9, 0x9c, 0xef,
    0xa0, 0xe0, 0x3b, 0x4d, 0xae, 0x2a, 0xf5, 0xb0, 0xc8, 0xeb, 0xbb, 0x3c, 0x83, 0x53, 0x99, 0x61,
    0x17, 0x2b, 0x04, 0x7e, 0xba, 0x77, 0xd6, 0x26, 0xe1, 0x69, 0x14, 0x63, 0x55, 0x21, 0x0c, 0x7d,
];

const RCON: [u8; 10] = [0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36];

fn key_expansion(key: &[u8; 16]) -> [[u8; 16]; 11] {
    let mut rk = [[0u8; 16]; 11];
    rk[0] = *key;
    for r in 1..=10 {
        let prev = rk[r - 1];
        let mut t = [prev[13], prev[14], prev[15], prev[12]];
        for b in &mut t {
            *b = SBOX[*b as usize];
        }
        t[0] ^= RCON[r - 1];
        let mut cur = [0u8; 16];
        for i in 0..4 {
            cur[i] = prev[i] ^ t[i];
        }
        for i in 4..16 {
            cur[i] = prev[i] ^ cur[i - 4];
        }
        rk[r] = cur;
    }
    rk
}

#[inline]
fn xtime(x: u8) -> u8 {
    (x << 1) ^ (((x >> 7) & 1) * 0x1b)
}

#[inline]
fn gmul(mut a: u8, mut b: u8) -> u8 {
    let mut p = 0u8;
    for _ in 0..8 {
        if (b & 1) != 0 {
            p ^= a;
        }
        a = xtime(a);
        b >>= 1;
    }
    p
}

fn add_round_key(state: &mut [u8; 16], rk: &[u8; 16]) {
    for i in 0..16 {
        state[i] ^= rk[i];
    }
}

pub fn aes128_ecb_encrypt(key: &[u8; 16], block: &[u8; 16]) -> [u8; 16] {
    let rk = key_expansion(key);
    let mut s = *block;
    add_round_key(&mut s, &rk[0]);

    for round in 1..=10 {
        for b in &mut s {
            *b = SBOX[*b as usize];
        }
        // ShiftRows (column-major)
        let t = s;
        s[1] = t[5];  s[5] = t[9];  s[9] = t[13]; s[13] = t[1];
        s[2] = t[10]; s[6] = t[14]; s[10] = t[2]; s[14] = t[6];
        s[3] = t[15]; s[7] = t[3];  s[11] = t[7]; s[15] = t[11];

        if round < 10 {
            for c in 0..4 {
                let i = c * 4;
                let (a0, a1, a2, a3) = (s[i], s[i + 1], s[i + 2], s[i + 3]);
                s[i] = gmul(a0, 2) ^ gmul(a1, 3) ^ a2 ^ a3;
                s[i + 1] = a0 ^ gmul(a1, 2) ^ gmul(a2, 3) ^ a3;
                s[i + 2] = a0 ^ a1 ^ gmul(a2, 2) ^ gmul(a3, 3);
                s[i + 3] = gmul(a0, 3) ^ a1 ^ a2 ^ gmul(a3, 2);
            }
        }
        add_round_key(&mut s, &rk[round]);
    }
    s
}

pub fn aes128_ecb_decrypt(key: &[u8; 16], block: &[u8; 16]) -> [u8; 16] {
    let rk = key_expansion(key);
    let mut s = *block;
    add_round_key(&mut s, &rk[10]);

    for round in (0..10).rev() {
        // InvShiftRows
        let t = s;
        s[1] = t[13]; s[5] = t[1];  s[9] = t[5];  s[13] = t[9];
        s[2] = t[10]; s[6] = t[14]; s[10] = t[2]; s[14] = t[6];
        s[3] = t[7];  s[7] = t[11]; s[11] = t[15]; s[15] = t[3];

        for b in &mut s {
            *b = INV_SBOX[*b as usize];
        }
        add_round_key(&mut s, &rk[round]);

        if round > 0 {
            for c in 0..4 {
                let i = c * 4;
                let (a0, a1, a2, a3) = (s[i], s[i + 1], s[i + 2], s[i + 3]);
                s[i] = gmul(a0, 14) ^ gmul(a1, 11) ^ gmul(a2, 13) ^ gmul(a3, 9);
                s[i + 1] = gmul(a0, 9) ^ gmul(a1, 14) ^ gmul(a2, 11) ^ gmul(a3, 13);
                s[i + 2] = gmul(a0, 13) ^ gmul(a1, 9) ^ gmul(a2, 14) ^ gmul(a3, 11);
                s[i + 3] = gmul(a0, 11) ^ gmul(a1, 13) ^ gmul(a2, 9) ^ gmul(a3, 14);
            }
        }
    }
    s
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_sha1_fips() {
        // SHA-1("abc") = a9993e36 4706816a ba3e2571 7850c26c 9cd0d89d
        let d = sha1(b"abc");
        assert_eq!(
            d,
            [
                0xa9, 0x99, 0x3e, 0x36, 0x47, 0x06, 0x81, 0x6a, 0xba, 0x3e,
                0x25, 0x71, 0x78, 0x50, 0xc2, 0x6c, 0x9c, 0xd0, 0xd8, 0x9d,
            ]
        );
    }

    #[test]
    fn test_aes128_fips197_appendix_b() {
        let key = [
            0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6,
            0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c,
        ];
        let pt = [
            0x32, 0x43, 0xf6, 0xa8, 0x88, 0x5a, 0x30, 0x8d,
            0x31, 0x31, 0x98, 0xa2, 0xe0, 0x37, 0x07, 0x34,
        ];
        let ct = [
            0x39, 0x25, 0x84, 0x1d, 0x02, 0xdc, 0x09, 0xfb,
            0xdc, 0x11, 0x85, 0x97, 0x19, 0x6a, 0x0b, 0x32,
        ];
        assert_eq!(aes128_ecb_encrypt(&key, &pt), ct);
        assert_eq!(aes128_ecb_decrypt(&key, &ct), pt);
    }

    #[test]
    fn test_block1_model_id_roundtrip() {
        let uid = [0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66];
        let expected_model_id = 1_000_200u32; // Anakin Skywalker
        let pt = make_mock_block1_plaintext(expected_model_id);
        let ct = encrypt_block1_for_mock(&uid, &pt);
        let dec = decrypt_block1(&uid, &ct);
        assert_eq!(extract_model_id(&dec), expected_model_id);
    }

    #[test]
    fn test_real_ps4_hardware_captures() {
        // Real captures from PS4 Universal USB HID Base (0x0E6F:0x0129):
        // 1) Ahsoka Tano (1000203)
        let dec0 = decrypt_block1(
            &[0x04, 0xB5, 0x31, 0x93, 0xBA, 0x1B, 0x80],
            &[
                0x65, 0x1F, 0xC4, 0x03, 0xB1, 0x26, 0x57, 0x3C,
                0xC2, 0xC2, 0xA7, 0x6A, 0x20, 0x23, 0xFC, 0xE3,
            ],
        );
        assert_eq!(extract_model_id(&dec0), 1_000_203);

        // 2) Anakin Skywalker (1000200)
        let dec1 = decrypt_block1(
            &[0x04, 0x7F, 0x77, 0x7A, 0x8C, 0x3A, 0x80],
            &[
                0xA0, 0xC4, 0xED, 0x67, 0x37, 0x1A, 0xEF, 0x6A,
                0xDC, 0xAD, 0xAD, 0xEA, 0x9D, 0xD2, 0x0E, 0x35,
            ],
        );
        assert_eq!(extract_model_id(&dec1), 1_000_200);

        // 3) Twilight of the Republic Play Set (2000202)
        let dec2 = decrypt_block1(
            &[0x04, 0x07, 0xF2, 0x7A, 0x8C, 0x3A, 0x81],
            &[
                0x72, 0xCA, 0x5F, 0xC6, 0x9E, 0xAE, 0xCE, 0x4C,
                0x6E, 0x6A, 0x44, 0x23, 0x30, 0x47, 0x59, 0x04,
            ],
        );
        assert_eq!(extract_model_id(&dec2), 2_000_202);
    }
}
