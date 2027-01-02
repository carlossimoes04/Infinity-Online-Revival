//! Diagnostic & Live Monitor CLI (`base_diag`) for Infinity: Base Revival.
//!
//! Usage:
//!   base_diag              -> Live Universal USB HID monitor using BaseService (hot-plug + debouncing)
//!   base_diag --list       -> List detected USB HID Disney Infinity Bases
//!   base_diag --mock       -> Run full protocol + AES-128 decryption demo using MockTransport
//!
//! Strictly read-only: NEVER writes to physical NFC tags.

use std::env;
use std::thread;
use std::time::Duration;

use base_revival::protocol::Pad;
use base_revival::registry::{PlacementCheck, SkuRegistry};
use base_revival::service::{BaseCommand, BaseService, BaseServiceConfig};
use base_revival::tracker::ToyEvent;
use base_revival::transport::mock::MockTransport;
use base_revival::transport::BaseTransport;

#[cfg(windows)]
use base_revival::transport::hid_win::enumerate_universal_bases;

fn hex_str(bytes: &[u8]) -> String {
    bytes
        .iter()
        .map(|b| format!("{b:02X}"))
        .collect::<Vec<_>>()
        .join(" ")
}

fn run_mock_demo() {
    println!("=== Infinity: Base Revival — Diagnostic (MOCK MODE via BaseService) ===");
    let cfg = BaseServiceConfig {
        debounce: Duration::from_millis(80),
        reconnect_interval: Duration::from_millis(200),
        ..Default::default()
    };

    let mut opened = false;
    let svc = BaseService::start(cfg, move || {
        if opened {
            return Err(base_revival::transport::TransportError::NotFound(
                "mock already opened".into(),
            ));
        }
        opened = true;
        let mut mock = MockTransport::new();
        mock.place_toy(
            Pad::Player1,
            0,
            [0x04, 0x7F, 0x77, 0x7A, 0x8C, 0x3A, 0x80],
            1_000_200,
        );
        mock.place_toy(
            Pad::Player2,
            1,
            [0x04, 0xB5, 0x31, 0x93, 0xBA, 0x1B, 0x80],
            1_000_203,
        );
        mock.place_toy(
            Pad::Hex,
            2,
            [0x04, 0x07, 0xF2, 0x7A, 0x8C, 0x3A, 0x81],
            2_000_202,
        );
        Ok(Box::new(mock) as Box<dyn BaseTransport>)
    });

    let registry = SkuRegistry::load_embedded().expect("load embedded SKU database");
    println!("[INFO] Loaded SKU Registry: {} toys\n", registry.len());

    let mut received = 0;
    while received < 4 {
        match svc.events().recv_timeout(Duration::from_secs(2)) {
            Ok(ev) => {
                received += 1;
                match ev {
                    ToyEvent::BaseConnected {
                        family,
                        description,
                    } => {
                        println!("[CONNECTED] {description} ({family})");
                        let _ = svc.send_command(BaseCommand::SetLed {
                            pad: Pad::All,
                            r: 0,
                            g: 120,
                            b: 255,
                        });
                    }
                    ToyEvent::TagPlaced {
                        pad,
                        tag_index,
                        uid,
                        model_id,
                    } => {
                        let check = registry.validate_placement(pad, model_id);
                        match check {
                            PlacementCheck::Valid(e) => println!(
                                "  [PLACED] {pad} | idx={tag_index} | {} [{}] ({}) | SKU={} | Icon={} | UID={}",
                                e.display_name, e.category, e.franchise, e.game_sku, e.icon, hex_str(&uid)
                            ),
                            PlacementCheck::WrongPad { entry, expected } => println!(
                                "  [WARN]   {pad} | {} placed on wrong pad (expected: {expected})",
                                entry.display_name
                            ),
                            PlacementCheck::UnsupportedOnPc(e) => println!(
                                "  [WARN]   {pad} | {} (Model ID={model_id}) is not installed on PC",
                                e.display_name
                            ),
                            PlacementCheck::UnknownModel { model_id } => println!(
                                "  [UNKNOWN] {pad} | Model ID={model_id} (0x{model_id:06X}) | UID={}",
                                hex_str(&uid)
                            ),
                        }
                    }
                    ToyEvent::TagRemoved {
                        pad,
                        tag_index,
                        model_id,
                        ..
                    } => {
                        let name = registry
                            .resolve(model_id)
                            .map(|e| e.display_name.as_str())
                            .unwrap_or("Unknown");
                        println!("  [REMOVED] {pad} | idx={tag_index} | {name} (Model ID={model_id})");
                    }
                    ToyEvent::BaseDisconnected => println!("[DISCONNECTED]"),
                }
            }
            Err(_) => break,
        }
    }

    if let Ok(snap) = svc.snapshot() {
        println!(
            "\n[OK] Mock BaseService snapshot: total={} (Hex={}, P1={}, P2={})",
            snap.total_count(),
            snap.hex.len(),
            snap.player1.len(),
            snap.player2.len()
        );
    }
}

#[cfg(windows)]
fn run_live_service() {
    let registry = SkuRegistry::load_embedded().expect("load embedded SKU database");
    println!("=== Infinity: Base Revival — Live BaseService Monitor (Hot-Plug + SKU Registry) ===");
    println!("[INFO] Loaded SKU Registry: {} toys", registry.len());
    println!("[INFO] Waiting for Universal USB HID Base (0x0E6F:0x0129)... (Ctrl+C to exit)");
    println!("[INFO] Policy: ID-Only / Strict Read-Only (PC save progression used)\n");

    let svc = BaseService::start_auto_detect(BaseServiceConfig::default());

    for ev in svc.events().iter() {
        match ev {
            ToyEvent::BaseConnected {
                family,
                description,
            } => {
                println!("[CONNECTED] {description} ({family})");
                println!("[INFO] Testing pad LEDs (Hex=Gold, P1=Blue, P2=Green)...");
                let _ = svc.send_command(BaseCommand::SetLed {
                    pad: Pad::Hex,
                    r: 255,
                    g: 180,
                    b: 0,
                });
                let _ = svc.send_command(BaseCommand::SetLed {
                    pad: Pad::Player1,
                    r: 0,
                    g: 140,
                    b: 255,
                });
                let _ = svc.send_command(BaseCommand::SetLed {
                    pad: Pad::Player2,
                    r: 0,
                    g: 220,
                    b: 80,
                });
                thread::sleep(Duration::from_millis(1200));
                let _ = svc.send_command(BaseCommand::FadeLed {
                    pad: Pad::All,
                    ticks: 8,
                    count: 1,
                    r: 0,
                    g: 20,
                    b: 60,
                });
                println!("[READY] Place, stack, swap, or unplug/replug the base anytime...\n");
            }
            ToyEvent::BaseDisconnected => {
                println!("\n[DISCONNECTED] Physical base unplugged — watching for reconnection...\n");
            }
            ToyEvent::TagPlaced {
                pad,
                tag_index,
                uid,
                model_id,
            } => {
                let check = registry.validate_placement(pad, model_id);
                let [r, g, b] = check.recommended_led_rgb();
                match check {
                    PlacementCheck::Valid(e) => {
                        println!(
                            "[PLACED]  {pad:<16} | {} [{}] ({}) | SKU={} | Icon={} | UID={}",
                            e.display_name,
                            e.category,
                            e.franchise,
                            e.game_sku,
                            e.icon,
                            hex_str(&uid)
                        );
                    }
                    PlacementCheck::WrongPad { entry, expected } => {
                        println!(
                            "[WARN]    {pad:<16} | {} placed on wrong pad (expected: {expected})",
                            entry.display_name
                        );
                    }
                    PlacementCheck::UnsupportedOnPc(e) => {
                        println!(
                            "[WARN]    {pad:<16} | {} (Model ID={model_id}) is not available in this PC install",
                            e.display_name
                        );
                    }
                    PlacementCheck::UnknownModel { model_id } => {
                        println!(
                            "[UNKNOWN] {pad:<16} | idx={tag_index} | Model ID={model_id} (0x{model_id:06X}) | UID={}",
                            hex_str(&uid)
                        );
                    }
                }
                let _ = svc.send_command(BaseCommand::SetLed { pad, r, g, b });
            }
            ToyEvent::TagRemoved {
                pad,
                tag_index,
                uid,
                model_id,
            } => {
                let name = registry
                    .resolve(model_id)
                    .map(|e| e.display_name.as_str())
                    .unwrap_or("Unknown");
                println!(
                    "[REMOVED] {pad:<16} | idx={tag_index} | {name} (Model ID={model_id}) | UID={}",
                    hex_str(&uid)
                );
                if let Ok(snap) = svc.snapshot() {
                    let pad_empty = match pad {
                        Pad::Hex => snap.hex.is_empty(),
                        Pad::Player1 => snap.player1.is_empty(),
                        Pad::Player2 => snap.player2.is_empty(),
                        Pad::All => snap.total_count() == 0,
                    };
                    if pad_empty {
                        let _ = svc.send_command(BaseCommand::FadeLed {
                            pad,
                            ticks: 8,
                            count: 1,
                            r: 0,
                            g: 20,
                            b: 60,
                        });
                    }
                }
            }
        }
    }
}

fn main() {
    let args: Vec<String> = env::args().skip(1).collect();
    if args.iter().any(|a| a == "--mock") {
        run_mock_demo();
        return;
    }

    #[cfg(windows)]
    if args.iter().any(|a| a == "--list") {
        let bases = enumerate_universal_bases();
        let xbox_diag = base_revival::transport::diagnose_xbox_bases();
        if bases.is_empty() && xbox_diag.is_empty() {
            println!("No Disney Infinity Base (PS3/PS4/Wii/Wii U, Xbox 360, or Xbox One) found.");
        } else {
            for (i, b) in bases.iter().enumerate() {
                println!(
                    "[HID-{i}] {} | {} | VID=0x{:04X} PID=0x{:04X}\n    Path: {}",
                    b.product_name, b.family, b.vid, b.pid, b.path
                );
            }
            for (i, xb) in xbox_diag.iter().enumerate() {
                let status = if xb.winusb_ready {
                    "WinUSB READY"
                } else {
                    "NEEDS WinUSB (bind via Zadig)"
                };
                println!(
                    "[XBOX-{i}] {} | VID=0x{:04X} PID=0x{:04X} | Driver={} -> {}",
                    xb.family, xb.vid, xb.pid, xb.service_name, status
                );
            }
        }
        return;
    }

    #[cfg(windows)]
    run_live_service();

    #[cfg(not(windows))]
    {
        eprintln!("Live WinHID transport is Windows-only; use `base_diag --mock` on other OSes.");
    }
}
