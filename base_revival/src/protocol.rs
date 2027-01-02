//! Shared 32-byte Disney Infinity Base command/response protocol.
//!
//! Strictly read-only: Write Block (0xA3) is intentionally omitted.

use std::fmt;

pub const PACKET_SIZE: usize = 32;

pub const DIR_HOST_TO_BASE: u8 = 0xFF;
pub const DIR_BASE_RESPONSE: u8 = 0xAA;
pub const DIR_BASE_EVENT: u8 = 0xAB;

pub const CMD_ACTIVATE: u8 = 0x80;
pub const CMD_SEED: u8 = 0x81;
pub const CMD_NEXT: u8 = 0x83;
pub const CMD_SET_COLOR: u8 = 0x90;
pub const CMD_FADE_COLOR: u8 = 0x92;
pub const CMD_FLASH_COLOR: u8 = 0x93;
pub const CMD_GET_PRESENCE: u8 = 0xA1;
pub const CMD_READ_BLOCK: u8 = 0xA2;
// NOTE: CMD_WRITE_BLOCK (0xA3) is intentionally NOT defined (strict read-only policy).
pub const CMD_GET_UID: u8 = 0xB4;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
#[repr(u8)]
pub enum Pad {
    All = 0x00,
    Hex = 0x01,
    Player1 = 0x02,
    Player2 = 0x03,
}

impl Pad {
    pub fn from_u8(v: u8) -> Option<Self> {
        match v {
            0x00 => Some(Pad::All),
            0x01 => Some(Pad::Hex),
            0x02 => Some(Pad::Player1),
            0x03 => Some(Pad::Player2),
            _ => None,
        }
    }
}

impl fmt::Display for Pad {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Pad::All => write!(f, "All Pads (0)"),
            Pad::Hex => write!(f, "Hex Pad (1)"),
            Pad::Player1 => write!(f, "Player 1 Pad (2)"),
            Pad::Player2 => write!(f, "Player 2 Pad (3)"),
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum TagAction {
    Placed,
    Removed,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct RawTagEvent {
    pub pad: Pad,
    pub tag_type: u8,
    pub tag_index: u8,
    pub action: TagAction,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PresenceEntry {
    pub pad: Pad,
    pub tag_type: u8,
    pub tag_index: u8,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum BaseMessage {
    Response { seq: u8, payload: Vec<u8> },
    Event(RawTagEvent),
}

/// Build a 32-byte host-to-base command frame with automatic length and checksum.
///
/// Format: `[0xFF, len, cmd, seq, args..., checksum, 0x00...]`
pub fn build_command(cmd: u8, seq: u8, args: &[u8]) -> [u8; PACKET_SIZE] {
    let payload_len = 2 + args.len(); // cmd + seq + args
    assert!(
        payload_len + 3 <= PACKET_SIZE,
        "Infinity Base command exceeds 32-byte packet size"
    );

    let mut pkt = [0u8; PACKET_SIZE];
    pkt[0] = DIR_HOST_TO_BASE;
    pkt[1] = payload_len as u8;
    pkt[2] = cmd;
    pkt[3] = seq;
    pkt[4..4 + args.len()].copy_from_slice(args);

    let chk_idx = 2 + payload_len;
    pkt[chk_idx] = compute_checksum(&pkt[..chk_idx]);
    pkt
}

pub fn compute_checksum(bytes: &[u8]) -> u8 {
    bytes.iter().fold(0u8, |acc, &b| acc.wrapping_add(b))
}

pub fn cmd_activate(seq: u8) -> [u8; PACKET_SIZE] {
    build_command(CMD_ACTIVATE, seq, b"(c) Disney 2013")
}

pub fn cmd_set_color(seq: u8, pad: Pad, r: u8, g: u8, b: u8) -> [u8; PACKET_SIZE] {
    build_command(CMD_SET_COLOR, seq, &[pad as u8, r, g, b])
}

pub fn cmd_fade_color(
    seq: u8,
    pad: Pad,
    ticks: u8,
    count: u8,
    r: u8,
    g: u8,
    b: u8,
) -> [u8; PACKET_SIZE] {
    build_command(CMD_FADE_COLOR, seq, &[pad as u8, ticks, count, r, g, b])
}

pub fn cmd_flash_color(
    seq: u8,
    pad: Pad,
    on_ticks: u8,
    off_ticks: u8,
    count: u8,
    r: u8,
    g: u8,
    b: u8,
) -> [u8; PACKET_SIZE] {
    build_command(
        CMD_FLASH_COLOR,
        seq,
        &[pad as u8, on_ticks, off_ticks, count, r, g, b],
    )
}

pub fn cmd_get_presence(seq: u8) -> [u8; PACKET_SIZE] {
    build_command(CMD_GET_PRESENCE, seq, &[])
}

pub fn cmd_get_uid(seq: u8, tag_index: u8) -> [u8; PACKET_SIZE] {
    build_command(CMD_GET_UID, seq, &[tag_index])
}

/// Read a single 16-byte NFC block. For Base Revival, only Sector 0, Block 1 is queried.
pub fn cmd_read_block(seq: u8, tag_index: u8, sector: u8, block: u8) -> [u8; PACKET_SIZE] {
    build_command(CMD_READ_BLOCK, seq, &[tag_index, sector, block])
}

/// Parse an incoming 32-byte packet from the base.
pub fn parse_packet(pkt: &[u8; PACKET_SIZE]) -> Result<BaseMessage, String> {
    let dir = pkt[0];
    let len = pkt[1] as usize;
    if len == 0 || 2 + len >= PACKET_SIZE {
        return Err(format!("Invalid packet length {len} (dir=0x{dir:02X})"));
    }

    let chk_idx = 2 + len;
    let expected = compute_checksum(&pkt[..chk_idx]);
    let actual = pkt[chk_idx];
    if expected != actual {
        return Err(format!(
            "Checksum mismatch: expected 0x{expected:02X}, got 0x{actual:02X}"
        ));
    }

    match dir {
        DIR_BASE_RESPONSE => {
            let seq = pkt[2];
            let payload = pkt[3..chk_idx].to_vec();
            Ok(BaseMessage::Response { seq, payload })
        }
        DIR_BASE_EVENT => {
            if len < 4 {
                return Err(format!("Event packet too short (len={len})"));
            }
            let pad = Pad::from_u8(pkt[2])
                .ok_or_else(|| format!("Unknown pad index 0x{:02X}", pkt[2]))?;
            let tag_type = pkt[3];
            let tag_index = pkt[4];
            let action = match pkt[5] {
                0x00 => TagAction::Placed,
                0x01 => TagAction::Removed,
                other => return Err(format!("Unknown tag action 0x{other:02X}")),
            };
            Ok(BaseMessage::Event(RawTagEvent {
                pad,
                tag_type,
                tag_index,
                action,
            }))
        }
        _ => Err(format!("Unexpected packet direction byte 0x{dir:02X}")),
    }
}

/// Parse the payload returned by `0xA1` (Get Presence).
///
/// Each present tag is encoded as 2 bytes:
/// - Byte 0: high nibble = pad index (`1..=3`), low nibble = tag index
/// - Byte 1: tag type (`0x09` for Disney Infinity MIFARE Mini)
pub fn parse_presence_payload(payload: &[u8]) -> Vec<PresenceEntry> {
    let mut entries = Vec::new();
    for pair in payload.chunks_exact(2) {
        let pad_val = (pair[0] >> 4) & 0x0F;
        let tag_index = pair[0] & 0x0F;
        let tag_type = pair[1];
        if pad_val == 0 && tag_type == 0 {
            continue;
        }
        if let Some(pad) = Pad::from_u8(pad_val) {
            entries.push(PresenceEntry {
                pad,
                tag_type,
                tag_index,
            });
        }
    }
    entries
}

/// Parse the payload returned by `0xB4` (Get Tag UID).
///
/// Response payload format: `[status (0x00=OK), uid[0..7]]`.
pub fn parse_uid_payload(payload: &[u8]) -> Result<[u8; 7], String> {
    if payload.is_empty() {
        return Err("Empty UID response".to_string());
    }
    if payload[0] != 0x00 {
        return Err(format!("Get UID failed with status 0x{:02X}", payload[0]));
    }
    if payload.len() < 8 {
        return Err(format!("UID response too short ({} bytes)", payload.len()));
    }
    let mut uid = [0u8; 7];
    uid.copy_from_slice(&payload[1..8]);
    Ok(uid)
}

/// Parse the payload returned by `0xA2` (Read Block).
///
/// Response payload format: `[status (0x00=OK), block_data[0..16]]`.
pub fn parse_read_block_payload(payload: &[u8]) -> Result<[u8; 16], String> {
    if payload.is_empty() {
        return Err("Empty Read Block response".to_string());
    }
    if payload[0] != 0x00 {
        return Err(format!("Read Block failed with status 0x{:02X}", payload[0]));
    }
    if payload.len() < 17 {
        return Err(format!(
            "Read Block response too short ({} bytes)",
            payload.len()
        ));
    }
    let mut block = [0u8; 16];
    block.copy_from_slice(&payload[1..17]);
    Ok(block)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_activate_packet() {
        let pkt = cmd_activate(0x01);
        assert_eq!(pkt[0], 0xFF);
        assert_eq!(pkt[1], 17); // 2 + 15
        assert_eq!(pkt[2], 0x80);
        assert_eq!(pkt[3], 0x01);
        assert_eq!(&pkt[4..19], b"(c) Disney 2013");
        assert_eq!(pkt[19], compute_checksum(&pkt[..19]));
    }

    #[test]
    fn test_parse_event_packet() {
        let mut pkt = [0u8; PACKET_SIZE];
        pkt[0] = DIR_BASE_EVENT;
        pkt[1] = 0x04;
        pkt[2] = Pad::Player1 as u8;
        pkt[3] = 0x09;
        pkt[4] = 0x00;
        pkt[5] = 0x00; // Placed
        pkt[6] = compute_checksum(&pkt[..6]);

        let parsed = parse_packet(&pkt).expect("valid event");
        assert_eq!(
            parsed,
            BaseMessage::Event(RawTagEvent {
                pad: Pad::Player1,
                tag_type: 0x09,
                tag_index: 0,
                action: TagAction::Placed,
            })
        );
    }
}
