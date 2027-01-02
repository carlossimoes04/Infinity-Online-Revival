//! Xbox One / Series X|S Disney Infinity Base transport (`INF-8037059`, GIP over WinUSB).
//!
//! Hardware notes:
//! - Xbox One bases use Microsoft's **GIP** (Gaming Input Protocol, USB class `0xFF`,
//!   subclass `0x47`, protocol `0xD0`), requiring **WinUSB** (via Zadig) on Windows.
//! - Every GIP packet carries a 4-byte header `[cmd, flags, seq, len]`.
//! - On connect, the host sends GIP Power-On (`0x05`) before exchanging vendor-specific
//!   GIP data packets carrying the standard 32-byte Infinity Base command/response frames.

use std::time::Duration;

use crate::protocol::{DIR_BASE_EVENT, DIR_BASE_RESPONSE, PACKET_SIZE};
use crate::transport::{BaseFamily, BaseTransport, TransportError};

#[cfg(windows)]
use crate::transport::winusb_win::{find_usb_interface_path, WinUsbDevice};

/// Known USB VID:PID pairs for Xbox One / Series X|S Disney Infinity Bases (`INF-8037059`).
pub const XBOX_ONE_VID_PIDS: &[(u16, u16)] = &[
    (0x0E6F, 0x012A), // PDP Xbox One Disney Infinity Base
    (0x0E6F, 0x0246), // Alternate PDP Xbox One portal revision
];

pub const GIP_CMD_ANNOUNCE: u8 = 0x02;
pub const GIP_CMD_POWER: u8 = 0x05;
pub const GIP_CMD_VENDOR_DATA: u8 = 0x20;
pub const GIP_FLAG_INTERNAL: u8 = 0x20;

/// Build a 5-byte GIP Power-On initialization packet (`[0x05, 0x20, seq, 0x01, 0x00]`).
pub fn build_gip_power_on(seq: u8) -> [u8; 5] {
    [GIP_CMD_POWER, GIP_FLAG_INTERNAL, seq, 0x01, 0x00]
}

/// Wrap a standard 32-byte Infinity Base command into a 36-byte GIP data packet.
pub fn wrap_gip_frame(gip_seq: u8, payload: &[u8; PACKET_SIZE]) -> [u8; PACKET_SIZE + 4] {
    let mut out = [0u8; PACKET_SIZE + 4];
    out[0] = GIP_CMD_VENDOR_DATA;
    out[1] = GIP_FLAG_INTERNAL;
    out[2] = gip_seq;
    out[3] = PACKET_SIZE as u8;
    out[4..].copy_from_slice(payload);
    out
}

/// Unwrap an incoming GIP packet into a standard 32-byte Infinity Base response/event frame.
///
/// Ignores GIP control/announce frames (`0x02`, `0x03`, etc.) by returning `None`.
pub fn unwrap_gip_frame(raw: &[u8]) -> Option<[u8; PACKET_SIZE]> {
    if raw.len() >= PACKET_SIZE + 4
        && raw[0] == GIP_CMD_VENDOR_DATA
        && matches!(raw[4], DIR_BASE_RESPONSE | DIR_BASE_EVENT)
    {
        let mut out = [0u8; PACKET_SIZE];
        out.copy_from_slice(&raw[4..4 + PACKET_SIZE]);
        return Some(out);
    }
    None
}

#[cfg(windows)]
pub struct XboxOneTransport {
    dev: WinUsbDevice,
    gip_seq: u8,
}

#[cfg(windows)]
impl XboxOneTransport {
    pub fn open_first() -> Result<Self, TransportError> {
        let (vid, pid, path) = find_usb_interface_path(XBOX_ONE_VID_PIDS).ok_or_else(|| {
            TransportError::NotFound("No Xbox One Disney Infinity Base detected".to_string())
        })?;
        let mut dev = WinUsbDevice::open(vid, pid, &path)?;
        // Send GIP Power-On handshake to wake the peripheral.
        let power_on = build_gip_power_on(1);
        let _ = dev.write_raw(&power_on);
        Ok(Self { dev, gip_seq: 2 })
    }

    fn next_gip_seq(&mut self) -> u8 {
        let s = self.gip_seq;
        self.gip_seq = self.gip_seq.wrapping_add(1);
        if self.gip_seq == 0 {
            self.gip_seq = 1;
        }
        s
    }
}

#[cfg(windows)]
impl BaseTransport for XboxOneTransport {
    fn family(&self) -> BaseFamily {
        BaseFamily::XboxOne
    }

    fn description(&self) -> String {
        format!(
            "Xbox One Disney Infinity Base (GIP/WinUSB) [0x{:04X}:0x{:04X}]",
            self.dev.vid, self.dev.pid
        )
    }

    fn write_frame(&mut self, frame: &[u8; PACKET_SIZE]) -> Result<(), TransportError> {
        let seq = self.next_gip_seq();
        let gip = wrap_gip_frame(seq, frame);
        self.dev.write_raw(&gip)
    }

    fn read_frame(&mut self, timeout: Duration) -> Result<[u8; PACKET_SIZE], TransportError> {
        let mut buf = [0u8; 64];
        let n = self.dev.read_raw(&mut buf, timeout)?;
        unwrap_gip_frame(&buf[..n]).ok_or(TransportError::Timeout)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::protocol::{cmd_activate, compute_checksum};

    #[test]
    fn test_gip_power_on_and_framing() {
        let init = build_gip_power_on(1);
        assert_eq!(init, [0x05, 0x20, 0x01, 0x01, 0x00]);

        let cmd = cmd_activate(1);
        let wrapped = wrap_gip_frame(2, &cmd);
        assert_eq!(wrapped.len(), 36);
        assert_eq!(&wrapped[0..4], &[0x20, 0x20, 0x02, 0x20]);
        assert_eq!(&wrapped[4..], &cmd);

        // GIP Announce packet should be ignored (returns None)
        let announce = [GIP_CMD_ANNOUNCE, 0x20, 0x01, 0x1C, 0, 0, 0, 0];
        assert_eq!(unwrap_gip_frame(&announce), None);

        // GIP vendor data packet carrying 0xAA response should unwrap cleanly
        let mut resp = [0u8; PACKET_SIZE];
        resp[0] = DIR_BASE_RESPONSE;
        resp[1] = 0x02;
        resp[2] = 0x01;
        resp[3] = 0x00;
        resp[4] = compute_checksum(&resp[..4]);

        let mut gip_in = [0u8; 36];
        gip_in[0..4].copy_from_slice(&[GIP_CMD_VENDOR_DATA, GIP_FLAG_INTERNAL, 0x05, 0x20]);
        gip_in[4..].copy_from_slice(&resp);
        assert_eq!(unwrap_gip_frame(&gip_in), Some(resp));
    }
}
