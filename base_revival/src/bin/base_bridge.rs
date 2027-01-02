//! Phase 3 Standalone Game Bridge Daemon (`base_bridge`).
//!
//! Connects a physical Disney Infinity Base (via `BaseService`) to `DisneyInfinity3.exe`
//! (`bink2w32.dll`) over the Windows Named Pipe `\\.\pipe\IOR_BaseRevival`.
//!
//! Usage:
//!   base_bridge                  -> Live PS4/Universal USB HID base + Named Pipe server
//!   base_bridge --authentic      -> Use Authentic removal mode (default: Seamless)
//!   base_bridge --mock           -> Test with MockTransport (no hardware required)
//!   base_bridge --pipe <name>    -> Custom pipe name (e.g., for Solo 2-Window Mode)
//!
//! Strictly ID-only & read-only: only sends resolved numeric SKUs to the game so PC save
//! progression (level, XP, skill tree) is always used and physical toys are never modified.

use std::env;
use std::time::Duration;

use base_revival::ipc::{
    translate_toy_event, BridgeInMessage, RemovalMode, DEFAULT_PIPE_NAME,
};
use base_revival::protocol::Pad;
use base_revival::registry::SkuRegistry;
use base_revival::service::{BaseCommand, BaseService, BaseServiceConfig};
use base_revival::tracker::ToyEvent;
use base_revival::transport::mock::MockTransport;
use base_revival::transport::BaseTransport;

#[cfg(windows)]
use base_revival::ipc::win_pipe::NamedPipeServer;

#[cfg(windows)]
fn main() {
    let args: Vec<String> = env::args().skip(1).collect();
    let use_mock = args.iter().any(|a| a == "--mock");
    let removal_mode = if args.iter().any(|a| a == "--authentic") {
        RemovalMode::Authentic
    } else {
        RemovalMode::Seamless
    };

    let pipe_name = args
        .windows(2)
        .find(|w| w[0] == "--pipe")
        .map(|w| w[1].clone())
        .unwrap_or_else(|| DEFAULT_PIPE_NAME.to_string());

    let registry = SkuRegistry::load_embedded().expect("load embedded SKU database");
    let mut pipe = NamedPipeServer::create(&pipe_name).expect("create Named Pipe server");

    println!("=== Infinity: Base Revival — Game Bridge Daemon (Phase 3) ===");
    println!("[INFO] SKU Registry  : {} toys loaded", registry.len());
    println!("[INFO] Named Pipe    : {}", pipe.pipe_name());
    println!("[INFO] Removal Mode  : {removal_mode}");
    println!("[INFO] NFC Policy    : ID-Only / Strict Read-Only (PC save progression used)");
    println!("[INFO] Waiting for DisneyInfinity3.exe (bink2w32.dll) & USB Base... (Ctrl+C to exit)\n");

    let svc = if use_mock {
        let mut opened = false;
        BaseService::start(BaseServiceConfig::default(), move || {
            if opened {
                return Err(base_revival::transport::TransportError::NotFound(
                    "mock already open".into(),
                ));
            }
            opened = true;
            let mut m = MockTransport::new();
            m.place_toy(
                Pad::Player1,
                0,
                [0x04, 0x7F, 0x77, 0x7A, 0x8C, 0x3A, 0x80],
                1_000_200,
            );
            Ok(Box::new(m) as Box<dyn BaseTransport>)
        })
    } else {
        BaseService::start_auto_detect(BaseServiceConfig::default())
    };

    loop {
        // 1. Accept incoming connection from `DisneyInfinity3.exe`
        if pipe.poll_accept() {
            println!("[IPC] DisneyInfinity3.exe connected to {}!", pipe.pipe_name());
            // Push current snapshot immediately so toys already sitting on the base sync right away
            if let Ok(snap) = svc.snapshot() {
                for tag in snap
                    .hex
                    .into_iter()
                    .chain(snap.player1.into_iter())
                    .chain(snap.player2.into_iter())
                {
                    let ev = ToyEvent::TagPlaced {
                        pad: tag.pad,
                        tag_index: tag.tag_index,
                        uid: tag.uid,
                        model_id: tag.model_id,
                    };
                    if let (Some(msg), _) = translate_toy_event(&ev, &registry, removal_mode) {
                        let line = msg.to_wire_line();
                        print!("  [IPC -> GAME] {line}");
                        pipe.send_line(&line);
                    }
                }
            }
        }

        // 2. Process feedback commands from `DisneyInfinity3.exe` (LEDs / resync)
        for line in pipe.poll_lines() {
            if let Some(in_msg) = BridgeInMessage::parse_wire_line(&line) {
                match in_msg {
                    BridgeInMessage::SetLed { pad, r, g, b } => {
                        let _ = svc.send_command(BaseCommand::SetLed { pad, r, g, b });
                    }
                    BridgeInMessage::FlashLed { pad, r, g, b } => {
                        let _ = svc.send_command(BaseCommand::FlashLed {
                            pad,
                            on_ticks: 4,
                            off_ticks: 4,
                            count: 3,
                            r,
                            g,
                            b,
                        });
                    }
                    BridgeInMessage::RequestResync => {
                        let _ = svc.send_command(BaseCommand::RescanPresence);
                    }
                    BridgeInMessage::Ack(msg) => {
                        println!("[GAME -> IPC] {msg}");
                    }
                }
            }
        }

        // 3. Forward debounced `ToyEvent`s from `BaseService` -> Game Bridge
        if let Ok(ev) = svc.events().recv_timeout(Duration::from_millis(25)) {
            let (out_msg, led) = translate_toy_event(&ev, &registry, removal_mode);
            if let Some((pad, [r, g, b])) = led {
                let _ = svc.send_command(BaseCommand::SetLed { pad, r, g, b });
            }
            if let Some(msg) = out_msg {
                let line = msg.to_wire_line();
                if pipe.is_client_connected() {
                    print!("[IPC -> GAME] {line}");
                    pipe.send_line(&line);
                } else {
                    print!("[BASE (game offline)] {line}");
                }
            }
            if let ToyEvent::TagRemoved { pad, .. } = ev {
                if let Ok(snap) = svc.snapshot() {
                    let empty = match pad {
                        Pad::Hex => snap.hex.is_empty(),
                        Pad::Player1 => snap.player1.is_empty(),
                        Pad::Player2 => snap.player2.is_empty(),
                        Pad::All => snap.total_count() == 0,
                    };
                    if empty {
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

#[cfg(not(windows))]
fn main() {
    eprintln!("base_bridge Named Pipe server is Windows-only.");
}
