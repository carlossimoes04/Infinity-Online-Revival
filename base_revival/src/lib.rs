//! Infinity: Base Revival — Core Hardware Transport, Protocol & Read-Only NFC Decoder.
//!
//! Strict Safety Policy:
//! - ID-only reading: reads ONLY UID (Block 0) and encrypted Model ID (Sector 0, Block 1).
//! - Zero writes: NFC write command (0xA3) is intentionally not implemented so physical
//!   figures, Play Sets, and Power Discs remain 100% untouched for console use.

pub mod artwork;
pub mod crypto;
pub mod ipc;
pub mod protocol;
pub mod registry;
pub mod service;
pub mod tracker;
pub mod transport;
