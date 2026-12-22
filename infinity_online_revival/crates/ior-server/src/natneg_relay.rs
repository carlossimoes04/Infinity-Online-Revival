use anyhow::Result;
use std::collections::{HashMap, VecDeque};
use std::net::{IpAddr, Ipv4Addr, SocketAddr};
use std::sync::atomic::{AtomicU16, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};
use tokio::net::UdpSocket;

/// GameSpy NATNeg v4 wire magic (verified in DisneyInfinity3.exe @ 0x0212294C).
pub const NN_MAGIC: [u8; 6] = [0xFD, 0xFC, 0x1E, 0x66, 0x6A, 0xB2];
pub const NN_VERSION: u8 = 0x04;

pub const NN_INIT: u8 = 0x00;
pub const NN_INITACK: u8 = 0x01;
pub const NN_CONNECT: u8 = 0x05;
pub const NN_CONNECT_ACK: u8 = 0x06;
pub const NN_CONNECT_PING: u8 = 0x07;
pub const NN_REPORT: u8 = 0x0D;
pub const NN_REPORT_ACK: u8 = 0x0E;

#[derive(Debug, Default, Clone)]
struct PeerSlot {
    game_addr: Option<SocketAddr>, // porttype == 0 (Quazal Net-Z socket)
    neg_addr: Option<SocketAddr>,  // porttype == 1/2/3 (NATNeg helper socket)
    connect_acked: bool,
}

#[derive(Debug)]
struct CookieState {
    use_relay: bool,
    relay_port: Option<u16>,
    relay_ip_override: Option<Ipv4Addr>,
    session_code: String,
    host_name: String,
    client_name: String,
    peers: [PeerSlot; 2], // [0] = Client, [1] = Host
    connected_sent: bool,
    created_at: Instant,
}

impl CookieState {
    fn new_ad_hoc() -> Self {
        Self {
            use_relay: false,
            relay_port: None,
            relay_ip_override: None,
            session_code: String::new(),
            host_name: "Host".to_string(),
            client_name: "Client".to_string(),
            peers: [PeerSlot::default(), PeerSlot::default()],
            connected_sent: false,
            created_at: Instant::now(),
        }
    }
}

#[derive(Clone)]
pub struct NatNegRelayHandle {
    pub natneg_port: u16,
    bind_host: String,
    public_ipv4: Ipv4Addr,
    relay_port_start: u16,
    relay_port_end: u16,
    relay_cursor: Arc<AtomicU16>,
    cookies: Arc<Mutex<HashMap<u32, CookieState>>>,
    events: Arc<Mutex<Vec<String>>>,
}

async fn bind_relay_socket(
    bind_host: &str,
    start: u16,
    end: u16,
    cursor: &AtomicU16,
) -> Result<UdpSocket> {
    if start > 0 && end >= start {
        let span = (end - start) as u32 + 1;
        let offset = cursor.fetch_add(1, Ordering::Relaxed) as u32 % span;
        for step in 0..span {
            let port = start + ((offset + step) % span) as u16;
            if let Ok(sock) = UdpSocket::bind((bind_host, port)).await {
                return Ok(sock);
            }
        }
    }
    Ok(UdpSocket::bind((bind_host, 0u16)).await?)
}

impl NatNegRelayHandle {
    fn push_event(&self, line: String) {
        let mut guard = self.events.lock().unwrap();
        let ts = chrono::Local::now().format("%H:%M:%S").to_string();
        guard.push(format!("[{}] {}", ts, line));
        if guard.len() > 200 {
            let excess = guard.len() - 200;
            guard.drain(0..excess);
        }
    }

    /// Registers a matchmaking cookie ahead of time.
    /// When `use_relay == true`, allocates a dedicated transparent UDP relay socket immediately
    /// from the configured relay port range (default 28100..=28200) and returns its bound UDP port.
    pub async fn register_cookie(
        &self,
        cookie: u32,
        use_relay: bool,
        relay_ip_override: Option<Ipv4Addr>,
        session_code: String,
        host_name: String,
        client_name: String,
    ) -> Result<Option<u16>> {
        let relay_port = if use_relay {
            let relay_sock = bind_relay_socket(
                self.bind_host.as_str(),
                self.relay_port_start,
                self.relay_port_end,
                &self.relay_cursor,
            )
            .await?;
            let port = relay_sock.local_addr()?.port();
            let events_clone = self.events.clone();
            let code_clone = session_code.clone();
            tokio::spawn(async move {
                run_udp_relay_pair(relay_sock, cookie, code_clone, events_clone).await;
            });
            self.push_event(format!(
                "RELAY -> Dedicated UDP tunnel opened on port :{} (room {}, cookie={})",
                port, session_code, cookie
            ));
            Some(port)
        } else {
            None
        };

        let mut map = self.cookies.lock().unwrap();
        // Clean stale negotiations older than 120s
        map.retain(|_, v| v.created_at.elapsed() < Duration::from_secs(120));
        map.insert(
            cookie,
            CookieState {
                use_relay,
                relay_port,
                relay_ip_override,
                session_code,
                host_name,
                client_name,
                peers: [PeerSlot::default(), PeerSlot::default()],
                connected_sent: false,
                created_at: Instant::now(),
            },
        );
        Ok(relay_port)
    }

    pub fn public_ipv4(&self) -> Ipv4Addr {
        self.public_ipv4
    }

    pub fn relay_port_range(&self) -> (u16, u16) {
        (self.relay_port_start, self.relay_port_end)
    }
}

pub struct RunningNatNeg {
    pub handle: NatNegRelayHandle,
    shutdown_tx: Option<tokio::sync::oneshot::Sender<()>>,
}

impl RunningNatNeg {
    pub fn stop(&mut self) {
        if let Some(tx) = self.shutdown_tx.take() {
            let _ = tx.send(());
        }
    }
}

pub fn resolve_ipv4_host(host: &str) -> Option<Ipv4Addr> {
    let trimmed = host.trim().trim_matches('[').trim_matches(']');
    if trimmed.is_empty() {
        return None;
    }
    if let Ok(ip) = trimmed.parse::<Ipv4Addr>() {
        if !ip.is_unspecified() {
            return Some(ip);
        }
    }
    if let Ok(addrs) = std::net::ToSocketAddrs::to_socket_addrs(&(trimmed, 0u16)) {
        for a in addrs {
            if let IpAddr::V4(v4) = a.ip() {
                if !v4.is_unspecified() {
                    return Some(v4);
                }
            }
        }
    }
    None
}

fn resolve_public_ipv4(host: &str) -> Ipv4Addr {
    resolve_ipv4_host(host).unwrap_or(Ipv4Addr::LOCALHOST)
}

fn pick_server_ipv4_for_peer(
    peer_addr: SocketAddr,
    configured_public: Ipv4Addr,
    override_ip: Option<Ipv4Addr>,
) -> Ipv4Addr {
    if peer_addr.ip().is_loopback() {
        return Ipv4Addr::LOCALHOST;
    }
    if !configured_public.is_loopback() && !configured_public.is_unspecified() {
        return configured_public;
    }
    if let Some(ov) = override_ip {
        if !ov.is_loopback() && !ov.is_unspecified() {
            return ov;
        }
    }
    configured_public
}

pub async fn start_natneg_server(
    bind_host: &str,
    preferred_port: u16,
    public_host: &str,
    relay_port_start: u16,
    relay_port_end: u16,
    events: Arc<Mutex<Vec<String>>>,
) -> Result<RunningNatNeg> {
    let sock = match UdpSocket::bind((bind_host, preferred_port)).await {
        Ok(s) => s,
        Err(_) => UdpSocket::bind((bind_host, 0u16)).await?,
    };
    let natneg_port = sock.local_addr()?.port();
    let sock = Arc::new(sock);

    let (r_start, r_end) = if relay_port_start > 0 && relay_port_end >= relay_port_start {
        (relay_port_start, relay_port_end)
    } else {
        (28100, 28200)
    };

    let handle = NatNegRelayHandle {
        natneg_port,
        bind_host: bind_host.to_string(),
        public_ipv4: resolve_public_ipv4(public_host),
        relay_port_start: r_start,
        relay_port_end: r_end,
        relay_cursor: Arc::new(AtomicU16::new(0)),
        cookies: Arc::new(Mutex::new(HashMap::new())),
        events,
    };

    handle.push_event(format!(
        "NATNEG -> GameSpy v4 UDP server active on port :{} (UDP Relay :{}-{})",
        natneg_port, r_start, r_end
    ));

    let (tx, mut rx) = tokio::sync::oneshot::channel::<()>();
    let h_loop = handle.clone();
    tokio::spawn(async move {
        let mut buf = [0u8; 2048];
        loop {
            tokio::select! {
                _ = &mut rx => {
                    break;
                }
                res = sock.recv_from(&mut buf) => {
                    match res {
                        Ok((n, src)) => {
                            handle_natneg_datagram(&sock, &h_loop, &buf[..n], src).await;
                        }
                        Err(_) => {
                            tokio::time::sleep(Duration::from_millis(10)).await;
                        }
                    }
                }
            }
        }
    });

    Ok(RunningNatNeg {
        handle,
        shutdown_tx: Some(tx),
    })
}

/// Builds a 21-byte (0x15) NN_INITACK packet.
/// DisneyInfinity3.exe @ 0x0190D035 strictly requires len >= 0x15!
fn build_init_ack(cookie: u32, porttype: u8, clientindex: u8) -> [u8; 21] {
    let mut pkt = [0u8; 21];
    pkt[0..6].copy_from_slice(&NN_MAGIC);
    pkt[6] = NN_VERSION;
    pkt[7] = NN_INITACK;
    pkt[8..12].copy_from_slice(&cookie.to_be_bytes());
    pkt[12] = porttype;
    pkt[13] = clientindex;
    pkt
}

/// Builds a 20-byte (0x14) NN_CONNECT packet.
/// Verified against DisneyInfinity3.exe @ 0x0190CE60 & 0x0190D090:
///   [12..16] = remote IPv4 (network byte order)
///   [16..18] = remote port (big-endian / network byte order)
///   [18]     = gotyourdata (0)
///   [19]     = finished (0 = FINISHED_NOERROR)
fn build_connect_pkt(cookie: u32, target_ip: Ipv4Addr, target_port: u16) -> [u8; 20] {
    let mut pkt = [0u8; 20];
    pkt[0..6].copy_from_slice(&NN_MAGIC);
    pkt[6] = NN_VERSION;
    pkt[7] = NN_CONNECT;
    pkt[8..12].copy_from_slice(&cookie.to_be_bytes());
    pkt[12..16].copy_from_slice(&target_ip.octets());
    pkt[16..18].copy_from_slice(&target_port.to_be_bytes());
    pkt[18] = 0x00;
    pkt[19] = 0x00;
    pkt
}

fn build_report_ack(cookie: u32) -> [u8; 21] {
    let mut pkt = [0u8; 21];
    pkt[0..6].copy_from_slice(&NN_MAGIC);
    pkt[6] = NN_VERSION;
    pkt[7] = NN_REPORT_ACK;
    pkt[8..12].copy_from_slice(&cookie.to_be_bytes());
    pkt
}

fn peer_ipv4(addr: SocketAddr) -> Ipv4Addr {
    match addr.ip() {
        IpAddr::V4(v4) => v4,
        IpAddr::V6(_) => Ipv4Addr::LOCALHOST,
    }
}

async fn handle_natneg_datagram(
    sock: &Arc<UdpSocket>,
    handle: &NatNegRelayHandle,
    pkt: &[u8],
    src: SocketAddr,
) {
    if pkt.len() < 12 || pkt[0..6] != NN_MAGIC {
        return;
    }
    let pkt_type = pkt[7];
    let cookie = u32::from_be_bytes([pkt[8], pkt[9], pkt[10], pkt[11]]);

    match pkt_type {
        NN_INIT => {
            if pkt.len() < 15 {
                return;
            }
            let porttype = pkt[12];
            let clientindex = pkt[13];
            if clientindex > 1 {
                return;
            }

            // Always reply NN_INITACK (21 bytes) to sender immediately
            let ack = build_init_ack(cookie, porttype, clientindex);
            let _ = sock.send_to(&ack, src).await;

            // Update state and check if both peers are ready for pairing
            let mut extra_ack_to_neg: Option<(SocketAddr, [u8; 21])> = None;
            let mut ready_pair: Option<(
                SocketAddr, // client neg_addr
                SocketAddr, // host neg_addr
                Ipv4Addr,   // target IP for client (host or relay)
                u16,        // target port for client
                Ipv4Addr,   // target IP for host (client or relay)
                u16,        // target port for host
                String,     // summary log
            )> = None;

            {
                let mut map = handle.cookies.lock().unwrap();
                let st = map.entry(cookie).or_insert_with(CookieState::new_ad_hoc);
                let peer = &mut st.peers[clientindex as usize];
                if porttype == 0 {
                    peer.game_addr = Some(src);
                    // Also mirror porttype=0 ACK to neg_addr if already known (NNThink polls negsock)
                    if let Some(neg) = peer.neg_addr {
                        extra_ack_to_neg = Some((neg, build_init_ack(cookie, 0, clientindex)));
                    }
                } else {
                    peer.neg_addr = Some(src);
                    // If porttype=0 arrived first, mirror its ACK to neg_addr too
                    if peer.game_addr.is_some() {
                        extra_ack_to_neg = Some((src, build_init_ack(cookie, 0, clientindex)));
                    }
                }

                if !st.connected_sent {
                    let c_game = st.peers[0].game_addr;
                    let c_neg = st.peers[0].neg_addr;
                    let h_game = st.peers[1].game_addr;
                    let h_neg = st.peers[1].neg_addr;

                    if let (Some(cg), Some(cn), Some(hg), Some(hn)) = (c_game, c_neg, h_game, h_neg) {
                        st.connected_sent = true;
                        let (c_tgt_ip, c_tgt_port, h_tgt_ip, h_tgt_port, mode_str) =
                            if st.use_relay {
                                if let Some(rport) = st.relay_port {
                                    let c_ip = pick_server_ipv4_for_peer(cn, handle.public_ipv4, st.relay_ip_override);
                                    let h_ip = pick_server_ipv4_for_peer(hn, handle.public_ipv4, st.relay_ip_override);
                                    (c_ip, rport, h_ip, rport, format!("Relay UDP :{}", rport))
                                } else {
                                    let c_ip = if hg.ip().is_loopback() && !cg.ip().is_loopback() {
                                        pick_server_ipv4_for_peer(cn, handle.public_ipv4, st.relay_ip_override)
                                    } else {
                                        peer_ipv4(hg)
                                    };
                                    let h_ip = if cg.ip().is_loopback() && !hg.ip().is_loopback() {
                                        pick_server_ipv4_for_peer(hn, handle.public_ipv4, st.relay_ip_override)
                                    } else {
                                        peer_ipv4(cg)
                                    };
                                    (c_ip, hg.port(), h_ip, cg.port(), "Direto P2P".to_string())
                                }
                            } else {
                                let c_ip = if hg.ip().is_loopback() && !cg.ip().is_loopback() {
                                    pick_server_ipv4_for_peer(cn, handle.public_ipv4, st.relay_ip_override)
                                } else {
                                    peer_ipv4(hg)
                                };
                                let h_ip = if cg.ip().is_loopback() && !hg.ip().is_loopback() {
                                    pick_server_ipv4_for_peer(hn, handle.public_ipv4, st.relay_ip_override)
                                } else {
                                    peer_ipv4(cg)
                                };
                                (c_ip, hg.port(), h_ip, cg.port(), "Direct P2P/LAN".to_string())
                            };

                        let room_tag = if st.session_code.is_empty() {
                            String::new()
                        } else {
                            format!("room {}, ", st.session_code)
                        };
                        let summary = format!(
                            "NATNEG -> Pair connected ({}{} <-> {}, cookie={}, mode={}, targets={} / {})",
                            room_tag,
                            st.host_name,
                            st.client_name,
                            cookie,
                            mode_str,
                            SocketAddr::from((h_tgt_ip, h_tgt_port)),
                            SocketAddr::from((c_tgt_ip, c_tgt_port))
                        );
                        ready_pair = Some((cn, hn, c_tgt_ip, c_tgt_port, h_tgt_ip, h_tgt_port, summary));
                    }
                }
            }

            if let Some((neg_addr, ack0)) = extra_ack_to_neg {
                let _ = sock.send_to(&ack0, neg_addr).await;
            }

            if let Some((c_neg, h_neg, c_ip, c_port, h_ip, h_port, summary)) = ready_pair {
                handle.push_event(summary);
                let pkt_for_client = build_connect_pkt(cookie, c_ip, c_port);
                let pkt_for_host = build_connect_pkt(cookie, h_ip, h_port);

                let _ = sock.send_to(&pkt_for_client, c_neg).await;
                let _ = sock.send_to(&pkt_for_host, h_neg).await;

                // Retry NN_CONNECT up to 6 times every 300ms until each peer sends NN_CONNECT_ACK
                let sock_retry = sock.clone();
                let cookies_retry = handle.cookies.clone();
                tokio::spawn(async move {
                    for _ in 0..6 {
                        tokio::time::sleep(Duration::from_millis(300)).await;
                        let (c_acked, h_acked) = {
                            let map = cookies_retry.lock().unwrap();
                            match map.get(&cookie) {
                                Some(st) => (st.peers[0].connect_acked, st.peers[1].connect_acked),
                                None => break,
                            }
                        };
                        if c_acked && h_acked {
                            break;
                        }
                        if !c_acked {
                            let _ = sock_retry.send_to(&pkt_for_client, c_neg).await;
                        }
                        if !h_acked {
                            let _ = sock_retry.send_to(&pkt_for_host, h_neg).await;
                        }
                    }
                });
            }
        }
        NN_CONNECT_ACK => {
            let mut map = handle.cookies.lock().unwrap();
            if let Some(st) = map.get_mut(&cookie) {
                if st.peers[0].neg_addr == Some(src) {
                    st.peers[0].connect_acked = true;
                }
                if st.peers[1].neg_addr == Some(src) {
                    st.peers[1].connect_acked = true;
                }
            }
            handle.push_event(format!(
                "NATNEG -> CONNECT_ACK received from {} (cookie={})",
                src, cookie
            ));
        }
        NN_REPORT => {
            let ack = build_report_ack(cookie);
            let _ = sock.send_to(&ack, src).await;
        }
        _ => {}
    }
}

/// Transparent bidirectional UDP relay for a Host <-> Client pair.
/// Forwards BOTH GameSpy NN_CONNECT_PING packets AND all subsequent Quazal Net-Z PRUDP gameplay packets,
/// working even when both players are behind Symmetric NAT / CGNAT with zero port forwarding!
async fn run_udp_relay_pair(
    sock: UdpSocket,
    cookie: u32,
    session_code: String,
    events: Arc<Mutex<Vec<String>>>,
) {
    let mut peer_a: Option<SocketAddr> = None;
    let mut peer_b: Option<SocketAddr> = None;
    let mut pending_from_a: VecDeque<Vec<u8>> = VecDeque::with_capacity(8);
    let mut packets_relayed: u64 = 0;
    let mut buf = [0u8; 4096];

    let push_ev = |line: String| {
        let mut guard = events.lock().unwrap();
        let ts = chrono::Local::now().format("%H:%M:%S").to_string();
        guard.push(format!("[{}] {}", ts, line));
        if guard.len() > 200 {
            let excess = guard.len() - 200;
            guard.drain(0..excess);
        }
    };

    loop {
        // Expire idle relay after 25 minutes without any game traffic
        let recv_res = tokio::time::timeout(Duration::from_secs(1500), sock.recv_from(&mut buf)).await;
        let Ok(Ok((n, src))) = recv_res else {
            push_ev(format!(
                "RELAY -> Tunnel closed due to inactivity (room {}, cookie={}, packets={})",
                session_code, cookie, packets_relayed
            ));
            break;
        };

        if peer_a.is_none() {
            peer_a = Some(src);
            if pending_from_a.len() < 8 {
                pending_from_a.push_back(buf[..n].to_vec());
            }
            push_ev(format!(
                "RELAY -> 1st player connected to tunnel: {} (cookie={})",
                src, cookie
            ));
            continue;
        }

        if peer_a == Some(src) {
            if let Some(b) = peer_b {
                let _ = sock.send_to(&buf[..n], b).await;
                packets_relayed += 1;
            } else if pending_from_a.len() < 8 {
                pending_from_a.push_back(buf[..n].to_vec());
            }
            continue;
        }

        if peer_b.is_none() {
            peer_b = Some(src);
            push_ev(format!(
                "RELAY -> 2nd player connected to tunnel: {} <-> {} (cookie={}) — Net-Z traffic active!",
                peer_a.unwrap(),
                src,
                cookie
            ));
            // Flush early pings from Peer A to Peer B immediately
            while let Some(early) = pending_from_a.pop_front() {
                let _ = sock.send_to(&early, src).await;
                packets_relayed += 1;
            }
            if let Some(a) = peer_a {
                let _ = sock.send_to(&buf[..n], a).await;
                packets_relayed += 1;
            }
            continue;
        }

        if peer_b == Some(src) {
            if let Some(a) = peer_a {
                let _ = sock.send_to(&buf[..n], a).await;
                packets_relayed += 1;
            }
        }
    }
}
