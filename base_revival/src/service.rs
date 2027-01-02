//! Production Base Service: hot-plug detection, automatic reconnect, command/response
//! correlation, LED control queue, and debounced `ToyEvent` delivery.
//!
//! Strictly read-only: only reads UID (0xB4) and Sector 0 Block 1 (0xA2).

use std::sync::mpsc::{self, Receiver, Sender, TryRecvError};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};

use crate::crypto::{decrypt_block1, extract_model_id};
use crate::protocol::{
    cmd_activate, cmd_fade_color, cmd_flash_color, cmd_get_presence, cmd_get_uid, cmd_read_block,
    cmd_set_color, parse_packet, parse_presence_payload, parse_read_block_payload,
    parse_uid_payload, BaseMessage, Pad, RawTagEvent, TagAction, PACKET_SIZE,
};
use crate::tracker::{BaseSnapshot, PadStateTracker, ToyEvent, ToyTag, DEFAULT_DEBOUNCE};
use crate::transport::{BaseTransport, TransportError};

/// Commands that upper layers (CLI, `ior-app`, Game Bridge) can send to `BaseService`.
#[derive(Debug, Clone)]
pub enum BaseCommand {
    SetLed {
        pad: Pad,
        r: u8,
        g: u8,
        b: u8,
    },
    FadeLed {
        pad: Pad,
        ticks: u8,
        count: u8,
        r: u8,
        g: u8,
        b: u8,
    },
    FlashLed {
        pad: Pad,
        on_ticks: u8,
        off_ticks: u8,
        count: u8,
        r: u8,
        g: u8,
        b: u8,
    },
    /// Force a fresh `0xA1` presence scan and reconcile tracker state.
    RescanPresence,
    /// Request an immediate snapshot of confirmed toys via a one-shot channel.
    GetSnapshot(Sender<BaseSnapshot>),
    Shutdown,
}

#[derive(Debug, Clone)]
pub struct BaseServiceConfig {
    pub debounce: Duration,
    pub reconnect_interval: Duration,
    pub read_poll_timeout: Duration,
    pub cmd_response_timeout: Duration,
    pub tag_read_retries: usize,
}

impl Default for BaseServiceConfig {
    fn default() -> Self {
        Self {
            debounce: DEFAULT_DEBOUNCE,
            reconnect_interval: Duration::from_millis(1000),
            read_poll_timeout: Duration::from_millis(40),
            cmd_response_timeout: Duration::from_millis(1200),
            tag_read_retries: 2,
        }
    }
}

/// Low-level protocol client wrapping any `BaseTransport` with sequence tracking
/// and unsolicited `0xAB` event buffering.
pub struct BaseClient {
    transport: Box<dyn BaseTransport>,
    seq: u8,
    buffered_events: Vec<RawTagEvent>,
    response_timeout: Duration,
}

impl BaseClient {
    pub fn new(transport: Box<dyn BaseTransport>, response_timeout: Duration) -> Self {
        Self {
            transport,
            seq: 1,
            buffered_events: Vec::new(),
            response_timeout,
        }
    }

    pub fn transport(&self) -> &dyn BaseTransport {
        &*self.transport
    }

    fn next_seq(&mut self) -> u8 {
        let s = self.seq;
        self.seq = self.seq.wrapping_add(1);
        if self.seq == 0 {
            self.seq = 1;
        }
        s
    }

    fn send_and_wait(
        &mut self,
        pkt: &[u8; PACKET_SIZE],
        expected_seq: u8,
    ) -> Result<Vec<u8>, TransportError> {
        self.transport.write_frame(pkt)?;
        let deadline = Instant::now() + self.response_timeout;

        while Instant::now() < deadline {
            match self.transport.read_frame(Duration::from_millis(100)) {
                Ok(raw) => match parse_packet(&raw) {
                    Ok(BaseMessage::Response { seq, payload }) if seq == expected_seq => {
                        return Ok(payload);
                    }
                    Ok(BaseMessage::Event(ev)) => {
                        self.buffered_events.push(ev);
                    }
                    Ok(BaseMessage::Response { .. }) | Err(_) => {}
                },
                Err(TransportError::Timeout) => continue,
                Err(e) => return Err(e),
            }
        }
        Err(TransportError::Timeout)
    }

    pub fn activate(&mut self) -> Result<Vec<u8>, TransportError> {
        let seq = self.next_seq();
        self.send_and_wait(&cmd_activate(seq), seq)
    }

    pub fn set_led(&mut self, pad: Pad, r: u8, g: u8, b: u8) -> Result<(), TransportError> {
        let seq = self.next_seq();
        let _ = self.send_and_wait(&cmd_set_color(seq, pad, r, g, b), seq)?;
        Ok(())
    }

    pub fn fade_led(
        &mut self,
        pad: Pad,
        ticks: u8,
        count: u8,
        r: u8,
        g: u8,
        b: u8,
    ) -> Result<(), TransportError> {
        let seq = self.next_seq();
        let _ = self.send_and_wait(&cmd_fade_color(seq, pad, ticks, count, r, g, b), seq)?;
        Ok(())
    }

    pub fn flash_led(
        &mut self,
        pad: Pad,
        on_ticks: u8,
        off_ticks: u8,
        count: u8,
        r: u8,
        g: u8,
        b: u8,
    ) -> Result<(), TransportError> {
        let seq = self.next_seq();
        let _ = self.send_and_wait(
            &cmd_flash_color(seq, pad, on_ticks, off_ticks, count, r, g, b),
            seq,
        )?;
        Ok(())
    }

    /// Read ONLY the 7-byte UID + encrypted Sector 0 Block 1 and decrypt the Model ID.
    /// Never reads progression sectors (1..4) and never writes to the tag.
    pub fn read_tag_id_only(
        &mut self,
        pad: Pad,
        tag_index: u8,
        retries: usize,
    ) -> Result<ToyTag, TransportError> {
        let mut last_err = TransportError::Io("Tag read failed".to_string());

        for attempt in 0..=retries {
            let seq_uid = self.next_seq();
            let uid_resp = match self.send_and_wait(&cmd_get_uid(seq_uid, tag_index), seq_uid) {
                Ok(r) => r,
                Err(TransportError::Disconnected) => return Err(TransportError::Disconnected),
                Err(e) => {
                    last_err = e;
                    if attempt < retries {
                        thread::sleep(Duration::from_millis(35));
                    }
                    continue;
                }
            };
            let uid = match parse_uid_payload(&uid_resp) {
                Ok(u) => u,
                Err(msg) => {
                    last_err = TransportError::Io(msg);
                    if attempt < retries {
                        thread::sleep(Duration::from_millis(35));
                    }
                    continue;
                }
            };

            let seq_blk = self.next_seq();
            let blk_resp =
                match self.send_and_wait(&cmd_read_block(seq_blk, tag_index, 0, 1), seq_blk) {
                    Ok(r) => r,
                    Err(TransportError::Disconnected) => return Err(TransportError::Disconnected),
                    Err(e) => {
                        last_err = e;
                        if attempt < retries {
                            thread::sleep(Duration::from_millis(35));
                        }
                        continue;
                    }
                };
            let enc_blk = match parse_read_block_payload(&blk_resp) {
                Ok(b) => b,
                Err(msg) => {
                    last_err = TransportError::Io(msg);
                    if attempt < retries {
                        thread::sleep(Duration::from_millis(35));
                    }
                    continue;
                }
            };

            let dec_blk = decrypt_block1(&uid, &enc_blk);
            let model_id = extract_model_id(&dec_blk);
            return Ok(ToyTag {
                pad,
                tag_index,
                uid,
                model_id,
            });
        }

        Err(last_err)
    }

    pub fn scan_presence(&mut self, retries: usize) -> Result<Vec<ToyTag>, TransportError> {
        let seq = self.next_seq();
        let resp = self.send_and_wait(&cmd_get_presence(seq), seq)?;
        let entries = parse_presence_payload(&resp);
        let mut tags = Vec::with_capacity(entries.len());
        for entry in entries {
            if let Ok(tag) = self.read_tag_id_only(entry.pad, entry.tag_index, retries) {
                tags.push(tag);
            }
        }
        Ok(tags)
    }

    pub fn drain_buffered_events(&mut self) -> Vec<RawTagEvent> {
        std::mem::take(&mut self.buffered_events)
    }

    pub fn poll_event(&mut self, timeout: Duration) -> Result<Option<RawTagEvent>, TransportError> {
        if !self.buffered_events.is_empty() {
            return Ok(Some(self.buffered_events.remove(0)));
        }
        match self.transport.read_frame(timeout) {
            Ok(raw) => match parse_packet(&raw) {
                Ok(BaseMessage::Event(ev)) => Ok(Some(ev)),
                _ => Ok(None),
            },
            Err(TransportError::Timeout) => Ok(None),
            Err(e) => Err(e),
        }
    }
}

/// Handle to a running background `BaseService` thread.
pub struct BaseService {
    cmd_tx: Sender<BaseCommand>,
    event_rx: Receiver<ToyEvent>,
    worker: Option<JoinHandle<()>>,
}

impl BaseService {
    /// Start a background `BaseService` using a custom transport factory (supports
    /// `WinHidTransport::open_first`, future Xbox 360/One factories, or `MockTransport`).
    pub fn start<F>(config: BaseServiceConfig, mut open_transport: F) -> Self
    where
        F: FnMut() -> Result<Box<dyn BaseTransport>, TransportError> + Send + 'static,
    {
        let (cmd_tx, cmd_rx) = mpsc::channel::<BaseCommand>();
        let (event_tx, event_rx) = mpsc::channel::<ToyEvent>();

        let worker = thread::spawn(move || {
            let mut tracker = PadStateTracker::new(config.debounce);
            let mut client: Option<BaseClient> = None;
            let mut next_connect_attempt = Instant::now();

            'main: loop {
                // 1. Drain any pending control commands (non-blocking).
                loop {
                    match cmd_rx.try_recv() {
                        Ok(BaseCommand::Shutdown) => break 'main,
                        Ok(BaseCommand::GetSnapshot(reply)) => {
                            let _ = reply.send(tracker.snapshot());
                        }
                        Ok(cmd) => {
                            if let Some(c) = client.as_mut() {
                                let res = match cmd {
                                    BaseCommand::SetLed { pad, r, g, b } => c.set_led(pad, r, g, b),
                                    BaseCommand::FadeLed {
                                        pad,
                                        ticks,
                                        count,
                                        r,
                                        g,
                                        b,
                                    } => c.fade_led(pad, ticks, count, r, g, b),
                                    BaseCommand::FlashLed {
                                        pad,
                                        on_ticks,
                                        off_ticks,
                                        count,
                                        r,
                                        g,
                                        b,
                                    } => c.flash_led(pad, on_ticks, off_ticks, count, r, g, b),
                                    BaseCommand::RescanPresence => {
                                        match c.scan_presence(config.tag_read_retries) {
                                            Ok(tags) => {
                                                for ev in tracker.reconcile_presence(tags) {
                                                    let _ = event_tx.send(ev);
                                                }
                                                Ok(())
                                            }
                                            Err(e) => Err(e),
                                        }
                                    }
                                    BaseCommand::GetSnapshot(_) | BaseCommand::Shutdown => Ok(()),
                                };
                                if matches!(
                                    res,
                                    Err(TransportError::Disconnected) | Err(TransportError::Io(_))
                                ) {
                                    client = None;
                                    let _ = event_tx.send(ToyEvent::BaseDisconnected);
                                    next_connect_attempt = Instant::now() + config.reconnect_interval;
                                }
                            }
                        }
                        Err(TryRecvError::Empty) => break,
                        Err(TryRecvError::Disconnected) => break 'main,
                    }
                }

                // 2. If disconnected, poll for hot-plug reconnection.
                if client.is_none() {
                    let now = Instant::now();
                    if now >= next_connect_attempt {
                        match open_transport() {
                            Ok(transport) => {
                                let family = transport.family();
                                let description = transport.description();
                                let mut c = BaseClient::new(transport, config.cmd_response_timeout);
                                if c.activate().is_ok() {
                                    let _ = event_tx.send(ToyEvent::BaseConnected {
                                        family,
                                        description,
                                    });
                                    if let Ok(tags) = c.scan_presence(config.tag_read_retries) {
                                        for ev in tracker.reconcile_presence(tags) {
                                            let _ = event_tx.send(ev);
                                        }
                                    }
                                    // Drop any pre-scan buffered events already captured by presence.
                                    let _ = c.drain_buffered_events();
                                    client = Some(c);
                                } else {
                                    next_connect_attempt = Instant::now() + config.reconnect_interval;
                                }
                            }
                            Err(_) => {
                                next_connect_attempt = Instant::now() + config.reconnect_interval;
                            }
                        }
                    } else {
                        thread::sleep(Duration::from_millis(50));
                    }
                    continue;
                }

                // 3. Connected: poll for raw hardware events and feed tracker.
                let mut disconnected = false;
                if let Some(c) = client.as_mut() {
                    match c.poll_event(config.read_poll_timeout) {
                        Ok(Some(raw_ev)) => {
                            let now = Instant::now();
                            match raw_ev.action {
                                TagAction::Placed => {
                                    match c.read_tag_id_only(
                                        raw_ev.pad,
                                        raw_ev.tag_index,
                                        config.tag_read_retries,
                                    ) {
                                        Ok(tag) => tracker.on_raw_placed(tag, now),
                                        Err(TransportError::Disconnected) => disconnected = true,
                                        Err(_) => {}
                                    }
                                }
                                TagAction::Removed => {
                                    tracker.on_raw_removed(raw_ev.tag_index, now);
                                }
                            }
                        }
                        Ok(None) => {}
                        Err(TransportError::Disconnected) | Err(TransportError::Io(_)) => {
                            disconnected = true;
                        }
                        Err(_) => {}
                    }
                }

                if disconnected {
                    client = None;
                    let _ = event_tx.send(ToyEvent::BaseDisconnected);
                    next_connect_attempt = Instant::now() + config.reconnect_interval;
                    continue;
                }

                // 4. Flush debounced events from the tracker.
                for ev in tracker.poll_events(Instant::now()) {
                    let _ = event_tx.send(ev);
                }
            }
        });

        Self {
            cmd_tx,
            event_rx,
            worker: Some(worker),
        }
    }

    /// Convenience constructor on Windows that auto-detects and hot-plugs any
    /// Universal USB HID Disney Infinity Base (`0x0E6F:0x0129`).
    #[cfg(windows)]
    pub fn start_universal_hid(config: BaseServiceConfig) -> Self {
        use crate::transport::hid_win::WinHidTransport;
        Self::start(config, || {
            WinHidTransport::open_first().map(|t| Box::new(t) as Box<dyn BaseTransport>)
        })
    }

    /// Auto-detect and hot-plug ANY supported Disney Infinity Base on Windows
    /// (PS3/PS4/Wii/Wii U Universal HID, Xbox 360 WinUSB, or Xbox One GIP/WinUSB).
    #[cfg(windows)]
    pub fn start_auto_detect(config: BaseServiceConfig) -> Self {
        Self::start(config, crate::transport::open_any_connected_base)
    }

    pub fn send_command(&self, cmd: BaseCommand) -> Result<(), String> {
        self.cmd_tx
            .send(cmd)
            .map_err(|_| "BaseService worker stopped".to_string())
    }

    pub fn events(&self) -> &Receiver<ToyEvent> {
        &self.event_rx
    }

    pub fn snapshot(&self) -> Result<BaseSnapshot, String> {
        let (tx, rx) = mpsc::channel();
        self.send_command(BaseCommand::GetSnapshot(tx))?;
        rx.recv_timeout(Duration::from_millis(500))
            .map_err(|_| "Timed out waiting for BaseSnapshot".to_string())
    }
}

impl Drop for BaseService {
    fn drop(&mut self) {
        let _ = self.cmd_tx.send(BaseCommand::Shutdown);
        if let Some(h) = self.worker.take() {
            let _ = h.join();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::transport::mock::MockTransport;
    use std::sync::{
        atomic::{AtomicUsize, Ordering},
        Arc, Mutex,
    };

    /// Wrapper around MockTransport that can simulate a mid-run USB disconnect.
    struct FlakyMockTransport {
        inner: MockTransport,
        fail_after_reads: usize,
        reads: usize,
    }

    impl BaseTransport for FlakyMockTransport {
        fn family(&self) -> crate::transport::BaseFamily {
            self.inner.family()
        }
        fn description(&self) -> String {
            self.inner.description()
        }
        fn write_frame(&mut self, frame: &[u8; PACKET_SIZE]) -> Result<(), TransportError> {
            self.inner.write_frame(frame)
        }
        fn read_frame(&mut self, timeout: Duration) -> Result<[u8; PACKET_SIZE], TransportError> {
            self.reads += 1;
            if self.reads > self.fail_after_reads {
                return Err(TransportError::Disconnected);
            }
            self.inner.read_frame(timeout)
        }
    }

    #[test]
    fn test_service_hotplug_disconnect_and_reconnect() {
        let attempt = Arc::new(AtomicUsize::new(0));
        let attempt_clone = Arc::clone(&attempt);
        let events_seen = Arc::new(Mutex::new(Vec::<ToyEvent>::new()));

        let cfg = BaseServiceConfig {
            debounce: Duration::from_millis(40),
            reconnect_interval: Duration::from_millis(60),
            read_poll_timeout: Duration::from_millis(15),
            cmd_response_timeout: Duration::from_millis(300),
            tag_read_retries: 1,
        };

        let svc = BaseService::start(cfg, move || {
            let n = attempt_clone.fetch_add(1, Ordering::SeqCst);
            if n == 0 {
                // First connection: Anakin on P1, then unplug after 8 reads.
                let mut m = MockTransport::new();
                m.place_toy(
                    Pad::Player1,
                    0,
                    [0x04, 0x7F, 0x77, 0x7A, 0x8C, 0x3A, 0x80],
                    1_000_200,
                );
                Ok(Box::new(FlakyMockTransport {
                    inner: m,
                    fail_after_reads: 8,
                    reads: 0,
                }))
            } else if n == 1 {
                // Briefly unplugged
                Err(TransportError::NotFound("unplugged".into()))
            } else {
                // Reconnected with Anakin still on P1 + Ahsoka newly added on P2!
                let mut m = MockTransport::new();
                m.place_toy(
                    Pad::Player1,
                    0,
                    [0x04, 0x7F, 0x77, 0x7A, 0x8C, 0x3A, 0x80],
                    1_000_200,
                );
                m.place_toy(
                    Pad::Player2,
                    1,
                    [0x04, 0xB5, 0x31, 0x93, 0xBA, 0x1B, 0x80],
                    1_000_203,
                );
                Ok(Box::new(m))
            }
        });

        let deadline = Instant::now() + Duration::from_secs(2);
        while Instant::now() < deadline {
            if let Ok(ev) = svc.events().recv_timeout(Duration::from_millis(50)) {
                let mut guard = events_seen.lock().unwrap();
                guard.push(ev);
                let has_reconnect_ahsoka = guard
                    .iter()
                    .any(|e| matches!(e, ToyEvent::TagPlaced { model_id: 1_000_203, .. }));
                if has_reconnect_ahsoka {
                    break;
                }
            }
        }

        let log = events_seen.lock().unwrap();
        assert!(
            log.iter().any(|e| matches!(e, ToyEvent::BaseConnected { .. })),
            "expected initial BaseConnected, got: {log:?}"
        );
        assert!(
            log.iter().any(|e| matches!(e, ToyEvent::TagPlaced { model_id: 1_000_200, .. })),
            "expected initial Anakin placement, got: {log:?}"
        );
        assert!(
            log.iter().any(|e| matches!(e, ToyEvent::BaseDisconnected)),
            "expected BaseDisconnected on unplug, got: {log:?}"
        );
        assert!(
            log.iter().any(|e| matches!(e, ToyEvent::TagPlaced { model_id: 1_000_203, .. })),
            "expected Ahsoka discovered after reconnect, got: {log:?}"
        );

        let snap = svc.snapshot().unwrap();
        assert_eq!(snap.player1.len(), 1);
        assert_eq!(snap.player2.len(), 1);
    }
}
