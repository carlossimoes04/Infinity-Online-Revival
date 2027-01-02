//! Xbox 360 Disney Infinity Base transport (`INF-8032385`, XUSB over WinUSB).
//!
//! Hardware notes:
//! - Xbox 360 bases use Microsoft's proprietary XUSB peripheral class rather than standard
//!   USB HID, so on Windows they require binding the **WinUSB** driver (e.g., via Zadig).
//! - XUSB data packets wrap the standard 32-byte Infinity Base command/response frame
//!   with a 2-byte XUSB report header (`[0x0B, 0x20]`).

use std::time::Duration;

use crate::protocol::{DIR_BASE_EVENT, DIR_BASE_RESPONSE, PACKET_SIZE};
use crate::transport::{BaseFamily, BaseTransport, TransportError};

#[cfg(windows)]
use crate::transport::winusb_win::{find_usb_interface_path, WinUsbDevice};

/// Known USB VID:PID pairs for Xbox 360 Disney Infinity Bases (`INF-8032385`).
pub const XBOX360_VID_PIDS: &[(u16, u16)] = &[
    (0x24C6, 0xFA00), // Official Xbox 360 Disney Infinity Base (ThrustMaster / PDP XSM3)
    (0x0E6F, 0x012B), // Alternate PDP Xbox 360 portal revision
];

/// 2-byte XUSB header prepended to 32-byte Infinity Base payloads.
pub const XUSB_HEADER: [u8; 2] = [0x0B, 0x20];

/// Wrap a standard 32-byte Infinity Base command into a 34-byte XUSB Interrupt OUT packet.
pub fn wrap_xusb_frame(payload: &[u8; PACKET_SIZE]) -> [u8; PACKET_SIZE + 2] {
    let mut out = [0u8; PACKET_SIZE + 2];
    out[0] = XUSB_HEADER[0];
    out[1] = XUSB_HEADER[1];
    out[2..].copy_from_slice(payload);
    out
}

/// Unwrap an incoming XUSB Interrupt IN packet into a standard 32-byte Infinity Base frame.
///
/// Accepts both 34-byte XUSB-framed packets (`[0x0B, 0x20, 0xAA/0xAB, ...]`) and raw
/// 32-byte packets (`[0xAA/0xAB, ...]`).
pub fn unwrap_xusb_frame(raw: &[u8]) -> Option<[u8; PACKET_SIZE]> {
    if raw.len() >= PACKET_SIZE + 2
        && raw[0] == XUSB_HEADER[0]
        && matches!(raw[2], DIR_BASE_RESPONSE | DIR_BASE_EVENT)
    {
        let mut out = [0u8; PACKET_SIZE];
        out.copy_from_slice(&raw[2..2 + PACKET_SIZE]);
        return Some(out);
    }
    if raw.len() >= PACKET_SIZE && matches!(raw[0], DIR_BASE_RESPONSE | DIR_BASE_EVENT) {
        let mut out = [0u8; PACKET_SIZE];
        out.copy_from_slice(&raw[..PACKET_SIZE]);
        return Some(out);
    }
    None
}

#[cfg(windows)]
pub struct Xbox360Transport {
    dev: WinUsbDevice,
}

#[cfg(windows)]
impl Xbox360Transport {
    pub fn open_first() -> Result<Self, TransportError> {
        let (vid, pid, path) = find_usb_interface_path(XBOX360_VID_PIDS).ok_or_else(|| {
            TransportError::NotFound("No Xbox 360 Disney Infinity Base detected".to_string())
        })?;
        let dev = WinUsbDevice::open(vid, pid, &path)?;
        Ok(Self { dev })
    }
}

#[cfg(windows)]
impl BaseTransport for Xbox360Transport {
    fn family(&self) -> BaseFamily {
        BaseFamily::Xbox360
    }

    fn description(&self) -> String {
        format!(
            "Xbox 360 Disney Infinity Base (WinUSB) [0x{:04X}:0x{:04X}]",
            self.dev.vid, self.dev.pid
        )
    }

    fn write_frame(&mut self, frame: &[u8; PACKET_SIZE]) -> Result<(), TransportError> {
        let xusb = wrap_xusb_frame(frame);
        self.dev.write_raw(&xusb)
    }

    fn read_frame(&mut self, timeout: Duration) -> Result<[u8; PACKET_SIZE], TransportError> {
        let mut buf = [0u8; 64];
        let n = self.dev.read_raw(&mut buf, timeout)?;
        unwrap_xusb_frame(&buf[..n]).ok_or(TransportError::Timeout)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::protocol::{cmd_activate, compute_checksum};

    #[test]
    fn test_xusb_wrap_and_unwrap() {
        let cmd = cmd_activate(1);
        let wrapped = wrap_xusb_frame(&cmd);
        assert_eq!(wrapped.len(), 34);
        assert_eq!(&wrapped[0..2], &[0x0B, 0x20]);
        assert_eq!(&wrapped[2..], &cmd);

        // Simulate XUSB-framed 0xAB tag placement event
        let mut ev = [0u8; PACKET_SIZE];
        ev[0] = DIR_BASE_EVENT;
        ev[1] = 0x04;
        ev[2] = 0x02;
        ev[3] = 0x09;
        ev[4] = 0x00;
        ev[5] = 0x00;
        ev[6] = compute_checksum(&ev[..6]);

        let mut xusb_in = [0u8; 34];
        xusb_in[0..2].copy_from_slice(&XUSB_HEADER);
        xusb_in[2..].copy_from_slice(&ev);
        assert_eq!(unwrap_xusb_frame(&xusb_in), Some(ev));
    }
}
