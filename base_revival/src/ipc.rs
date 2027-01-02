//! Named Pipe IPC Bridge between `base_revival` (x64 Rust) and `DisneyInfinity3.exe`
//! (`bink2w32.dll` x86 C++ Proxy DLL).
//!
//! Default pipe name: `\\.\pipe\IOR_BaseRevival`
//! Protocol: UTF-8 newline-delimited messages (`\n`), zero external dependencies.

use std::fmt;

use crate::protocol::Pad;
use crate::registry::{PlacementCheck, SkuRegistry, ToyCategory};
use crate::tracker::ToyEvent;

pub const DEFAULT_PIPE_NAME: &str = r"\\.\pipe\IOR_BaseRevival";

/// Behavior when a physical character figure is lifted off Player 1 / Player 2 pad.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum RemovalMode {
    /// Keep current character active in-game until another figure is placed (default for PC).
    Seamless,
    /// Notify the game on figure removal (console-like behavior).
    Authentic,
}

impl RemovalMode {
    pub fn as_str(self) -> &'static str {
        match self {
            RemovalMode::Seamless => "seamless",
            RemovalMode::Authentic => "authentic",
        }
    }
}

/// Outgoing message sent from Base Revival (Rust) -> Game Bridge (`bink2w32.dll`).
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum BridgeOutMessage {
    BaseStatus {
        connected: bool,
        family: String,
    },
    AvatarPlaced {
        slot: u8,
        sku: u32,
        name: String,
    },
    AvatarRemoved {
        slot: u8,
        sku: u32,
        mode: RemovalMode,
    },
    RoundDiscPlaced {
        slot: u8,
        sku: u32,
        name: String,
    },
    RoundDiscRemoved {
        slot: u8,
        sku: u32,
    },
    HexDiscPlaced {
        sku: u32,
        name: String,
    },
    HexDiscRemoved {
        sku: u32,
    },
    PlaySetPlaced {
        sku: u32,
        internal_name: String,
    },
    PlaySetRemoved {
        sku: u32,
    },
}

impl BridgeOutMessage {
    pub fn to_wire_line(&self) -> String {
        match self {
            BridgeOutMessage::BaseStatus { connected, family } => {
                let st = if *connected { "connected" } else { "disconnected" };
                format!("BASE_STATUS {st} {}\n", sanitize_token(family))
            }
            BridgeOutMessage::AvatarPlaced { slot, sku, name } => {
                format!("AVATAR_PLACED {slot} {sku} {}\n", sanitize_token(name))
            }
            BridgeOutMessage::AvatarRemoved { slot, sku, mode } => {
                format!("AVATAR_REMOVED {slot} {sku} {}\n", mode.as_str())
            }
            BridgeOutMessage::RoundDiscPlaced { slot, sku, name } => {
                format!("ROUND_DISC_PLACED {slot} {sku} {}\n", sanitize_token(name))
            }
            BridgeOutMessage::RoundDiscRemoved { slot, sku } => {
                format!("ROUND_DISC_REMOVED {slot} {sku}\n")
            }
            BridgeOutMessage::HexDiscPlaced { sku, name } => {
                format!("HEX_DISC_PLACED {sku} {}\n", sanitize_token(name))
            }
            BridgeOutMessage::HexDiscRemoved { sku } => {
                format!("HEX_DISC_REMOVED {sku}\n")
            }
            BridgeOutMessage::PlaySetPlaced { sku, internal_name } => {
                format!("PLAYSET_PLACED {sku} {}\n", sanitize_token(internal_name))
            }
            BridgeOutMessage::PlaySetRemoved { sku } => {
                format!("PLAYSET_REMOVED {sku}\n")
            }
        }
    }
}

/// Incoming feedback message sent from Game Bridge (`bink2w32.dll`) -> Base Revival (Rust).
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum BridgeInMessage {
    SetLed { pad: Pad, r: u8, g: u8, b: u8 },
    FlashLed { pad: Pad, r: u8, g: u8, b: u8 },
    RequestResync,
    Ack(String),
}

impl BridgeInMessage {
    pub fn parse_wire_line(line: &str) -> Option<Self> {
        let trimmed = line.trim();
        let parts: Vec<&str> = trimmed.split_whitespace().collect();
        if parts.is_empty() {
            return None;
        }
        match parts[0] {
            "LED" if parts.len() >= 5 => {
                let pad = Pad::from_u8(parts[1].parse().ok()?)?;
                let r = parts[2].parse().ok()?;
                let g = parts[3].parse().ok()?;
                let b = parts[4].parse().ok()?;
                Some(BridgeInMessage::SetLed { pad, r, g, b })
            }
            "FLASH" if parts.len() >= 5 => {
                let pad = Pad::from_u8(parts[1].parse().ok()?)?;
                let r = parts[2].parse().ok()?;
                let g = parts[3].parse().ok()?;
                let b = parts[4].parse().ok()?;
                Some(BridgeInMessage::FlashLed { pad, r, g, b })
            }
            "RESYNC" => Some(BridgeInMessage::RequestResync),
            "ACK" => Some(BridgeInMessage::Ack(trimmed.to_string())),
            _ => None,
        }
    }
}

fn sanitize_token(s: &str) -> String {
    s.replace(['\r', '\n'], " ").trim().to_string()
}

fn pad_to_player_slot(pad: Pad) -> Option<u8> {
    match pad {
        Pad::Player1 => Some(0),
        Pad::Player2 => Some(1),
        _ => None,
    }
}

/// Translate a debounced `ToyEvent` + `SkuRegistry` lookup into a Game Bridge wire message
/// (plus recommended LED RGB feedback).
///
/// Strictly ID-only: only passes the numeric `game_sku` so the game uses PC save progression.
pub fn translate_toy_event(
    ev: &ToyEvent,
    registry: &SkuRegistry,
    removal_mode: RemovalMode,
) -> (Option<BridgeOutMessage>, Option<(Pad, [u8; 3])>) {
    match ev {
        ToyEvent::BaseConnected { family, .. } => (
            Some(BridgeOutMessage::BaseStatus {
                connected: true,
                family: format!("{family}"),
            }),
            None,
        ),
        ToyEvent::BaseDisconnected => (
            Some(BridgeOutMessage::BaseStatus {
                connected: false,
                family: "None".to_string(),
            }),
            None,
        ),
        ToyEvent::TagPlaced { pad, model_id, .. } => {
            let check = registry.validate_placement(*pad, *model_id);
            let rgb = check.recommended_led_rgb();
            let msg = match check {
                PlacementCheck::Valid(entry) => match entry.category {
                    ToyCategory::Avatar => pad_to_player_slot(*pad).map(|slot| {
                        BridgeOutMessage::AvatarPlaced {
                            slot,
                            sku: entry.game_sku,
                            name: entry.display_name.clone(),
                        }
                    }),
                    ToyCategory::RoundDisc => pad_to_player_slot(*pad).map(|slot| {
                        BridgeOutMessage::RoundDiscPlaced {
                            slot,
                            sku: entry.game_sku,
                            name: entry.display_name.clone(),
                        }
                    }),
                    ToyCategory::HexDisc => Some(BridgeOutMessage::HexDiscPlaced {
                        sku: entry.game_sku,
                        name: entry.display_name.clone(),
                    }),
                    ToyCategory::PlaySet | ToyCategory::ToyBoxGame => {
                        Some(BridgeOutMessage::PlaySetPlaced {
                            sku: entry.game_sku,
                            internal_name: entry.internal_name.clone(),
                        })
                    }
                },
                PlacementCheck::WrongPad { .. }
                | PlacementCheck::UnsupportedOnPc(_)
                | PlacementCheck::UnknownModel { .. } => None,
            };
            (msg, Some((*pad, rgb)))
        }
        ToyEvent::TagRemoved { pad, model_id, .. } => {
            let msg = registry.resolve(*model_id).and_then(|entry| match entry.category {
                ToyCategory::Avatar => pad_to_player_slot(*pad).map(|slot| {
                    BridgeOutMessage::AvatarRemoved {
                        slot,
                        sku: entry.game_sku,
                        mode: removal_mode,
                    }
                }),
                ToyCategory::RoundDisc => pad_to_player_slot(*pad).map(|slot| {
                    BridgeOutMessage::RoundDiscRemoved {
                        slot,
                        sku: entry.game_sku,
                    }
                }),
                ToyCategory::HexDisc => Some(BridgeOutMessage::HexDiscRemoved {
                    sku: entry.game_sku,
                }),
                ToyCategory::PlaySet | ToyCategory::ToyBoxGame => {
                    Some(BridgeOutMessage::PlaySetRemoved {
                        sku: entry.game_sku,
                    })
                }
            });
            (msg, None)
        }
    }
}

// ============================================================================
// Windows Named Pipe Server (`\\.\pipe\IOR_BaseRevival`) — Zero External Crates
// ============================================================================

#[cfg(windows)]
pub mod win_pipe {
    use std::ffi::c_void;
    use std::ptr;

    type HANDLE = *mut c_void;
    type BOOL = i32;
    type DWORD = u32;

    const INVALID_HANDLE_VALUE: HANDLE = -1isize as HANDLE;
    const PIPE_ACCESS_DUPLEX: DWORD = 0x0000_0003;
    const PIPE_TYPE_BYTE: DWORD = 0x0000_0000;
    const PIPE_READMODE_BYTE: DWORD = 0x0000_0000;
    const PIPE_NOWAIT: DWORD = 0x0000_0001;
    const PIPE_UNLIMITED_INSTANCES: DWORD = 255;

    const ERROR_PIPE_CONNECTED: DWORD = 535;
    const ERROR_PIPE_LISTENING: DWORD = 536;
    const ERROR_NO_DATA: DWORD = 232;
    const ERROR_BROKEN_PIPE: DWORD = 109;

    #[link(name = "kernel32")]
    extern "system" {
        fn CreateNamedPipeW(
            lp_name: *const u16,
            dw_open_mode: DWORD,
            dw_pipe_mode: DWORD,
            n_max_instances: DWORD,
            n_out_buffer_size: DWORD,
            n_in_buffer_size: DWORD,
            n_default_time_out: DWORD,
            lp_security_attributes: *mut c_void,
        ) -> HANDLE;
        fn ConnectNamedPipe(h_named_pipe: HANDLE, lp_overlapped: *mut c_void) -> BOOL;
        fn DisconnectNamedPipe(h_named_pipe: HANDLE) -> BOOL;
        fn PeekNamedPipe(
            h_named_pipe: HANDLE,
            lp_buffer: *mut c_void,
            n_buffer_size: DWORD,
            lp_bytes_read: *mut DWORD,
            lp_total_bytes_avail: *mut DWORD,
            lp_bytes_left_this_message: *mut DWORD,
        ) -> BOOL;
        fn ReadFile(
            h_file: HANDLE,
            lp_buffer: *mut c_void,
            n_number_of_bytes_to_read: DWORD,
            lp_number_of_bytes_read: *mut DWORD,
            lp_overlapped: *mut c_void,
        ) -> BOOL;
        fn WriteFile(
            h_file: HANDLE,
            lp_buffer: *const c_void,
            n_number_of_bytes_to_write: DWORD,
            lp_number_of_bytes_written: *mut DWORD,
            lp_overlapped: *mut c_void,
        ) -> BOOL;
        fn CloseHandle(h_object: HANDLE) -> BOOL;
        fn GetLastError() -> DWORD;
    }

    /// Non-blocking single-client Named Pipe server that automatically recycles
    /// when `DisneyInfinity3.exe` disconnects and relaunches.
    pub struct NamedPipeServer {
        pipe_name: String,
        handle: HANDLE,
        client_connected: bool,
        rx_partial: String,
    }

    unsafe impl Send for NamedPipeServer {}

    impl NamedPipeServer {
        pub fn create(pipe_name: &str) -> Result<Self, String> {
            let mut wide: Vec<u16> = pipe_name.encode_utf16().collect();
            wide.push(0);

            unsafe {
                let handle = CreateNamedPipeW(
                    wide.as_ptr(),
                    PIPE_ACCESS_DUPLEX,
                    PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_NOWAIT,
                    PIPE_UNLIMITED_INSTANCES,
                    8192,
                    8192,
                    0,
                    ptr::null_mut(),
                );
                if handle == INVALID_HANDLE_VALUE {
                    let err = GetLastError();
                    return Err(format!(
                        "CreateNamedPipeW('{pipe_name}') failed (Win32 error {err})"
                    ));
                }
                Ok(Self {
                    pipe_name: pipe_name.to_string(),
                    handle,
                    client_connected: false,
                    rx_partial: String::new(),
                })
            }
        }

        pub fn pipe_name(&self) -> &str {
            &self.pipe_name
        }

        pub fn is_client_connected(&self) -> bool {
            self.client_connected
        }

        /// Poll for a connecting game client. Returns `true` on the tick a new client connects.
        pub fn poll_accept(&mut self) -> bool {
            if self.client_connected {
                return false;
            }
            unsafe {
                let ok = ConnectNamedPipe(self.handle, ptr::null_mut());
                if ok != 0 {
                    self.client_connected = true;
                    self.rx_partial.clear();
                    return true;
                }
                let err = GetLastError();
                if err == ERROR_PIPE_CONNECTED {
                    self.client_connected = true;
                    self.rx_partial.clear();
                    return true;
                }
                if err != ERROR_PIPE_LISTENING && err != ERROR_NO_DATA {
                    // Recycle pipe if broken
                    DisconnectNamedPipe(self.handle);
                }
                false
            }
        }

        /// Send a wire line to the connected game client (no-op if no client is attached).
        pub fn send_line(&mut self, line: &str) -> bool {
            if !self.client_connected {
                return false;
            }
            unsafe {
                let mut written: DWORD = 0;
                let ok = WriteFile(
                    self.handle,
                    line.as_ptr() as *const c_void,
                    line.len() as DWORD,
                    &mut written,
                    ptr::null_mut(),
                );
                if ok == 0 {
                    let err = GetLastError();
                    if err == ERROR_BROKEN_PIPE || err == ERROR_NO_DATA {
                        self.disconnect_client();
                    }
                    return false;
                }
                true
            }
        }

        /// Non-blocking read of any complete newline-terminated lines from the game client.
        pub fn poll_lines(&mut self) -> Vec<String> {
            let mut lines = Vec::new();
            if !self.client_connected {
                return lines;
            }

            unsafe {
                let mut avail: DWORD = 0;
                if PeekNamedPipe(
                    self.handle,
                    ptr::null_mut(),
                    0,
                    ptr::null_mut(),
                    &mut avail,
                    ptr::null_mut(),
                ) == 0
                {
                    let err = GetLastError();
                    if err == ERROR_BROKEN_PIPE {
                        self.disconnect_client();
                    }
                    return lines;
                }
                if avail == 0 {
                    return lines;
                }

                let mut buf = vec![0u8; (avail as usize).min(4096)];
                let mut read: DWORD = 0;
                if ReadFile(
                    self.handle,
                    buf.as_mut_ptr() as *mut c_void,
                    buf.len() as DWORD,
                    &mut read,
                    ptr::null_mut(),
                ) != 0
                {
                    let chunk = String::from_utf8_lossy(&buf[..read as usize]);
                    self.rx_partial.push_str(&chunk);
                    while let Some(nl) = self.rx_partial.find('\n') {
                        let line = self.rx_partial[..nl].trim().to_string();
                        self.rx_partial.drain(..=nl);
                        if !line.is_empty() {
                            lines.push(line);
                        }
                    }
                } else {
                    let err = GetLastError();
                    if err == ERROR_BROKEN_PIPE {
                        self.disconnect_client();
                    }
                }
            }
            lines
        }

        pub fn disconnect_client(&mut self) {
            if self.client_connected {
                unsafe {
                    DisconnectNamedPipe(self.handle);
                }
                self.client_connected = false;
                self.rx_partial.clear();
            }
        }
    }

    impl Drop for NamedPipeServer {
        fn drop(&mut self) {
            unsafe {
                if self.client_connected {
                    DisconnectNamedPipe(self.handle);
                }
                CloseHandle(self.handle);
            }
        }
    }
}

impl fmt::Display for RemovalMode {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}", self.as_str())
    }
}

/// Live UI-friendly representation of a physical toy currently sitting on a pad.
#[derive(Debug, Clone)]
pub struct UiPadToy {
    pub model_id: u32,
    pub game_sku: u32,
    pub display_name: String,
    pub category: String,
    pub franchise: String,
    pub icon: String,
    pub led_rgb: [u8; 3],
    pub warning: Option<String>,
}

/// Snapshot of live Base Revival state exposed to the `ior-app` UI (`Infinity Base` tab).
#[derive(Debug, Clone)]
pub struct LiveBaseState {
    pub connected: bool,
    pub family: String,
    pub description: String,
    pub game_connected: bool,
    pub removal_mode: RemovalMode,
    pub leds_enabled: bool,
    pub led_brightness: u8,
    pub hex_led: [u8; 3],
    pub p1_led: [u8; 3],
    pub p2_led: [u8; 3],
    pub hex: Vec<UiPadToy>,
    pub player1: Vec<UiPadToy>,
    pub player2: Vec<UiPadToy>,
}

impl Default for LiveBaseState {
    fn default() -> Self {
        Self {
            connected: false,
            family: "None".to_string(),
            description: "No Disney Infinity Base connected".to_string(),
            game_connected: false,
            removal_mode: RemovalMode::Authentic,
            leds_enabled: true,
            led_brightness: 100,
            hex_led: [0, 35, 90],
            p1_led: [0, 35, 90],
            p2_led: [0, 35, 90],
            hex: Vec::new(),
            player1: Vec::new(),
            player2: Vec::new(),
        }
    }
}

/// Control messages from the `ior-app` UI -> embedded Base Revival bridge thread.
#[derive(Debug, Clone)]
pub enum EmbeddedControl {
    SetSettings {
        removal_mode: RemovalMode,
        leds_enabled: bool,
        led_brightness: u8,
    },
    TestLeds,
    Rescan,
}

/// Thread-safe handle returned by `spawn_embedded_bridge()` for live UI inspection and control.
#[cfg(windows)]
#[derive(Clone)]
pub struct EmbeddedBridgeHandle {
    state: std::sync::Arc<std::sync::Mutex<LiveBaseState>>,
    ctrl_tx: std::sync::mpsc::Sender<EmbeddedControl>,
}

#[cfg(windows)]
impl EmbeddedBridgeHandle {
    pub fn snapshot(&self) -> LiveBaseState {
        self.state.lock().map(|g| g.clone()).unwrap_or_default()
    }

    pub fn set_settings(&self, removal_mode: RemovalMode, leds_enabled: bool, led_brightness: u8) {
        let clamped = led_brightness.min(100);
        if let Ok(mut g) = self.state.lock() {
            g.removal_mode = removal_mode;
            g.leds_enabled = leds_enabled;
            g.led_brightness = clamped;
        }
        let _ = self.ctrl_tx.send(EmbeddedControl::SetSettings {
            removal_mode,
            leds_enabled,
            led_brightness: clamped,
        });
    }

    pub fn test_leds(&self) {
        let _ = self.ctrl_tx.send(EmbeddedControl::TestLeds);
    }

    pub fn rescan(&self) {
        let _ = self.ctrl_tx.send(EmbeddedControl::Rescan);
    }
}

#[cfg(windows)]
fn scale_rgb(rgb: [u8; 3], enabled: bool, brightness: u8) -> [u8; 3] {
    if !enabled || brightness == 0 {
        return [0, 0, 0];
    }
    let b = brightness.min(100) as u16;
    [
        ((rgb[0] as u16 * b) / 100) as u8,
        ((rgb[1] as u16 * b) / 100) as u8,
        ((rgb[2] as u16 * b) / 100) as u8,
    ]
}

#[cfg(windows)]
fn build_ui_pad_toys(
    tags: &[crate::tracker::ToyTag],
    registry: &SkuRegistry,
) -> Vec<UiPadToy> {
    tags.iter()
        .map(|t| match registry.validate_placement(t.pad, t.model_id) {
            PlacementCheck::Valid(e) => UiPadToy {
                model_id: t.model_id,
                game_sku: e.game_sku,
                display_name: e.display_name.clone(),
                category: format!("{}", e.category),
                franchise: e.franchise.clone(),
                icon: e.icon.clone(),
                led_rgb: e.led_rgb,
                warning: None,
            },
            PlacementCheck::WrongPad { entry, expected } => UiPadToy {
                model_id: t.model_id,
                game_sku: entry.game_sku,
                display_name: entry.display_name.clone(),
                category: format!("{}", entry.category),
                franchise: entry.franchise.clone(),
                icon: entry.icon.clone(),
                led_rgb: [255, 140, 0],
                warning: Some(format!("Wrong pad (expected: {expected})")),
            },
            PlacementCheck::UnsupportedOnPc(e) => UiPadToy {
                model_id: t.model_id,
                game_sku: e.game_sku,
                display_name: e.display_name.clone(),
                category: format!("{}", e.category),
                franchise: e.franchise.clone(),
                icon: e.icon.clone(),
                led_rgb: [255, 140, 0],
                warning: Some("Not installed in this PC build".to_string()),
            },
            PlacementCheck::UnknownModel { model_id } => UiPadToy {
                model_id,
                game_sku: model_id,
                display_name: format!("Unknown Toy #{model_id}"),
                category: "Unknown".to_string(),
                franchise: "Unknown".to_string(),
                icon: String::new(),
                led_rgb: [255, 30, 30],
                warning: Some("Unrecognized Model ID".to_string()),
            },
        })
        .collect()
}

/// Spawn the embedded Base Revival background bridge (USB HID / Xbox `BaseService` +
/// `SkuRegistry` + Windows Named Pipe server) inside `Infinity: Online Revival` (`ior-app`),
/// returning a thread-safe `EmbeddedBridgeHandle` for live UI status and control.
#[cfg(windows)]
pub fn spawn_embedded_bridge<F>(
    pipe_name: String,
    initial_removal_mode: RemovalMode,
    on_log: F,
) -> EmbeddedBridgeHandle
where
    F: Fn(String) + Send + 'static,
{
    use std::sync::{mpsc, Arc, Mutex};
    use std::thread;
    use std::time::Duration;

    use crate::service::{BaseCommand, BaseService, BaseServiceConfig};

    let shared = Arc::new(Mutex::new(LiveBaseState {
        removal_mode: initial_removal_mode,
        ..Default::default()
    }));
    let (ctrl_tx, ctrl_rx) = mpsc::channel::<EmbeddedControl>();

    let handle = EmbeddedBridgeHandle {
        state: Arc::clone(&shared),
        ctrl_tx,
    };

    thread::spawn(move || {
        let registry = match SkuRegistry::load_embedded() {
            Ok(r) => r,
            Err(e) => {
                on_log(format!("[BASE] Failed to load SKU registry: {e}"));
                return;
            }
        };

        let mut pipe = match win_pipe::NamedPipeServer::create(&pipe_name) {
            Ok(p) => p,
            Err(e) => {
                on_log(format!("[BASE] Named Pipe server unavailable ({e})"));
                return;
            }
        };

        let mut removal_mode = initial_removal_mode;
        let mut leds_enabled = true;
        let mut led_brightness: u8 = 100;

        on_log(format!(
            "[BASE] Embedded Base Revival ready ({} toys, pipe={}, mode={removal_mode}).",
            registry.len(),
            pipe.pipe_name()
        ));

        let svc = BaseService::start_auto_detect(BaseServiceConfig::default());

        let sync_pad_ui = |svc: &BaseService, shared: &Arc<Mutex<LiveBaseState>>| {
            if let Ok(snap) = svc.snapshot() {
                if let Ok(mut g) = shared.lock() {
                    g.hex = build_ui_pad_toys(&snap.hex, &registry);
                    g.player1 = build_ui_pad_toys(&snap.player1, &registry);
                    g.player2 = build_ui_pad_toys(&snap.player2, &registry);
                }
            }
        };

        let apply_led = |svc: &BaseService,
                         shared: &Arc<Mutex<LiveBaseState>>,
                         pad: Pad,
                         raw_rgb: [u8; 3],
                         enabled: bool,
                         brightness: u8| {
            let [r, g, b] = scale_rgb(raw_rgb, enabled, brightness);
            let _ = svc.send_command(BaseCommand::SetLed { pad, r, g, b });
            if let Ok(mut st) = shared.lock() {
                match pad {
                    Pad::All => {
                        st.hex_led = [r, g, b];
                        st.p1_led = [r, g, b];
                        st.p2_led = [r, g, b];
                    }
                    Pad::Hex => st.hex_led = [r, g, b],
                    Pad::Player1 => st.p1_led = [r, g, b],
                    Pad::Player2 => st.p2_led = [r, g, b],
                }
            }
        };

        loop {
            // 0. Process UI control commands
            while let Ok(ctrl) = ctrl_rx.try_recv() {
                match ctrl {
                    EmbeddedControl::SetSettings {
                        removal_mode: rm,
                        leds_enabled: le,
                        led_brightness: lb,
                    } => {
                        removal_mode = rm;
                        leds_enabled = le;
                        led_brightness = lb;
                        apply_led(&svc, &shared, Pad::Hex, [0, 35, 90], leds_enabled, led_brightness);
                        apply_led(&svc, &shared, Pad::Player1, [0, 35, 90], leds_enabled, led_brightness);
                        apply_led(&svc, &shared, Pad::Player2, [0, 35, 90], leds_enabled, led_brightness);
                        on_log(format!(
                            "[BASE] Settings updated (mode={removal_mode}, leds={leds_enabled}, brightness={led_brightness}%)"
                        ));
                    }
                    EmbeddedControl::TestLeds => {
                        apply_led(&svc, &shared, Pad::Hex, [255, 190, 0], leds_enabled, led_brightness);
                        apply_led(&svc, &shared, Pad::Player1, [0, 140, 255], leds_enabled, led_brightness);
                        apply_led(&svc, &shared, Pad::Player2, [0, 220, 80], leds_enabled, led_brightness);
                        on_log("[BASE] LED test triggered (Hex=Gold, P1=Blue, P2=Green).".to_string());
                    }
                    EmbeddedControl::Rescan => {
                        let _ = svc.send_command(BaseCommand::RescanPresence);
                        sync_pad_ui(&svc, &shared);
                        on_log("[BASE] Presence rescan requested.".to_string());
                    }
                }
            }

            // 1. Accept Named Pipe client from DisneyInfinity3.exe
            if pipe.poll_accept() {
                on_log("[BASE] DisneyInfinity3.exe connected to Base Revival bridge.".to_string());
                if let Ok(mut st) = shared.lock() {
                    st.game_connected = true;
                }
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
                            pipe.send_line(&msg.to_wire_line());
                        }
                    }
                }
            }
            if let Ok(mut st) = shared.lock() {
                st.game_connected = pipe.is_client_connected();
            }

            // 2. Process feedback from DisneyInfinity3.exe
            for line in pipe.poll_lines() {
                if let Some(in_msg) = BridgeInMessage::parse_wire_line(&line) {
                    match in_msg {
                        BridgeInMessage::SetLed { pad, r, g, b } => {
                            apply_led(&svc, &shared, pad, [r, g, b], leds_enabled, led_brightness);
                        }
                        BridgeInMessage::FlashLed { pad, r, g, b } => {
                            let [sr, sg, sb] = scale_rgb([r, g, b], leds_enabled, led_brightness);
                            let _ = svc.send_command(BaseCommand::FlashLed {
                                pad,
                                on_ticks: 4,
                                off_ticks: 4,
                                count: 3,
                                r: sr,
                                g: sg,
                                b: sb,
                            });
                        }
                        BridgeInMessage::RequestResync => {
                            let _ = svc.send_command(BaseCommand::RescanPresence);
                        }
                        BridgeInMessage::Ack(ack) => {
                            on_log(format!("[BASE] Game {ack}"));
                        }
                    }
                }
            }

            // 3. Process hardware ToyEvents
            if let Ok(ev) = svc.events().recv_timeout(Duration::from_millis(25)) {
                match &ev {
                    ToyEvent::BaseConnected {
                        family,
                        description,
                    } => {
                        if let Ok(mut st) = shared.lock() {
                            st.connected = true;
                            st.family = format!("{family}");
                            st.description = description.clone();
                        }
                        apply_led(&svc, &shared, Pad::All, [0, 35, 90], leds_enabled, led_brightness);
                    }
                    ToyEvent::BaseDisconnected => {
                        if let Ok(mut st) = shared.lock() {
                            st.connected = false;
                            st.family = "None".to_string();
                            st.description = "No Disney Infinity Base connected".to_string();
                            st.hex.clear();
                            st.player1.clear();
                            st.player2.clear();
                            st.hex_led = [20, 35, 60];
                            st.p1_led = [20, 35, 60];
                            st.p2_led = [20, 35, 60];
                        }
                    }
                    _ => {}
                }

                let (out_msg, led) = translate_toy_event(&ev, &registry, removal_mode);
                if let Some((pad, rgb)) = led {
                    apply_led(&svc, &shared, pad, rgb, leds_enabled, led_brightness);
                }
                if let Some(msg) = out_msg {
                    let line = msg.to_wire_line();
                    if pipe.is_client_connected() {
                        pipe.send_line(&line);
                    }
                    match &msg {
                        BridgeOutMessage::BaseStatus { connected, family } => {
                            if *connected {
                                on_log(format!("[BASE] Physical base connected: {family}"));
                            } else {
                                on_log("[BASE] Physical base disconnected.".to_string());
                            }
                        }
                        BridgeOutMessage::AvatarPlaced { slot, sku, name } => {
                            on_log(format!("[BASE] P{} placed: {name} (SKU {sku})", slot + 1));
                        }
                        _ => {}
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
                            apply_led(&svc, &shared, pad, [0, 35, 90], leds_enabled, led_brightness);
                        }
                    }
                }
                sync_pad_ui(&svc, &shared);
            }
        }
    });

    handle
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_translate_and_wire_serialization() {
        let reg = SkuRegistry::load_embedded().unwrap();

        let ev = ToyEvent::TagPlaced {
            pad: Pad::Player1,
            tag_index: 0,
            uid: [0x04, 0x7F, 0x77, 0x7A, 0x8C, 0x3A, 0x80],
            model_id: 1_000_200,
        };
        let (msg, led) = translate_toy_event(&ev, &reg, RemovalMode::Seamless);
        let msg = msg.expect("expected AvatarPlaced");
        assert_eq!(msg.to_wire_line(), "AVATAR_PLACED 0 1000200 Anakin\n");
        assert_eq!(led, Some((Pad::Player1, [30, 144, 255])));

        let ev_ps = ToyEvent::TagPlaced {
            pad: Pad::Hex,
            tag_index: 2,
            uid: [0x04, 0x07, 0xF2, 0x7A, 0x8C, 0x3A, 0x81],
            model_id: 2_000_202,
        };
        let (ps_msg, _) = translate_toy_event(&ev_ps, &reg, RemovalMode::Seamless);
        assert_eq!(
            ps_msg.unwrap().to_wire_line(),
            "PLAYSET_PLACED 2000202 IGP_PLAYSET_TheCloneWars\n"
        );
    }

    #[test]
    fn test_parse_incoming_feedback_lines() {
        assert_eq!(
            BridgeInMessage::parse_wire_line("LED 2 30 144 255"),
            Some(BridgeInMessage::SetLed {
                pad: Pad::Player1,
                r: 30,
                g: 144,
                b: 255
            })
        );
        assert_eq!(
            BridgeInMessage::parse_wire_line("FLASH 1 255 140 0"),
            Some(BridgeInMessage::FlashLed {
                pad: Pad::Hex,
                r: 255,
                g: 140,
                b: 0
            })
        );
        assert_eq!(
            BridgeInMessage::parse_wire_line("RESYNC"),
            Some(BridgeInMessage::RequestResync)
        );
    }

    #[cfg(windows)]
    #[test]
    fn test_win_named_pipe_client_server_roundtrip() {
        use std::ffi::c_void;
        use std::ptr;

        #[link(name = "kernel32")]
        extern "system" {
            fn CreateFileW(
                file_name: *const u16,
                desired_access: u32,
                share_mode: u32,
                security_attributes: *mut c_void,
                creation_disposition: u32,
                flags_and_attributes: u32,
                template_file: *mut c_void,
            ) -> *mut c_void;
            fn ReadFile(
                h_file: *mut c_void,
                lp_buffer: *mut c_void,
                n_number_of_bytes_to_read: u32,
                lp_number_of_bytes_read: *mut u32,
                lp_overlapped: *mut c_void,
            ) -> i32;
            fn WriteFile(
                h_file: *mut c_void,
                lp_buffer: *const c_void,
                n_number_of_bytes_to_write: u32,
                lp_number_of_bytes_written: *mut u32,
                lp_overlapped: *mut c_void,
            ) -> i32;
            fn CloseHandle(h_object: *mut c_void) -> i32;
        }

        let pipe_name = r"\\.\pipe\IOR_BaseRevival_UnitTest";
        let mut server = win_pipe::NamedPipeServer::create(pipe_name).expect("create pipe");
        assert!(!server.poll_accept());

        let mut wide: Vec<u16> = pipe_name.encode_utf16().collect();
        wide.push(0);

        unsafe {
            let client = CreateFileW(
                wide.as_ptr(),
                0x8000_0000 | 0x4000_0000, // GENERIC_READ | GENERIC_WRITE
                0,
                ptr::null_mut(),
                3, // OPEN_EXISTING
                0,
                ptr::null_mut(),
            );
            assert_ne!(client, -1isize as *mut c_void, "client CreateFileW failed");

            assert!(server.poll_accept(), "server should accept client");
            assert!(server.send_line("AVATAR_PLACED 0 1000203 Ahsoka\n"));

            let mut buf = [0u8; 128];
            let mut n = 0u32;
            assert_ne!(
                ReadFile(client, buf.as_mut_ptr() as *mut c_void, buf.len() as u32, &mut n, ptr::null_mut()),
                0
            );
            let got = std::str::from_utf8(&buf[..n as usize]).unwrap();
            assert_eq!(got, "AVATAR_PLACED 0 1000203 Ahsoka\n");

            let fb = b"LED 2 30 144 255\n";
            let mut w = 0u32;
            assert_ne!(
                WriteFile(client, fb.as_ptr() as *const c_void, fb.len() as u32, &mut w, ptr::null_mut()),
                0
            );
            let lines = server.poll_lines();
            assert_eq!(lines, vec!["LED 2 30 144 255".to_string()]);

            CloseHandle(client);
        }
    }
}
