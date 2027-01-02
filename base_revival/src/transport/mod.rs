//! Pluggable hardware transport abstraction (`BaseTransport`).
//!
//! All upper layers (protocol, NFC decryption, SKU resolution, game bridge) talk
//! exclusively through `BaseTransport`, making PS3/PS4/Wii/Wii U HID, Xbox 360,
//! Xbox One, and Mock bases interchangeable.

use std::fmt;
use std::time::Duration;

use crate::protocol::PACKET_SIZE;

#[cfg(windows)]
pub mod hid_win;
pub mod mock;
#[cfg(windows)]
pub mod winusb_win;
pub mod xbox360;
pub mod xbox_one;

/// Universal Disney Infinity Base (PS3, PS4, Wii, Wii U) USB HID identifiers.
pub const UNIVERSAL_HID_VID: u16 = 0x0E6F;
pub const UNIVERSAL_HID_PID: u16 = 0x0129;

/// Known hardware families supported (or planned) by Base Revival.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum BaseFamily {
    UniversalHid,
    Xbox360,
    XboxOne,
    Mock,
}

impl fmt::Display for BaseFamily {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            BaseFamily::UniversalHid => write!(f, "Universal USB HID (PS3/PS4/Wii/Wii U)"),
            BaseFamily::Xbox360 => write!(f, "Xbox 360 (XUSB / WinUSB)"),
            BaseFamily::XboxOne => write!(f, "Xbox One (GIP / WinUSB)"),
            BaseFamily::Mock => write!(f, "Mock / Virtual Base"),
        }
    }
}

#[derive(Debug, Clone)]
pub struct DetectedBase {
    pub family: BaseFamily,
    pub vid: u16,
    pub pid: u16,
    pub path: String,
    pub product_name: String,
}

#[derive(Debug)]
pub enum TransportError {
    NotFound(String),
    Io(String),
    Timeout,
    Disconnected,
}

impl fmt::Display for TransportError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            TransportError::NotFound(s) => write!(f, "Base not found: {s}"),
            TransportError::Io(s) => write!(f, "USB I/O error: {s}"),
            TransportError::Timeout => write!(f, "Read/Write timed out"),
            TransportError::Disconnected => write!(f, "Base disconnected"),
        }
    }
}

impl std::error::Error for TransportError {}

/// Uniform transport trait implemented by every physical and virtual base backend.
pub trait BaseTransport: Send {
    fn family(&self) -> BaseFamily;
    fn description(&self) -> String;

    /// Send a 32-byte Infinity Base command frame (transport handles HID/XUSB/GIP framing).
    fn write_frame(&mut self, frame: &[u8; PACKET_SIZE]) -> Result<(), TransportError>;

    /// Read a 32-byte Infinity Base response/event frame (returns `Err(Timeout)` if none arrived).
    fn read_frame(&mut self, timeout: Duration) -> Result<[u8; PACKET_SIZE], TransportError>;
}

/// Auto-detect and open the first available physical Disney Infinity Base across all
/// supported hardware families:
/// 1. Universal USB HID (PS3 / PS4 / Wii / Wii U — `0x0E6F:0x0129`)
/// 2. Xbox 360 Base (XUSB over WinUSB)
/// 3. Xbox One / Series Base (GIP over WinUSB)
#[cfg(windows)]
pub fn open_any_connected_base() -> Result<Box<dyn BaseTransport>, TransportError> {
    if let Ok(hid) = hid_win::WinHidTransport::open_first() {
        return Ok(Box::new(hid));
    }
    if let Ok(x360) = xbox360::Xbox360Transport::open_first() {
        return Ok(Box::new(x360));
    }
    if let Ok(xone) = xbox_one::XboxOneTransport::open_first() {
        return Ok(Box::new(xone));
    }
    Err(TransportError::NotFound(
        "No Disney Infinity Base (PS3/PS4/Wii/Wii U, Xbox 360, or Xbox One) detected.".to_string(),
    ))
}

/// Return WinUSB driver diagnostics for any connected Xbox 360 or Xbox One Disney Infinity Bases.
#[cfg(windows)]
pub fn diagnose_xbox_bases() -> Vec<winusb_win::XboxUsbDiagnostic> {
    let mut targets = Vec::new();
    for &(vid, pid) in xbox360::XBOX360_VID_PIDS {
        targets.push((BaseFamily::Xbox360, vid, pid));
    }
    for &(vid, pid) in xbox_one::XBOX_ONE_VID_PIDS {
        targets.push((BaseFamily::XboxOne, vid, pid));
    }
    winusb_win::scan_xbox_usb_diagnostics(&targets)
}
