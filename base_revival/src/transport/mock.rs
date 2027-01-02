//! Software Mock / Virtual Disney Infinity Base transport for hardware-free testing.
//!
//! Speaks the exact same 32-byte protocol as a physical base, including AES-128
//! encrypted Block 1 responses, presence queries, LED commands, and `0xAB` events.

use std::collections::{HashMap, VecDeque};
use std::time::Duration;

use crate::crypto::{encrypt_block1_for_mock, make_mock_block1_plaintext};
use crate::protocol::{
    compute_checksum, Pad, CMD_ACTIVATE, CMD_FADE_COLOR, CMD_FLASH_COLOR, CMD_GET_PRESENCE,
    CMD_GET_UID, CMD_READ_BLOCK, CMD_SET_COLOR, DIR_BASE_EVENT, DIR_BASE_RESPONSE, PACKET_SIZE,
};
use crate::transport::{BaseFamily, BaseTransport, TransportError};

#[derive(Debug, Clone)]
pub struct MockToy {
    pub pad: Pad,
    pub tag_index: u8,
    pub uid: [u8; 7],
    pub model_id: u32,
}

pub struct MockTransport {
    activated: bool,
    toys: HashMap<u8, MockToy>,
    rx_queue: VecDeque<[u8; PACKET_SIZE]>,
    pub led_log: Vec<(Pad, u8, u8, u8)>,
}

impl MockTransport {
    pub fn new() -> Self {
        Self {
            activated: false,
            toys: HashMap::new(),
            rx_queue: VecDeque::new(),
            led_log: Vec::new(),
        }
    }

    /// Simulate placing a physical figure/disc onto a pad (emits an `0xAB` Placed event).
    pub fn place_toy(&mut self, pad: Pad, tag_index: u8, uid: [u8; 7], model_id: u32) {
        self.toys.insert(
            tag_index,
            MockToy {
                pad,
                tag_index,
                uid,
                model_id,
            },
        );
        self.push_event(pad, tag_index, 0x00);
    }

    /// Simulate lifting a physical figure/disc off a pad (emits an `0xAB` Removed event).
    pub fn remove_toy(&mut self, tag_index: u8) {
        if let Some(toy) = self.toys.remove(&tag_index) {
            self.push_event(toy.pad, tag_index, 0x01);
        }
    }

    fn push_event(&mut self, pad: Pad, tag_index: u8, action: u8) {
        let mut pkt = [0u8; PACKET_SIZE];
        pkt[0] = DIR_BASE_EVENT;
        pkt[1] = 0x04;
        pkt[2] = pad as u8;
        pkt[3] = 0x09; // MIFARE Mini
        pkt[4] = tag_index;
        pkt[5] = action;
        pkt[6] = compute_checksum(&pkt[..6]);
        self.rx_queue.push_back(pkt);
    }

    fn push_response(&mut self, seq: u8, payload: &[u8]) {
        let len = 1 + payload.len(); // seq + payload
        let mut pkt = [0u8; PACKET_SIZE];
        pkt[0] = DIR_BASE_RESPONSE;
        pkt[1] = len as u8;
        pkt[2] = seq;
        pkt[3..3 + payload.len()].copy_from_slice(payload);
        let chk_idx = 2 + len;
        pkt[chk_idx] = compute_checksum(&pkt[..chk_idx]);
        self.rx_queue.push_back(pkt);
    }
}

impl Default for MockTransport {
    fn default() -> Self {
        Self::new()
    }
}

impl BaseTransport for MockTransport {
    fn family(&self) -> BaseFamily {
        BaseFamily::Mock
    }

    fn description(&self) -> String {
        "Mock Disney Infinity Base (Software Simulator)".to_string()
    }

    fn write_frame(&mut self, frame: &[u8; PACKET_SIZE]) -> Result<(), TransportError> {
        let cmd = frame[2];
        let seq = frame[3];

        match cmd {
            CMD_ACTIVATE => {
                self.activated = true;
                self.push_response(seq, &[0x00]);
            }
            CMD_SET_COLOR => {
                if let Some(pad) = Pad::from_u8(frame[4]) {
                    self.led_log.push((pad, frame[5], frame[6], frame[7]));
                }
                self.push_response(seq, &[]);
            }
            CMD_FADE_COLOR => {
                if let Some(pad) = Pad::from_u8(frame[4]) {
                    self.led_log.push((pad, frame[7], frame[8], frame[9]));
                }
                self.push_response(seq, &[]);
            }
            CMD_FLASH_COLOR => {
                if let Some(pad) = Pad::from_u8(frame[4]) {
                    self.led_log.push((pad, frame[8], frame[9], frame[10]));
                }
                self.push_response(seq, &[]);
            }
            CMD_GET_PRESENCE => {
                let mut payload = Vec::new();
                let mut sorted: Vec<&MockToy> = self.toys.values().collect();
                sorted.sort_by_key(|t| t.tag_index);
                for t in sorted {
                    let b0 = (((t.pad as u8) & 0x0F) << 4) | (t.tag_index & 0x0F);
                    payload.push(b0);
                    payload.push(0x09);
                }
                self.push_response(seq, &payload);
            }
            CMD_GET_UID => {
                let tag_index = frame[4];
                if let Some(toy) = self.toys.get(&tag_index) {
                    let mut payload = Vec::with_capacity(8);
                    payload.push(0x00); // OK
                    payload.extend_from_slice(&toy.uid);
                    self.push_response(seq, &payload);
                } else {
                    self.push_response(seq, &[0x01]); // Not found
                }
            }
            CMD_READ_BLOCK => {
                let tag_index = frame[4];
                let sector = frame[5];
                let block = frame[6];
                if sector == 0 && block == 1 {
                    if let Some(toy) = self.toys.get(&tag_index) {
                        let pt = make_mock_block1_plaintext(toy.model_id);
                        let ct = encrypt_block1_for_mock(&toy.uid, &pt);
                        let mut payload = Vec::with_capacity(17);
                        payload.push(0x00); // OK
                        payload.extend_from_slice(&ct);
                        self.push_response(seq, &payload);
                    } else {
                        self.push_response(seq, &[0x01]);
                    }
                } else {
                    // Only Sector 0, Block 1 is ever read in Base Revival.
                    self.push_response(seq, &[0x02]);
                }
            }
            _ => {
                self.push_response(seq, &[0xFF]);
            }
        }
        Ok(())
    }

    fn read_frame(&mut self, _timeout: Duration) -> Result<[u8; PACKET_SIZE], TransportError> {
        self.rx_queue.pop_front().ok_or(TransportError::Timeout)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::crypto::{decrypt_block1, extract_model_id};
    use crate::protocol::{
        cmd_activate, cmd_get_presence, cmd_get_uid, cmd_read_block, parse_packet,
        parse_presence_payload, parse_read_block_payload, parse_uid_payload, BaseMessage,
        TagAction,
    };

    #[test]
    fn test_mock_full_id_only_flow() {
        let mut mock = MockTransport::new();
        let uid = [0x04, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF];
        let model_id = 1_000_201u32;

        // 1. Activate
        mock.write_frame(&cmd_activate(1)).unwrap();
        let resp = parse_packet(&mock.read_frame(Duration::from_millis(10)).unwrap()).unwrap();
        assert!(matches!(resp, BaseMessage::Response { seq: 1, .. }));

        // 2. Place figure on Player 1 pad
        mock.place_toy(Pad::Player1, 0, uid, model_id);
        let ev = parse_packet(&mock.read_frame(Duration::from_millis(10)).unwrap()).unwrap();
        match ev {
            BaseMessage::Event(e) => {
                assert_eq!(e.pad, Pad::Player1);
                assert_eq!(e.tag_index, 0);
                assert_eq!(e.action, TagAction::Placed);
            }
            _ => panic!("Expected Placed event"),
        }

        // 3. Get Presence
        mock.write_frame(&cmd_get_presence(2)).unwrap();
        let pres_msg = parse_packet(&mock.read_frame(Duration::from_millis(10)).unwrap()).unwrap();
        if let BaseMessage::Response { payload, .. } = pres_msg {
            let entries = parse_presence_payload(&payload);
            assert_eq!(entries.len(), 1);
            assert_eq!(entries[0].pad, Pad::Player1);
            assert_eq!(entries[0].tag_index, 0);
        } else {
            panic!("Expected Presence response");
        }

        // 4. Get UID
        mock.write_frame(&cmd_get_uid(3, 0)).unwrap();
        let uid_msg = parse_packet(&mock.read_frame(Duration::from_millis(10)).unwrap()).unwrap();
        let got_uid = match uid_msg {
            BaseMessage::Response { payload, .. } => parse_uid_payload(&payload).unwrap(),
            _ => panic!("Expected UID response"),
        };
        assert_eq!(got_uid, uid);

        // 5. Read Block 1 & decrypt Model ID
        mock.write_frame(&cmd_read_block(4, 0, 0, 1)).unwrap();
        let blk_msg = parse_packet(&mock.read_frame(Duration::from_millis(10)).unwrap()).unwrap();
        let enc_blk = match blk_msg {
            BaseMessage::Response { payload, .. } => parse_read_block_payload(&payload).unwrap(),
            _ => panic!("Expected Read Block response"),
        };
        let dec = decrypt_block1(&got_uid, &enc_blk);
        assert_eq!(extract_model_id(&dec), model_id);
    }
}
