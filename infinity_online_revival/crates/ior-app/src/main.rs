#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

use anyhow::{anyhow, Result};
use axum::{
    body::Bytes,
    extract::State as AxumState,
    http::{HeaderMap, Method, StatusCode, Uri},
    response::{IntoResponse, Response},
    Router,
};
use ior_server::db::{AuthSession, FriendRecord, SessionRoom, ToyBoxRecord, UserAccount};
use ior_server::{start_embedded_server, RunningServer};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use sha2::{Digest, Sha256};
use std::collections::HashMap;
use std::ffi::OsStr;
use std::net::Ipv4Addr;
use std::os::windows::ffi::OsStrExt;
use std::path::{Path, PathBuf};
use std::process::{Child, Command};
use std::sync::{Arc, Mutex};
use std::time::Duration;
use tauri::State;
use tokio::net::TcpListener;

#[repr(C)]
struct ShellExecuteInfoW {
    cb_size: u32,
    f_mask: u32,
    hwnd: isize,
    lp_verb: *const u16,
    lp_file: *const u16,
    lp_parameters: *const u16,
    lp_directory: *const u16,
    n_show: i32,
    h_inst_app: isize,
    lp_id_list: *mut core::ffi::c_void,
    lp_class: *const u16,
    hkey_class: isize,
    dw_hot_key: u32,
    h_icon_or_monitor: isize,
    h_process: isize,
}

#[link(name = "shell32")]
extern "system" {
    fn ShellExecuteExW(p_exec_info: *mut ShellExecuteInfoW) -> i32;
}

#[link(name = "kernel32")]
extern "system" {
    fn WaitForSingleObject(h_handle: isize, dw_milliseconds: u32) -> u32;
    fn GetProcessId(h_process: isize) -> u32;
    fn CloseHandle(h_object: isize) -> i32;
}

#[link(name = "user32")]
extern "system" {
    fn GetSystemMetrics(n_index: i32) -> i32;
}

#[repr(C)]
#[derive(Clone, Copy)]
struct MibIpAddrRow {
    dw_addr: u32,
    dw_index: u32,
    dw_mask: u32,
    dw_bcast_addr: u32,
    dw_reasm_size: u32,
    unused1: u16,
    w_type: u16,
}

#[link(name = "iphlpapi")]
extern "system" {
    fn GetIpAddrTable(p_ip_addr_table: *mut u8, pdw_size: *mut u32, b_order: i32) -> u32;
}

#[derive(Clone, Serialize)]
struct ShareEndpoint {
    label: String,
    ip: String,
    url: String,
}

fn classify_ipv4_label(ip: Ipv4Addr) -> (&'static str, u8) {
    let o = ip.octets();
    if o[0] == 26 {
        ("Radmin VPN", 0)
    } else if o[0] == 100 && (64..=127).contains(&o[1]) {
        ("Tailscale VPN", 1)
    } else if o[0] == 192 && o[1] == 168 {
        ("LAN / Wi-Fi", 2)
    } else if o[0] == 10 || (o[0] == 172 && (16..=31).contains(&o[1])) {
        ("LAN / ZeroTier / VPN", 3)
    } else {
        ("Network / Public", 4)
    }
}

fn detect_shareable_endpoints(port: u16, public_host: &str) -> Vec<ShareEndpoint> {
    let mut found: Vec<(u8, ShareEndpoint)> = Vec::new();
    let mut seen: Vec<String> = Vec::new();

    let pub_trimmed = public_host.trim();
    if !pub_trimmed.is_empty() && pub_trimmed != "127.0.0.1" && !pub_trimmed.eq_ignore_ascii_case("localhost") {
        let url = if pub_trimmed.starts_with("http://") || pub_trimmed.starts_with("https://") {
            pub_trimmed.trim_end_matches('/').to_string()
        } else {
            format!("http://{}:{}", pub_trimmed, port)
        };
        seen.push(pub_trimmed.to_string());
        found.push((
            0,
            ShareEndpoint {
                label: "Public IP / Domain".to_string(),
                ip: pub_trimmed.to_string(),
                url,
            },
        ));
    }

    let mut size: u32 = 0;
    unsafe {
        GetIpAddrTable(std::ptr::null_mut(), &mut size, 1);
    }
    if size >= 4 && size <= 1024 * 1024 {
        let mut buf = vec![0u8; size as usize];
        let rc = unsafe { GetIpAddrTable(buf.as_mut_ptr(), &mut size, 1) };
        if rc == 0 {
            let count = u32::from_ne_bytes([buf[0], buf[1], buf[2], buf[3]]) as usize;
            let row_size = std::mem::size_of::<MibIpAddrRow>();
            let max_rows = (buf.len().saturating_sub(4)) / row_size;
            for i in 0..count.min(max_rows) {
                let row = unsafe {
                    std::ptr::read_unaligned(buf.as_ptr().add(4 + i * row_size) as *const MibIpAddrRow)
                };
                // Skip disconnected (0x0040) or deleted (0x0080) addresses
                if (row.w_type & 0x00C0) != 0 {
                    continue;
                }
                let ip = Ipv4Addr::from(row.dw_addr.to_ne_bytes());
                let o = ip.octets();
                if ip.is_loopback() || ip.is_unspecified() || (o[0] == 169 && o[1] == 254) {
                    continue;
                }
                let ip_str = ip.to_string();
                if seen.contains(&ip_str) {
                    continue;
                }
                seen.push(ip_str.clone());
                let (label, prio) = classify_ipv4_label(ip);
                found.push((
                    prio + 1,
                    ShareEndpoint {
                        label: label.to_string(),
                        ip: ip_str.clone(),
                        url: format!("http://{}:{}", ip_str, port),
                    },
                ));
            }
        }
    }

    found.sort_by_key(|(prio, _)| *prio);
    found.into_iter().map(|(_, ep)| ep).collect()
}

fn to_wide_null(s: &OsStr) -> Vec<u16> {
    s.encode_wide().chain(std::iter::once(0)).collect()
}

fn solo_slot_rect(slot: u32) -> (i32, i32, i32, i32) {
    const SM_CXSCREEN: i32 = 0;
    const SM_CYSCREEN: i32 = 1;
    let scr_w = unsafe { GetSystemMetrics(SM_CXSCREEN) }.max(1280);
    let scr_h = unsafe { GetSystemMetrics(SM_CYSCREEN) }.max(720);
    let margin_bottom = 64;
    let half_w = (scr_w / 2).clamp(640, 1280);
    let avail_h = (scr_h - margin_bottom - 32).max(480);
    let win_h = ((half_w * 9) / 16).clamp(480, avail_h);
    let win_y = ((scr_h - margin_bottom - win_h) / 2).max(16);
    if slot <= 1 {
        (0, win_y, half_w, win_h)
    } else {
        ((scr_w - half_w).max(0), win_y, half_w, win_h)
    }
}

fn borderless_rect() -> (i32, i32, i32, i32) {
    const SM_CXSCREEN: i32 = 0;
    const SM_CYSCREEN: i32 = 1;
    let scr_w = unsafe { GetSystemMetrics(SM_CXSCREEN) }.max(1280);
    let scr_h = unsafe { GetSystemMetrics(SM_CYSCREEN) }.max(720);
    (0, 0, scr_w, scr_h)
}

fn centered_window_rect() -> (i32, i32, i32, i32) {
    const SM_CXSCREEN: i32 = 0;
    const SM_CYSCREEN: i32 = 1;
    let scr_w = unsafe { GetSystemMetrics(SM_CXSCREEN) }.max(1280);
    let scr_h = unsafe { GetSystemMetrics(SM_CYSCREEN) }.max(720);
    let win_w = ((scr_w * 4) / 5).clamp(1024, 1600);
    let win_h = ((win_w * 9) / 16).min(scr_h - 80).max(576);
    let win_x = ((scr_w - win_w) / 2).max(0);
    let win_y = ((scr_h - win_h) / 2).max(0);
    (win_x, win_y, win_w, win_h)
}

fn default_display_mode() -> String {
    "borderless".to_string()
}

fn launch_elevated_win32(exe_path: &Path, work_dir: &Path) -> Result<(isize, u32)> {
    const SEE_MASK_NOCLOSEPROCESS: u32 = 0x0000_0040;
    const SW_SHOWNORMAL: i32 = 1;
    let verb = to_wide_null(OsStr::new("runas"));
    let file = to_wide_null(exe_path.as_os_str());
    let dir = to_wide_null(work_dir.as_os_str());

    let mut sei = ShellExecuteInfoW {
        cb_size: std::mem::size_of::<ShellExecuteInfoW>() as u32,
        f_mask: SEE_MASK_NOCLOSEPROCESS,
        hwnd: 0,
        lp_verb: verb.as_ptr(),
        lp_file: file.as_ptr(),
        lp_parameters: std::ptr::null(),
        lp_directory: dir.as_ptr(),
        n_show: SW_SHOWNORMAL,
        h_inst_app: 0,
        lp_id_list: std::ptr::null_mut(),
        lp_class: std::ptr::null(),
        hkey_class: 0,
        dw_hot_key: 0,
        h_icon_or_monitor: 0,
        h_process: 0,
    };

    let ok = unsafe { ShellExecuteExW(&mut sei) };
    if ok == 0 {
        return Err(anyhow!("Launch canceled or denied at the Administrator (UAC) prompt."));
    }
    let pid = if sei.h_process != 0 {
        unsafe { GetProcessId(sei.h_process) }
    } else {
        0
    };
    Ok((sei.h_process, pid))
}

enum TrackedGame {
    Normal(Child),
    Elevated { handle: isize, pid: u32 },
}

impl Drop for TrackedGame {
    fn drop(&mut self) {
        if let TrackedGame::Elevated { handle, .. } = self {
            if *handle != 0 {
                unsafe { CloseHandle(*handle) };
                *handle = 0;
            }
        }
    }
}

impl TrackedGame {
    fn running_pid(&mut self) -> Option<u32> {
        match self {
            TrackedGame::Normal(child) => match child.try_wait() {
                Ok(None) => Some(child.id()),
                _ => None,
            },
            TrackedGame::Elevated { handle, pid } => {
                if *handle != 0 {
                    const WAIT_TIMEOUT: u32 = 0x0000_0102;
                    let st = unsafe { WaitForSingleObject(*handle, 0) };
                    if st == WAIT_TIMEOUT {
                        Some(*pid)
                    } else {
                        None
                    }
                } else {
                    None
                }
            }
        }
    }
}

struct TrackedInstance {
    slot: u32,
    username: String,
    display_name: String,
    game: TrackedGame,
}

#[derive(Clone, Serialize)]
struct RunningInstanceInfo {
    slot: u32,
    pid: u32,
    username: String,
    display_name: String,
}

// Embed our launcher-gated, 100% dynamic-AOB x86 proxy DLL right into the desktop binary
// so users only need a single executable to install/play/restore!
const EMBEDDED_PROXY_DLL: &[u8] = include_bytes!("../../../../build/bink2w32.dll");

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct AppConfig {
    pub game_dir: String,
    pub server_mode: String, // "local" | "remote"
    pub local_port: u16,
    pub allow_lan: bool,
    #[serde(default)]
    pub public_host: String,
    pub remote_url: String,
    pub auto_login: bool,
    pub debug_console: bool,
    #[serde(default)]
    pub unlock_all_toys: bool,
    #[serde(default)]
    pub playset_multiplayer: bool,
    #[serde(default = "default_display_mode")]
    pub display_mode: String, // "borderless" | "windowed" | "fullscreen"
    pub active_username: String,
}

impl Default for AppConfig {
    fn default() -> Self {
        Self {
            game_dir: detect_game_dir().unwrap_or_default(),
            server_mode: "local".to_string(),
            local_port: 28080,
            allow_lan: false,
            public_host: String::new(),
            remote_url: "https://revival.example.com".to_string(),
            auto_login: true,
            debug_console: false,
            unlock_all_toys: false,
            playset_multiplayer: false,
            display_mode: default_display_mode(),
            active_username: "Player1".to_string(),
        }
    }
}

struct RemoteBridgeHandle {
    addr: std::net::SocketAddr,
    remote_host: String,
    remote_natneg_port: u16,
    relay_port_range: (u16, u16),
    shutdown_tx: Option<tokio::sync::oneshot::Sender<()>>,
    events: Arc<Mutex<Vec<String>>>,
}

impl RemoteBridgeHandle {
    fn stop(&mut self) {
        if let Some(tx) = self.shutdown_tx.take() {
            let _ = tx.send(());
        }
    }
}

enum ActiveBackend {
    None,
    Local(RunningServer),
    Remote(RemoteBridgeHandle),
}

struct LauncherState {
    data_dir: PathBuf,
    config: Mutex<AppConfig>,
    backend: Mutex<ActiveBackend>,
    active_session: Mutex<Option<AuthSession>>,
    game_instances: Mutex<HashMap<u32, TrackedInstance>>,
    http_client: reqwest::Client,
    app_logs: Arc<Mutex<Vec<String>>>,
    #[cfg(windows)]
    base_bridge: base_revival::ipc::EmbeddedBridgeHandle,
    artwork_cache: Mutex<base_revival::artwork::ArtworkCache>,
}

impl LauncherState {
    fn log(&self, msg: impl Into<String>) {
        let mut g = self.app_logs.lock().unwrap();
        let ts = chrono::Local::now().format("%H:%M:%S");
        g.push(format!("[{}] {}", ts, msg.into()));
        if g.len() > 250 {
            let excess = g.len() - 250;
            g.drain(0..excess);
        }
    }

    fn config_path(&self) -> PathBuf {
        self.data_dir.join("config.json")
    }

    fn save_config(&self, cfg: &AppConfig) -> Result<()> {
        std::fs::create_dir_all(&self.data_dir)?;
        let json = serde_json::to_string_pretty(cfg)?;
        std::fs::write(self.config_path(), json)?;
        Ok(())
    }

    fn current_port(&self) -> Option<u16> {
        let b = self.backend.lock().unwrap();
        match &*b {
            ActiveBackend::Local(s) => Some(s.addr.port()),
            ActiveBackend::Remote(r) => Some(r.addr.port()),
            ActiveBackend::None => None,
        }
    }

    fn current_natneg_target(&self) -> (String, u16) {
        let b = self.backend.lock().unwrap();
        match &*b {
            ActiveBackend::Local(s) => ("127.0.0.1".to_string(), s.natneg_port),
            ActiveBackend::Remote(r) => (r.remote_host.clone(), r.remote_natneg_port),
            ActiveBackend::None => ("127.0.0.1".to_string(), 28081),
        }
    }

    fn current_natneg_port(&self) -> Option<u16> {
        let b = self.backend.lock().unwrap();
        match &*b {
            ActiveBackend::Local(s) => Some(s.natneg_port),
            ActiveBackend::Remote(r) => Some(r.remote_natneg_port),
            ActiveBackend::None => None,
        }
    }

    fn current_relay_range(&self) -> (u16, u16) {
        let b = self.backend.lock().unwrap();
        match &*b {
            ActiveBackend::Local(s) => s.relay_port_range,
            ActiveBackend::Remote(r) => r.relay_port_range,
            ActiveBackend::None => (28100, 28200),
        }
    }

    fn is_remote_mode(&self) -> bool {
        self.config.lock().unwrap().server_mode == "remote"
    }

    fn bridge_base_url(&self) -> Result<String> {
        let port = self
            .current_port()
            .ok_or_else(|| anyhow!("Server/bridge is offline. Check Options & Proxy."))?;
        Ok(format!("http://127.0.0.1:{}", port))
    }

    fn with_local_db<T>(&self, f: impl FnOnce(&ior_server::db::Database) -> Result<T>) -> Result<T> {
        let b = self.backend.lock().unwrap();
        if let ActiveBackend::Local(srv) = &*b {
            return f(&srv.state.db);
        }
        drop(b);
        let db = ior_server::db::Database::open(&self.data_dir)?;
        f(&db)
    }

    fn running_instances(&self) -> Vec<RunningInstanceInfo> {
        let mut guard = self.game_instances.lock().unwrap();
        let mut alive = Vec::new();
        let mut dead_slots = Vec::new();
        for (&slot, inst) in guard.iter_mut() {
            if let Some(pid) = inst.game.running_pid() {
                alive.push(RunningInstanceInfo {
                    slot: inst.slot,
                    pid,
                    username: inst.username.clone(),
                    display_name: inst.display_name.clone(),
                });
            } else {
                dead_slots.push(slot);
            }
        }
        for s in dead_slots {
            guard.remove(&s);
        }
        alive.sort_by_key(|x| x.slot);
        alive
    }
}

fn parse_host_and_port_from_url(url: &str) -> (String, u16) {
    let trimmed = url.trim();
    let default_port = if trimmed.to_ascii_lowercase().starts_with("https://") {
        443u16
    } else {
        80u16
    };
    let rest = trimmed
        .strip_prefix("https://")
        .or_else(|| trimmed.strip_prefix("http://"))
        .unwrap_or(trimmed);
    let authority = rest.split('/').next().unwrap_or("127.0.0.1");
    if let Some((h, p_str)) = authority.rsplit_once(':') {
        if let Ok(p) = p_str.parse::<u16>() {
            return (h.trim().to_string(), p);
        }
    }
    (authority.trim().to_string(), default_port)
}

fn sha256_bytes(bytes: &[u8]) -> String {
    let mut h = Sha256::new();
    h.update(bytes);
    hex::encode(h.finalize())
}

fn detect_game_dir() -> Option<String> {
    let mut candidates: Vec<PathBuf> = Vec::new();
    if let Ok(exe) = std::env::current_exe() {
        for anc in exe.ancestors().take(6) {
            candidates.push(anc.to_path_buf());
        }
    }
    if let Ok(cwd) = std::env::current_dir() {
        for anc in cwd.ancestors().take(5) {
            candidates.push(anc.to_path_buf());
        }
    }
    candidates.extend([
        PathBuf::from(r"C:\Program Files (x86)\Steam\steamapps\common\Disney Infinity 3.0"),
        PathBuf::from(r"D:\SteamLibrary\steamapps\common\Disney Infinity 3.0"),
        PathBuf::from(r"E:\SteamLibrary\steamapps\common\Disney Infinity 3.0"),
        PathBuf::from(r"F:\Disney Infinity - Gold Collection\Disney Infinity 3.0"),
    ]);

    for dir in candidates {
        if dir.join("DisneyInfinity3.exe").exists() {
            return Some(dir.to_string_lossy().to_string());
        }
    }
    None
}

fn compute_modpack_hash(game_dir: &Path) -> String {
    let mut h = Sha256::new();
    let exe = game_dir.join("DisneyInfinity3.exe");
    if let Ok(meta) = std::fs::metadata(&exe) {
        h.update(meta.len().to_le_bytes());
    }
    let vr = game_dir.join("assets").join("virtualreaderpc_data.lua");
    if let Ok(bytes) = std::fs::read(&vr) {
        h.update(&bytes);
    }
    let pres = game_dir.join("assets").join("presentation");
    if let Ok(rd) = std::fs::read_dir(&pres) {
        let mut names: Vec<String> = rd
            .flatten()
            .filter_map(|e| e.file_name().into_string().ok())
            .collect();
        names.sort();
        for n in names {
            h.update(n.as_bytes());
        }
    }
    let full = hex::encode(h.finalize());
    full[..12].to_uppercase()
}

#[derive(Serialize)]
struct DllStatus {
    state: String, // "installed" | "outdated" | "not_installed" | "missing_game"
    has_backup: bool,
    message: String,
}

fn inspect_dll_status(game_dir: &str) -> DllStatus {
    let dir = Path::new(game_dir);
    if game_dir.trim().is_empty() || !dir.join("DisneyInfinity3.exe").exists() {
        return DllStatus {
            state: "missing_game".to_string(),
            has_backup: false,
            message: "Game folder not found (select the folder containing DisneyInfinity3.exe).".to_string(),
        };
    }

    let dll_path = dir.join("bink2w32.dll");
    let orig_path = dir.join("bink2w32_orig.dll");
    let has_backup = orig_path.exists();
    let embedded_hash = sha256_bytes(EMBEDDED_PROXY_DLL);

    if let Ok(cur_bytes) = std::fs::read(&dll_path) {
        let cur_hash = sha256_bytes(&cur_bytes);
        if cur_hash == embedded_hash && has_backup {
            return DllStatus {
                state: "installed".to_string(),
                has_backup: true,
                message: "Proxy DLL installed (conditional mode: launching outside this app stays 100% vanilla offline).".to_string(),
            };
        }
        if has_backup {
            return DllStatus {
                state: "outdated".to_string(),
                has_backup: true,
                message: "Proxy DLL outdated — click Update DLL.".to_string(),
            };
        }
    }

    DllStatus {
        state: "not_installed".to_string(),
        has_backup,
        message: "Game is in its original state (the app auto-installs the Proxy DLL with a safe backup).".to_string(),
    }
}

fn do_install_dll(game_dir: &str) -> Result<DllStatus> {
    let dir = Path::new(game_dir);
    if !dir.join("DisneyInfinity3.exe").exists() {
        return Err(anyhow!("DisneyInfinity3.exe not found in '{}'", game_dir));
    }
    let dll_path = dir.join("bink2w32.dll");
    let orig_path = dir.join("bink2w32_orig.dll");

    if !orig_path.exists() {
        if !dll_path.exists() {
            return Err(anyhow!("Original bink2w32.dll not found in the game folder."));
        }
        std::fs::copy(&dll_path, &orig_path)?;
    }

    std::fs::write(&dll_path, EMBEDDED_PROXY_DLL)?;
    Ok(inspect_dll_status(game_dir))
}

fn do_uninstall_dll(game_dir: &str) -> Result<DllStatus> {
    let dir = Path::new(game_dir);
    let dll_path = dir.join("bink2w32.dll");
    let orig_path = dir.join("bink2w32_orig.dll");
    if !orig_path.exists() {
        return Err(anyhow!("Backup bink2w32_orig.dll not found (game is already restored)."));
    }
    std::fs::copy(&orig_path, &dll_path)?;
    std::fs::remove_file(&orig_path)?;
    Ok(inspect_dll_status(game_dir))
}

// ---------------------------------------------------------------------------
// Remote HTTPS Reverse-Proxy Bridge (for connecting to a public/friend server)
// ---------------------------------------------------------------------------

#[derive(Clone)]
struct RemoteProxyState {
    remote_base: String,
    local_base: String,
    client: reqwest::Client,
    events: Arc<Mutex<Vec<String>>>,
}

async fn start_remote_bridge(remote_url: &str, local_port: u16) -> Result<RemoteBridgeHandle> {
    let listener = TcpListener::bind(("127.0.0.1", local_port)).await?;
    let addr = listener.local_addr()?;
    let local_base = format!("http://127.0.0.1:{}", addr.port());
    let remote_base = remote_url.trim_end_matches('/').to_string();
    let (remote_host, remote_http_port) = parse_host_and_port_from_url(&remote_base);

    let client = reqwest::Client::builder()
        .timeout(Duration::from_secs(15))
        .build()?;

    // Discover remote server's NATNeg/Relay UDP ports via /api/v1/health (fallback: 28081 / 28100-28200)
    let mut remote_natneg_port = if remote_http_port == 80 || remote_http_port == 443 {
        28081u16
    } else {
        remote_http_port.saturating_add(1)
    };
    let mut relay_port_range = (28100u16, 28200u16);
    if let Ok(resp) = client
        .get(format!("{}/api/v1/health", remote_base))
        .timeout(Duration::from_secs(3))
        .send()
        .await
    {
        if let Ok(v) = resp.json::<Value>().await {
            if let Some(p) = v.get("natneg_port").and_then(|x| x.as_u64()) {
                if p > 0 && p <= 65535 {
                    remote_natneg_port = p as u16;
                }
            }
            if let Some(arr) = v.get("relay_port_range").and_then(|x| x.as_array()) {
                if arr.len() == 2 {
                    if let (Some(a), Some(b)) = (arr[0].as_u64(), arr[1].as_u64()) {
                        if a > 0 && b >= a && b <= 65535 {
                            relay_port_range = (a as u16, b as u16);
                        }
                    }
                }
            }
        }
    }

    let events = Arc::new(Mutex::new(vec![format!(
        "[{}] Remote bridge active: {} -> {} (NATNeg/Relay {}:{})",
        chrono::Local::now().format("%H:%M:%S"),
        local_base,
        remote_base,
        remote_host,
        remote_natneg_port
    )]));

    let state = RemoteProxyState {
        remote_base: remote_base.clone(),
        local_base,
        client,
        events: events.clone(),
    };

    let router = Router::new()
        .fallback(remote_proxy_handler)
        .with_state(state);

    let (tx, rx) = tokio::sync::oneshot::channel::<()>();
    tokio::spawn(async move {
        let _ = axum::serve(listener, router)
            .with_graceful_shutdown(async move {
                let _ = rx.await;
            })
            .await;
    });

    Ok(RemoteBridgeHandle {
        addr,
        remote_host,
        remote_natneg_port,
        relay_port_range,
        shutdown_tx: Some(tx),
        events,
    })
}

async fn remote_proxy_handler(
    AxumState(st): AxumState<RemoteProxyState>,
    method: Method,
    uri: Uri,
    headers: HeaderMap,
    body: Bytes,
) -> Response {
    let path_and_q = uri.path_and_query().map(|pq| pq.as_str()).unwrap_or("/");
    let target = format!("{}{}", st.remote_base, path_and_q);

    // Avoid spamming activity log with 500ms client/poll heartbeats
    if !path_and_q.starts_with("/api/v1/client/poll") {
        let mut ev = st.events.lock().unwrap();
        ev.push(format!(
            "[{}] BRIDGE {} {}",
            chrono::Local::now().format("%H:%M:%S"),
            method,
            path_and_q
        ));
        if ev.len() > 200 {
            ev.drain(0..50);
        }
    }

    let req_method = reqwest::Method::from_bytes(method.as_str().as_bytes())
        .unwrap_or(reqwest::Method::GET);
    let mut req = st.client.request(req_method, &target);
    for (k, v) in &headers {
        let kl = k.as_str().to_ascii_lowercase();
        if kl == "host" || kl == "content-length" || kl == "connection" {
            continue;
        }
        if let Ok(val) = v.to_str() {
            req = req.header(k.as_str(), val);
        }
    }
    if !body.is_empty() {
        req = req.body(body.to_vec());
    }

    let Ok(resp) = req.send().await else {
        return (
            StatusCode::BAD_GATEWAY,
            axum::Json(json!({ "error": "Failed to reach remote server" })),
        )
            .into_response();
    };

    let status = StatusCode::from_u16(resp.status().as_u16()).unwrap_or(StatusCode::OK);
    let content_type = resp
        .headers()
        .get("content-type")
        .and_then(|v| v.to_str().ok())
        .unwrap_or("application/json")
        .to_string();
    let x_bin_meta = resp
        .headers()
        .get("x-binary-metadata")
        .and_then(|v| v.to_str().ok())
        .map(|s| s.to_string());

    let mut bytes = resp.bytes().await.unwrap_or_default().to_vec();

    // Rewrite bootstrap URLs so the game keeps routing through our local HTTPS-terminating bridge
    // Works whether the remote server returned http://, https://, or a reverse-proxied host!
    if path_and_q.to_ascii_lowercase().contains("/coregames/config/") {
        if let Ok(mut json_val) = serde_json::from_slice::<Value>(&bytes) {
            if let Some(obj) = json_val.as_object_mut() {
                for (k, v) in obj.iter_mut() {
                    if k.starts_with("url_") {
                        if let Some(s) = v.as_str() {
                            let rewritten = if s.starts_with(&st.remote_base) {
                                s.replacen(&st.remote_base, &st.local_base, 1)
                            } else if let Some(after_scheme) = s
                                .strip_prefix("https://")
                                .or_else(|| s.strip_prefix("http://"))
                            {
                                if let Some(slash_idx) = after_scheme.find('/') {
                                    format!("{}{}", st.local_base, &after_scheme[slash_idx..])
                                } else {
                                    st.local_base.clone()
                                }
                            } else {
                                s.to_string()
                            };
                            *v = Value::String(rewritten);
                        }
                    }
                }
            }
            if let Ok(out) = serde_json::to_vec(&json_val) {
                bytes = out;
            }
        }
    }

    let mut out_headers = HeaderMap::new();
    if let Ok(hv) = axum::http::HeaderValue::from_str(&content_type) {
        out_headers.insert("content-type", hv);
    }
    if let Some(meta) = x_bin_meta {
        if let Ok(hv) = axum::http::HeaderValue::from_str(&meta) {
            out_headers.insert("x-binary-metadata", hv);
        }
    }
    (status, out_headers, bytes).into_response()
}

async fn ensure_backend_started(state: &LauncherState) -> Result<u16> {
    let cfg = state.config.lock().unwrap().clone();
    {
        let mut guard = state.backend.lock().unwrap();
        match &mut *guard {
            ActiveBackend::Local(s) => s.stop(),
            ActiveBackend::Remote(r) => r.stop(),
            ActiveBackend::None => {}
        }
        *guard = ActiveBackend::None;
    }

    if cfg.server_mode == "remote" {
        let handle = start_remote_bridge(&cfg.remote_url, cfg.local_port).await?;
        let port = handle.addr.port();
        state.log(format!("Remote bridge started on 127.0.0.1:{} -> {}", port, cfg.remote_url));
        *state.backend.lock().unwrap() = ActiveBackend::Remote(handle);
        Ok(port)
    } else {
        let bind_host = if cfg.allow_lan { "0.0.0.0" } else { "127.0.0.1" };
        let pub_override = Some(cfg.public_host.trim().to_string()).filter(|s| !s.is_empty());
        let srv = start_embedded_server(&state.data_dir, bind_host, cfg.local_port, pub_override).await?;
        let port = srv.addr.port();
        let nn_port = srv.natneg_port;
        let (r_start, r_end) = srv.relay_port_range;
        state.log(format!(
            "Local server started on {}:{} (NATNeg UDP :{}, Relay UDP :{}-{})",
            bind_host, port, nn_port, r_start, r_end
        ));
        *state.backend.lock().unwrap() = ActiveBackend::Local(srv);
        Ok(port)
    }
}

async fn spawn_game_instance(
    state: &LauncherState,
    slot: u32,
    sess: &AuthSession,
    windowed: bool,
    borderless: bool,
    rect: Option<(i32, i32, i32, i32)>,
    appdata_override: Option<PathBuf>,
) -> Result<u32, String> {
    if let Some(existing) = state.running_instances().into_iter().find(|i| i.slot == slot) {
        return Err(format!(
            "Instance #{} ({}) is already running (PID {}).",
            slot, existing.display_name, existing.pid
        ));
    }

    let cfg = state.config.lock().unwrap().clone();
    let exe_path = Path::new(&cfg.game_dir).join("DisneyInfinity3.exe");
    if !exe_path.exists() {
        return Err("Select your Disney Infinity 3.0 folder in Options & Proxy first.".to_string());
    }

    let dll_st = inspect_dll_status(&cfg.game_dir);
    if dll_st.state != "installed" {
        do_install_dll(&cfg.game_dir).map_err(|e| format!("Failed to install Proxy DLL: {}", e))?;
        state.log("Proxy DLL automatically installed/updated.");
    }

    let port = match state.current_port() {
        Some(p) => p,
        None => ensure_backend_started(state)
            .await
            .map_err(|e| format!("Failed to start server/bridge: {}", e))?,
    };
    let (natneg_host, natneg_port) = state.current_natneg_target();

    let log_name = if slot <= 1 {
        "game_session.log".to_string()
    } else {
        format!("game_session_{}.log", slot)
    };
    let log_path = state.data_dir.join(log_name);

    let (win_x, win_y, win_w, win_h) = rect.unwrap_or((0, 0, 960, 720));
    let appdata_str = match &appdata_override {
        Some(dir) => {
            let _ = std::fs::create_dir_all(dir);
            dir.to_string_lossy().to_string()
        }
        None => String::new(),
    };

    let mut cmd = Command::new(&exe_path);
    cmd.current_dir(&cfg.game_dir)
        .env("IOR_ACTIVE", "1")
        .env("IOR_BRIDGE_HOST", "127.0.0.1")
        .env("IOR_BRIDGE_PORT", port.to_string())
        .env("IOR_NATNEG_HOST", &natneg_host)
        .env("IOR_NATNEG_PORT", natneg_port.to_string())
        .env("IOR_USE_HTTPS", "0")
        .env("IOR_AUTO_LOGIN", if cfg.auto_login { "1" } else { "0" })
        .env("IOR_UNLOCK_ALL_TOYS", if cfg.unlock_all_toys { "1" } else { "0" })
        .env("IOR_PLAYSET_MP", if cfg.playset_multiplayer { "1" } else { "0" })
        .env("IOR_DEBUG_CONSOLE", if cfg.debug_console { "1" } else { "0" })
        .env("IOR_ENABLE_LOG", "1")
        .env("IOR_LOG_PATH", log_path.to_string_lossy().to_string())
        .env("IOR_ACCOUNT_USER", &sess.user.username)
        .env("IOR_ACCOUNT_TOKEN", &sess.launcher_token)
        .env("IOR_INSTANCE_ID", slot.to_string())
        .env("IOR_WINDOWED", if windowed { "1" } else { "0" })
        .env("IOR_BORDERLESS", if borderless { "1" } else { "0" })
        .env("IOR_WIN_X", win_x.to_string())
        .env("IOR_WIN_Y", win_y.to_string())
        .env("IOR_WIN_W", win_w.to_string())
        .env("IOR_WIN_H", win_h.to_string());

    if !appdata_str.is_empty() {
        cmd.env("IOR_APPDATA_OVERRIDE", &appdata_str)
            .env("APPDATA", &appdata_str);
    }

    let spawn_res = cmd.spawn();
    match spawn_res {
        Ok(child) => {
            let pid = child.id();
            state.game_instances.lock().unwrap().insert(
                slot,
                TrackedInstance {
                    slot,
                    username: sess.user.username.clone(),
                    display_name: sess.user.display_name.clone(),
                    game: TrackedGame::Normal(child),
                },
            );
            state.log(format!(
                "Instance #{} launched in ONLINE MODE (PID {}, account={}, window={}, NATNeg={}:{})",
                slot,
                pid,
                sess.user.display_name,
                if borderless {
                    format!("Borderless {}x{}", win_w, win_h)
                } else if windowed {
                    format!("Windowed {}x{}", win_w, win_h)
                } else {
                    "Fullscreen".to_string()
                },
                natneg_host,
                natneg_port
            ));
            Ok(pid)
        }
        Err(e) if e.raw_os_error() == Some(740) => {
            let ticket_name = format!(".ior_launch_ticket_{}", slot.clamp(1, 2));
            let ticket_path = Path::new(&cfg.game_dir).join(&ticket_name);
            let expires_at = chrono::Utc::now().timestamp() + 25;
            let ticket_content = format!(
                "[Ticket]\r\nExpiresAt={}\r\nLauncherPid={}\r\nHost=127.0.0.1\r\nPort={}\r\nNatNegHost={}\r\nNatNegPort={}\r\nUseHTTPS=0\r\nAutoLogin={}\r\nUnlockAllToys={}\r\nPlaysetMultiplayer={}\r\nDebugConsole={}\r\nEnableLog=1\r\nLogPath={}\r\nUser={}\r\nToken={}\r\nInstanceId={}\r\nWindowed={}\r\nBorderless={}\r\nWinX={}\r\nWinY={}\r\nWinW={}\r\nWinH={}\r\nAppDataOverride={}\r\n",
                expires_at,
                std::process::id(),
                port,
                natneg_host,
                natneg_port,
                if cfg.auto_login { 1 } else { 0 },
                if cfg.unlock_all_toys { 1 } else { 0 },
                if cfg.playset_multiplayer { 1 } else { 0 },
                if cfg.debug_console { 1 } else { 0 },
                log_path.to_string_lossy(),
                sess.user.username,
                sess.launcher_token,
                slot,
                if windowed { 1 } else { 0 },
                if borderless { 1 } else { 0 },
                win_x,
                win_y,
                win_w,
                win_h,
                appdata_str
            );
            std::fs::write(&ticket_path, ticket_content)
                .map_err(|err| format!("Failed to prepare elevated launch ticket: {}", err))?;

            match launch_elevated_win32(&exe_path, Path::new(&cfg.game_dir)) {
                Ok((handle, pid)) => {
                    state.game_instances.lock().unwrap().insert(
                        slot,
                        TrackedInstance {
                            slot,
                            username: sess.user.username.clone(),
                            display_name: sess.user.display_name.clone(),
                            game: TrackedGame::Elevated { handle, pid },
                        },
                    );
                    state.log(format!(
                        "Instance #{} launched in ONLINE MODE (UAC, PID {}, account={}, window={}, NATNeg={}:{})",
                        slot,
                        pid,
                        sess.user.display_name,
                        if borderless {
                    format!("Borderless {}x{}", win_w, win_h)
                } else if windowed {
                    format!("Windowed {}x{}", win_w, win_h)
                } else {
                    "Fullscreen".to_string()
                },
                        natneg_host,
                        natneg_port
                    ));
                    Ok(pid)
                }
                Err(uac_err) => {
                    let _ = std::fs::remove_file(&ticket_path);
                    Err(uac_err.to_string())
                }
            }
        }
        Err(e) => Err(format!("Failed to launch DisneyInfinity3.exe: {}", e)),
    }
}

// ---------------------------------------------------------------------------
// Tauri Commands
// ---------------------------------------------------------------------------

#[derive(Serialize)]
struct DashboardStatus {
    config: AppConfig,
    dll: DllStatus,
    backend_running: bool,
    backend_port: Option<u16>,
    natneg_port: Option<u16>,
    relay_port_range: (u16, u16),
    share_urls: Vec<ShareEndpoint>,
    game_pid: Option<u32>,
    running_instances: Vec<RunningInstanceInfo>,
    modpack_hash: String,
    active_session: Option<AuthSession>,
    accounts: Vec<UserAccount>,
    stats: DashboardStats,
}

#[derive(Serialize)]
struct DashboardStats {
    total_users: usize,
    total_toyboxes: i64,
    total_friends: usize,
    total_sessions: usize,
}

#[tauri::command]
async fn get_dashboard(state: State<'_, LauncherState>) -> Result<DashboardStatus, String> {
    let cfg = state.config.lock().unwrap().clone();
    let dll = inspect_dll_status(&cfg.game_dir);
    let backend_port = state.current_port();
    let natneg_port = state.current_natneg_port();
    let relay_port_range = state.current_relay_range();
    let running_instances = state.running_instances();
    let game_pid = running_instances.first().map(|i| i.pid);
    let modpack_hash = if !cfg.game_dir.is_empty() && Path::new(&cfg.game_dir).exists() {
        compute_modpack_hash(Path::new(&cfg.game_dir))
    } else {
        "N/A".to_string()
    };

    let share_urls = if cfg.server_mode == "local" {
        detect_shareable_endpoints(backend_port.unwrap_or(cfg.local_port), &cfg.public_host)
    } else {
        Vec::new()
    };

    let active_session = state.active_session.lock().unwrap().clone();

    let (accounts, stats) = if cfg.server_mode == "remote" {
        let mut total_users = 0usize;
        let mut total_toyboxes = 0i64;
        let mut total_sessions = 0usize;
        let mut total_friends = 0usize;
        if let Ok(base) = state.bridge_base_url() {
            if let Ok(resp) = state
                .http_client
                .get(format!("{}/api/v1/health", base))
                .timeout(Duration::from_secs(3))
                .send()
                .await
            {
                if let Ok(v) = resp.json::<Value>().await {
                    total_users = v.get("users").and_then(|x| x.as_u64()).unwrap_or(0) as usize;
                    total_toyboxes = v.get("toyboxes").and_then(|x| x.as_i64()).unwrap_or(0);
                    total_sessions = v.get("sessions").and_then(|x| x.as_u64()).unwrap_or(0) as usize;
                }
            }
            if let Some(ref sess) = active_session {
                if let Ok(resp) = state
                    .http_client
                    .get(format!("{}/api/v1/friends", base))
                    .header("Authorization", format!("BEARER {}", sess.access_token))
                    .timeout(Duration::from_secs(3))
                    .send()
                    .await
                {
                    if let Ok(v) = resp.json::<Value>().await {
                        total_friends = v
                            .get("friends")
                            .and_then(|x| x.as_array())
                            .map(|a| a.len())
                            .unwrap_or(0);
                    }
                }
            }
        }
        (
            Vec::new(),
            DashboardStats {
                total_users,
                total_toyboxes,
                total_friends,
                total_sessions,
            },
        )
    } else {
        let accounts = state
            .with_local_db(|db| db.list_users())
            .unwrap_or_default();
        let active_swid = active_session.as_ref().map(|s| s.user.swid.clone()).unwrap_or_default();
        let total_toyboxes = state
            .with_local_db(|db| db.list_toyboxes(None, None, false, None, "updated_at", true, 1, 1))
            .map(|(_, t)| t)
            .unwrap_or(0);
        let total_friends = state
            .with_local_db(|db| db.list_friends(&active_swid))
            .map(|v| v.len())
            .unwrap_or(0);
        let total_sessions = state
            .with_local_db(|db| db.list_sessions(Some(&active_swid)))
            .map(|v| v.len())
            .unwrap_or(0);
        (
            accounts.clone(),
            DashboardStats {
                total_users: accounts.len(),
                total_toyboxes,
                total_friends,
                total_sessions,
            },
        )
    };

    Ok(DashboardStatus {
        config: cfg,
        dll,
        backend_running: backend_port.is_some(),
        backend_port,
        natneg_port,
        relay_port_range,
        share_urls,
        game_pid,
        running_instances,
        modpack_hash,
        active_session,
        stats,
        accounts,
    })
}

#[tauri::command]
fn get_logs(state: State<'_, LauncherState>) -> Vec<String> {
    let mut lines = state.app_logs.lock().unwrap().clone();
    let b = state.backend.lock().unwrap();
    match &*b {
        ActiveBackend::Local(s) => {
            lines.extend(s.state.recent_events.lock().unwrap().clone());
        }
        ActiveBackend::Remote(r) => {
            lines.extend(r.events.lock().unwrap().clone());
        }
        ActiveBackend::None => {}
    }
    lines
}

#[tauri::command]
fn pick_game_folder() -> Option<String> {
    rfd::FileDialog::new()
        .set_title("Select your Disney Infinity 3.0 folder")
        .pick_folder()
        .map(|p| p.to_string_lossy().to_string())
}

#[tauri::command]
fn pick_file(title: String, ext_label: String, exts: Vec<String>) -> Option<String> {
    let ext_refs: Vec<&str> = exts.iter().map(|s| s.as_str()).collect();
    let mut dlg = rfd::FileDialog::new().set_title(title);
    if !ext_refs.is_empty() {
        dlg = dlg.add_filter(ext_label, &ext_refs);
    }
    dlg.pick_file().map(|p| p.to_string_lossy().to_string())
}

#[tauri::command]
async fn save_settings(
    state: State<'_, LauncherState>,
    new_config: AppConfig,
) -> Result<DashboardStatus, String> {
    let prev_cfg = state.config.lock().unwrap().clone();
    let mode_or_remote_changed = prev_cfg.server_mode != new_config.server_mode
        || (new_config.server_mode == "remote" && prev_cfg.remote_url != new_config.remote_url);
    {
        let mut cfg = state.config.lock().unwrap();
        *cfg = new_config.clone();
    }
    state
        .save_config(&new_config)
        .map_err(|e| e.to_string())?;
    ensure_backend_started(&state)
        .await
        .map_err(|e| format!("Failed to restart server/bridge: {}", e))?;

    if mode_or_remote_changed {
        if new_config.server_mode == "remote" {
            *state.active_session.lock().unwrap() = None;
            state.log("Remote Mode enabled: sign in or create an account in the Disney Account tab to authenticate with the remote server.");
        } else {
            let local_sess = state.with_local_db(|db| db.first_user_session()).ok().flatten();
            *state.active_session.lock().unwrap() = local_sess;
        }
    }

    get_dashboard(state).await
}

#[tauri::command]
fn install_proxy_dll(state: State<'_, LauncherState>) -> Result<DllStatus, String> {
    let game_dir = state.config.lock().unwrap().game_dir.clone();
    let res = do_install_dll(&game_dir).map_err(|e| e.to_string())?;
    state.log(format!("Proxy DLL installed in {}", game_dir));
    Ok(res)
}

#[tauri::command]
fn uninstall_proxy_dll(state: State<'_, LauncherState>) -> Result<DllStatus, String> {
    let game_dir = state.config.lock().unwrap().game_dir.clone();
    let res = do_uninstall_dll(&game_dir).map_err(|e| e.to_string())?;
    state.log(format!("Game restored to original in {}", game_dir));
    Ok(res)
}

#[tauri::command]
async fn launch_game_online(state: State<'_, LauncherState>) -> Result<u32, String> {
    let sess = state
        .active_session
        .lock()
        .unwrap()
        .clone()
        .ok_or_else(|| "Sign in or create an account before playing online.".to_string())?;
    let display_mode = state.config.lock().unwrap().display_mode.clone();
    let (windowed, borderless, rect) = match display_mode.as_str() {
        "borderless" => (true, true, Some(borderless_rect())),
        "windowed" => (true, false, Some(centered_window_rect())),
        _ => (false, false, None),
    };
    spawn_game_instance(&state, 1, &sess, windowed, borderless, rect, None).await
}

#[tauri::command]
async fn launch_solo_test_instance(
    state: State<'_, LauncherState>,
    slot: u32,
) -> Result<u32, String> {
    let clamped = slot.clamp(1, 2);
    let rect = solo_slot_rect(clamped);

    if clamped == 1 {
        let sess = state
            .active_session
            .lock()
            .unwrap()
            .clone()
            .ok_or_else(|| "Sign in or create an account before launching the Host.".to_string())?;
        return spawn_game_instance(&state, 1, &sess, true, false, Some(rect), None).await;
    }

    // Slot 2: isolated Player2 test account + separate AppData saves + right half of screen
    let active_sess = state.active_session.lock().unwrap().clone();
    let server_mode = state.config.lock().unwrap().server_mode.clone();

    let p2_sess = if server_mode == "remote" {
        let base = state.bridge_base_url().map_err(|e| e.to_string())?;
        let login_res = state
            .http_client
            .post(format!("{}/api/v1/auth/login", base))
            .json(&json!({ "username": "Player2", "password": "devpass" }))
            .send()
            .await;
        match login_res {
            Ok(resp) if resp.status().is_success() => resp
                .json::<AuthSession>()
                .await
                .map_err(|e| format!("Failed to read remote Player2 session: {}", e))?,
            _ => {
                let reg = state
                    .http_client
                    .post(format!("{}/api/v1/auth/register", base))
                    .json(&json!({
                        "username": "Player2",
                        "display_name": "Player2",
                        "password": "devpass",
                        "email": "player2@ior.local"
                    }))
                    .send()
                    .await
                    .map_err(|e| format!("Failed to create remote Player2: {}", e))?;
                if !reg.status().is_success() {
                    return Err("Could not authenticate or create Player2 on the remote server.".to_string());
                }
                reg.json::<AuthSession>()
                    .await
                    .map_err(|e| format!("Failed to read Player2 registration: {}", e))?
            }
        }
    } else {
        let sess = state
            .with_local_db(|db| db.ensure_user_session("Player2", "Player2", "devpass"))
            .map_err(|e| e.to_string())?;
        if let Some(ref host_s) = active_sess {
            if host_s.user.swid != sess.user.swid {
                let _ = state.with_local_db(|db| db.add_friend_by_username(&host_s.user.swid, "Player2"));
            }
        }
        sess
    };

    let isolated_appdata = state.data_dir.join("instance_2_appdata");
    spawn_game_instance(&state, 2, &p2_sess, true, false, Some(rect), Some(isolated_appdata)).await
}

// --- Accounts (works seamlessly in BOTH Local & Remote modes!) ---
#[tauri::command]
async fn register_account(
    state: State<'_, LauncherState>,
    username: String,
    display_name: String,
    password: String,
    email: String,
) -> Result<AuthSession, String> {
    let sess = if state.is_remote_mode() {
        let base = state.bridge_base_url().map_err(|e| e.to_string())?;
        let resp = state
            .http_client
            .post(format!("{}/api/v1/auth/register", base))
            .json(&json!({
                "username": username,
                "display_name": display_name,
                "password": password,
                "email": email
            }))
            .send()
            .await
            .map_err(|e| format!("Failed to reach remote server: {}", e))?;
        let status = resp.status();
        let val: Value = resp.json().await.map_err(|e| e.to_string())?;
        if !status.is_success() {
            return Err(extract_api_error(&val, "Failed to create account on the remote server."));
        }
        serde_json::from_value(val).map_err(|e| e.to_string())?
    } else {
        let s = state
            .with_local_db(|db| db.register_user(&username, &display_name, &password, &email))
            .map_err(|e| e.to_string())?;
        let _ = state.with_local_db(|db| {
            db.add_inbox_message(
                &s.user.swid,
                "Infinity: Online Revival",
                "Account created successfully!",
                "Your account is ready to explore community Toy Boxes and play with friends.",
            )
        });
        s
    };
    *state.active_session.lock().unwrap() = Some(sess.clone());
    {
        let mut cfg = state.config.lock().unwrap();
        cfg.active_username = sess.user.username.clone();
        let _ = state.save_config(&cfg);
    }
    state.log(format!("New account created and activated: {}", sess.user.display_name));
    Ok(sess)
}

#[tauri::command]
async fn login_account(
    state: State<'_, LauncherState>,
    username: String,
    password: String,
) -> Result<AuthSession, String> {
    let sess = if state.is_remote_mode() {
        let base = state.bridge_base_url().map_err(|e| e.to_string())?;
        let resp = state
            .http_client
            .post(format!("{}/api/v1/auth/login", base))
            .json(&json!({ "username": username, "password": password }))
            .send()
            .await
            .map_err(|e| format!("Failed to reach remote server: {}", e))?;
        let status = resp.status();
        let val: Value = resp.json().await.map_err(|e| e.to_string())?;
        if !status.is_success() {
            return Err(extract_api_error(&val, "Invalid username or password on the remote server."));
        }
        serde_json::from_value(val).map_err(|e| e.to_string())?
    } else {
        state
            .with_local_db(|db| db.authenticate(&username, &password))
            .map_err(|e| e.to_string())?
    };
    *state.active_session.lock().unwrap() = Some(sess.clone());
    {
        let mut cfg = state.config.lock().unwrap();
        cfg.active_username = sess.user.username.clone();
        let _ = state.save_config(&cfg);
    }
    state.log(format!("Signed in as {}", sess.user.display_name));
    Ok(sess)
}

#[tauri::command]
async fn update_display_name(
    state: State<'_, LauncherState>,
    new_name: String,
) -> Result<AuthSession, String> {
    let current = state
        .active_session
        .lock()
        .unwrap()
        .clone()
        .ok_or_else(|| "No active account.".to_string())?;
    if state.is_remote_mode() {
        let base = state.bridge_base_url().map_err(|e| e.to_string())?;
        let resp = state
            .http_client
            .post(format!("{}/api/v1/auth/display_name", base))
            .header("Authorization", format!("BEARER {}", current.access_token))
            .json(&json!({ "new_name": new_name }))
            .send()
            .await
            .map_err(|e| format!("Failed to update display name on remote server: {}", e))?;
        let status = resp.status();
        let val: Value = resp.json().await.map_err(|e| e.to_string())?;
        if !status.is_success() {
            return Err(extract_api_error(&val, "Failed to update display name."));
        }
    } else {
        state
            .with_local_db(|db| db.update_display_name(&current.user.swid, &new_name))
            .map_err(|e| e.to_string())?;
    }
    let mut guard = state.active_session.lock().unwrap();
    if let Some(sess) = guard.as_mut() {
        sess.user.display_name = new_name.trim().to_string();
        return Ok(sess.clone());
    }
    Err("No active account.".to_string())
}

// --- Toy Boxes (works in BOTH Local & Remote modes!) ---
#[tauri::command]
async fn list_toyboxes(
    state: State<'_, LauncherState>,
    filter: String,
    search: String,
    sort: String,
) -> Result<Vec<ToyBoxRecord>, String> {
    let active_swid = state
        .active_session
        .lock()
        .unwrap()
        .as_ref()
        .map(|s| s.user.swid.clone());

    if state.is_remote_mode() {
        let base = state.bridge_base_url().map_err(|e| e.to_string())?;
        let mut params = vec![
            ("filter", filter.as_str()),
            ("sort", sort.as_str()),
        ];
        if !search.trim().is_empty() {
            params.push(("q", search.trim()));
        }
        let swid_str = active_swid.unwrap_or_default();
        if !swid_str.is_empty() {
            params.push(("creator_swid", swid_str.as_str()));
        }
        let resp = state
            .http_client
            .get(format!("{}/api/v1/toyboxes", base))
            .query(&params)
            .send()
            .await
            .map_err(|e| format!("Failed to list remote Toy Boxes: {}", e))?;
        let val: Value = resp.json().await.map_err(|e| e.to_string())?;
        let items = val.get("items").cloned().unwrap_or_else(|| json!([]));
        return serde_json::from_value(items).map_err(|e| e.to_string());
    }

    let (pub_opt, creator_opt, featured) = match filter.as_str() {
        "featured" => (Some(true), None, true),
        "mine" => (None, active_swid.as_deref(), false),
        "public" => (Some(true), None, false),
        _ => (None, None, false),
    };

    let (items, _) = state
        .with_local_db(|db| {
            db.list_toyboxes(pub_opt, creator_opt, featured, Some(&search), &sort, true, 1, 100)
        })
        .map_err(|e| e.to_string())?;
    Ok(items)
}

#[tauri::command]
async fn publish_toybox(
    state: State<'_, LauncherState>,
    name: String,
    description: String,
    is_public: bool,
    is_featured: bool,
    binary_file_path: Option<String>,
    screenshot_file_path: Option<String>,
) -> Result<ToyBoxRecord, String> {
    if name.trim().is_empty() {
        return Err("Enter a name for the Toy Box.".to_string());
    }
    let sess = state
        .active_session
        .lock()
        .unwrap()
        .clone()
        .ok_or_else(|| "Sign in first.".to_string())?;

    if state.is_remote_mode() {
        let base = state.bridge_base_url().map_err(|e| e.to_string())?;
        let resp = state
            .http_client
            .post(format!("{}/api/v1/toyboxes", base))
            .json(&json!({
                "name": name,
                "description": description,
                "creator_swid": sess.user.swid,
                "creator_display_name": sess.user.display_name,
                "is_public": is_public
            }))
            .send()
            .await
            .map_err(|e| format!("Failed to publish remote Toy Box: {}", e))?;
        let status = resp.status();
        let val: Value = resp.json().await.map_err(|e| e.to_string())?;
        if !status.is_success() {
            return Err(extract_api_error(&val, "Failed to publish Toy Box."));
        }
        let tb: ToyBoxRecord = serde_json::from_value(val).map_err(|e| e.to_string())?;
        state.log(format!("Toy Box published remotely: '{}'", tb.name));
        return Ok(tb);
    }

    let bin_bytes = match binary_file_path {
        Some(p) if !p.trim().is_empty() => Some(std::fs::read(&p).map_err(|e| format!("Failed to read Toy Box file: {}", e))?),
        _ => None,
    };
    let img_bytes = match screenshot_file_path {
        Some(p) if !p.trim().is_empty() => Some(std::fs::read(&p).map_err(|e| format!("Failed to read image: {}", e))?),
        _ => None,
    };

    let tb = state
        .with_local_db(|db| {
            db.create_toybox(
                &name,
                &description,
                &sess.user.swid,
                &sess.user.display_name,
                is_public,
                is_featured,
                bin_bytes.as_deref(),
                img_bytes.as_deref(),
            )
        })
        .map_err(|e| e.to_string())?;
    state.log(format!("Toy Box published: '{}' ({})", tb.name, if tb.is_public { "Public" } else { "Private" }));
    Ok(tb)
}

#[tauri::command]
async fn like_toybox(state: State<'_, LauncherState>, id: String) -> Result<i64, String> {
    let sess = state.active_session.lock().unwrap().clone();
    if state.is_remote_mode() {
        let base = state.bridge_base_url().map_err(|e| e.to_string())?;
        let mut req = state.http_client.post(format!("{}/api/v1/toyboxes/{}/like", base, id));
        if let Some(ref s) = sess {
            req = req.header("Authorization", format!("BEARER {}", s.access_token));
        }
        let resp = req
            .send()
            .await
            .map_err(|e| format!("Failed to like Toy Box: {}", e))?;
        let val: Value = resp.json().await.map_err(|e| e.to_string())?;
        return Ok(val.get("likes_count").and_then(|x| x.as_i64()).unwrap_or(0));
    }
    let swid = sess.map(|s| s.user.swid).unwrap_or_default();
    state
        .with_local_db(|db| db.like_toybox(&id, &swid))
        .map_err(|e| e.to_string())
}

#[tauri::command]
async fn delete_toybox(state: State<'_, LauncherState>, id: String) -> Result<(), String> {
    if state.is_remote_mode() {
        let base = state.bridge_base_url().map_err(|e| e.to_string())?;
        let _ = state
            .http_client
            .delete(format!("{}/api/v1/toyboxes/{}", base, id))
            .send()
            .await
            .map_err(|e| format!("Failed to delete remote Toy Box: {}", e))?;
        state.log(format!("Toy Box deleted remotely: {}", id));
        return Ok(());
    }
    state
        .with_local_db(|db| db.delete_toybox(&id))
        .map_err(|e| e.to_string())?;
    state.log(format!("Toy Box deleted: {}", id));
    Ok(())
}

// --- Friends (works in BOTH Local & Remote modes!) ---
#[tauri::command]
async fn list_friends(state: State<'_, LauncherState>) -> Result<Vec<FriendRecord>, String> {
    let sess = state.active_session.lock().unwrap().clone();
    if state.is_remote_mode() {
        let base = state.bridge_base_url().map_err(|e| e.to_string())?;
        let mut req = state.http_client.get(format!("{}/api/v1/friends", base));
        if let Some(ref s) = sess {
            req = req.header("Authorization", format!("BEARER {}", s.access_token));
        }
        let resp = req
            .send()
            .await
            .map_err(|e| format!("Failed to list remote friends: {}", e))?;
        let val: Value = resp.json().await.map_err(|e| e.to_string())?;
        let items = val.get("friends").cloned().unwrap_or_else(|| json!([]));
        return serde_json::from_value(items).map_err(|e| e.to_string());
    }
    let swid = sess.map(|s| s.user.swid).unwrap_or_default();
    state
        .with_local_db(|db| db.list_friends(&swid))
        .map_err(|e| e.to_string())
}

#[tauri::command]
async fn add_friend(
    state: State<'_, LauncherState>,
    friend_username: String,
) -> Result<FriendRecord, String> {
    let sess = state
        .active_session
        .lock()
        .unwrap()
        .clone()
        .ok_or_else(|| "Sign in first.".to_string())?;
    if state.is_remote_mode() {
        let base = state.bridge_base_url().map_err(|e| e.to_string())?;
        let resp = state
            .http_client
            .post(format!("{}/api/v1/friends", base))
            .json(&json!({
                "user_swid": sess.user.swid,
                "friend_username": friend_username
            }))
            .send()
            .await
            .map_err(|e| format!("Failed to add remote friend: {}", e))?;
        let status = resp.status();
        let val: Value = resp.json().await.map_err(|e| e.to_string())?;
        if !status.is_success() {
            return Err(extract_api_error(&val, "User not found on the remote server."));
        }
        let f: FriendRecord = serde_json::from_value(val).map_err(|e| e.to_string())?;
        state.log(format!("Friend added remotely: {}", f.display_name));
        return Ok(f);
    }
    let f = state
        .with_local_db(|db| db.add_friend_by_username(&sess.user.swid, &friend_username))
        .map_err(|e| e.to_string())?;
    state.log(format!("Friend added: {}", f.display_name));
    Ok(f)
}

#[tauri::command]
async fn remove_friend(state: State<'_, LauncherState>, friend_swid: String) -> Result<(), String> {
    let sess = state.active_session.lock().unwrap().clone();
    if state.is_remote_mode() {
        let base = state.bridge_base_url().map_err(|e| e.to_string())?;
        let mut req = state.http_client.delete(format!("{}/api/v1/friends/{}", base, friend_swid));
        if let Some(ref s) = sess {
            req = req.header("Authorization", format!("BEARER {}", s.access_token));
        }
        let _ = req
            .send()
            .await
            .map_err(|e| format!("Failed to remove remote friend: {}", e))?;
        return Ok(());
    }
    let swid = sess.map(|s| s.user.swid).unwrap_or_default();
    state
        .with_local_db(|db| db.remove_friend(&swid, &friend_swid))
        .map_err(|e| e.to_string())
}

// --- Private & Public Multiplayer Sessions (routed via active HTTP bridge -> works Local & Remote!) ---

fn extract_api_error(val: &Value, fallback: &str) -> String {
    val.get("error")
        .and_then(|e| e.as_str())
        .unwrap_or(fallback)
        .to_string()
}

#[tauri::command]
async fn list_sessions(state: State<'_, LauncherState>) -> Result<Vec<SessionRoom>, String> {
    let base = state.bridge_base_url().map_err(|e| e.to_string())?;
    let token = state
        .active_session
        .lock()
        .unwrap()
        .as_ref()
        .map(|s| s.access_token.clone())
        .unwrap_or_default();

    let mut req = state.http_client.get(format!("{}/api/v1/sessions", base));
    if !token.is_empty() {
        req = req.header("Authorization", format!("BEARER {}", token));
    }
    let resp = req
        .send()
        .await
        .map_err(|e| format!("Failed to reach server: {}", e))?;
    let val: Value = resp.json().await.map_err(|e| e.to_string())?;
    let sessions_val = val.get("sessions").cloned().unwrap_or_else(|| json!([]));
    serde_json::from_value(sessions_val).map_err(|e| e.to_string())
}

#[tauri::command]
async fn create_session(
    state: State<'_, LauncherState>,
    name: String,
    host_addr: String,
    max_players: i32,
    is_private: bool,
) -> Result<SessionRoom, String> {
    if name.trim().is_empty() {
        return Err("Enter a session name.".to_string());
    }
    let base = state.bridge_base_url().map_err(|e| e.to_string())?;
    let sess = state
        .active_session
        .lock()
        .unwrap()
        .clone()
        .ok_or_else(|| "Sign in first.".to_string())?;
    let game_dir = state.config.lock().unwrap().game_dir.clone();
    let mod_hash = if !game_dir.is_empty() && Path::new(&game_dir).exists() {
        compute_modpack_hash(Path::new(&game_dir))
    } else {
        String::new()
    };

    let resp = state
        .http_client
        .post(format!("{}/api/v1/sessions", base))
        .json(&json!({
            "name": name.trim(),
            "host_swid": sess.user.swid,
            "host_name": sess.user.display_name,
            "host_addr": host_addr.trim(),
            "modpack_hash": mod_hash,
            "max_players": max_players,
            "is_private": is_private
        }))
        .send()
        .await
        .map_err(|e| format!("Failed to create session: {}", e))?;

    let status = resp.status();
    let val: Value = resp.json().await.map_err(|e| e.to_string())?;
    if !status.is_success() {
        return Err(extract_api_error(&val, "Failed to create session."));
    }
    let room: SessionRoom = serde_json::from_value(val).map_err(|e| e.to_string())?;
    state.log(format!("Session '{}' created (code {})", room.name, room.code));
    Ok(room)
}

#[tauri::command]
async fn find_session_by_code(
    state: State<'_, LauncherState>,
    code: String,
) -> Result<SessionRoom, String> {
    let base = state.bridge_base_url().map_err(|e| e.to_string())?;
    let clean = code.trim().to_uppercase();
    let resp = state
        .http_client
        .get(format!("{}/api/v1/sessions/code/{}", base, clean))
        .send()
        .await
        .map_err(|e| format!("Failed to search room: {}", e))?;
    let status = resp.status();
    let val: Value = resp.json().await.map_err(|e| e.to_string())?;
    if !status.is_success() {
        return Err(extract_api_error(&val, &format!("No session found with code '{}'.", clean)));
    }
    serde_json::from_value(val).map_err(|e| e.to_string())
}

#[tauri::command]
async fn delete_session(state: State<'_, LauncherState>, id: String) -> Result<(), String> {
    let base = state.bridge_base_url().map_err(|e| e.to_string())?;
    let _ = state
        .http_client
        .delete(format!("{}/api/v1/sessions/{}", base, id))
        .send()
        .await
        .map_err(|e| format!("Failed to close session: {}", e))?;
    Ok(())
}

#[tauri::command]
async fn toggle_session_lock(
    state: State<'_, LauncherState>,
    id: String,
) -> Result<SessionRoom, String> {
    let base = state.bridge_base_url().map_err(|e| e.to_string())?;
    let resp = state
        .http_client
        .post(format!("{}/api/v1/sessions/{}/lock", base, id))
        .send()
        .await
        .map_err(|e| format!("Failed to toggle session lock: {}", e))?;
    let status = resp.status();
    let val: Value = resp.json().await.map_err(|e| e.to_string())?;
    if !status.is_success() {
        return Err(extract_api_error(&val, "Failed to update session lock state."));
    }
    serde_json::from_value(val).map_err(|e| e.to_string())
}

#[tauri::command]
async fn list_online_clients(state: State<'_, LauncherState>) -> Result<Value, String> {
    let base = state.bridge_base_url().map_err(|e| e.to_string())?;
    let resp = state
        .http_client
        .get(format!("{}/api/v1/clients", base))
        .send()
        .await
        .map_err(|e| format!("Failed to list online instances: {}", e))?;
    resp.json::<Value>().await.map_err(|e| e.to_string())
}

#[tauri::command]
async fn join_session_by_code(
    state: State<'_, LauncherState>,
    code: String,
    client_username: Option<String>,
    client_instance: Option<u32>,
    relay_mode: String,
    force_modpack: bool,
) -> Result<Value, String> {
    let base = state.bridge_base_url().map_err(|e| e.to_string())?;
    let clean = code.trim().to_uppercase();
    if clean.is_empty() {
        return Err("Enter a room code (e.g., K7M-4PX).".to_string());
    }
    let game_dir = state.config.lock().unwrap().game_dir.clone();
    let my_hash = if !game_dir.is_empty() && Path::new(&game_dir).exists() {
        compute_modpack_hash(Path::new(&game_dir))
    } else {
        String::new()
    };

    let effective_client_user = match client_username {
        Some(u) if !u.trim().is_empty() => Some(u),
        _ if state.is_remote_mode() => state
            .active_session
            .lock()
            .unwrap()
            .as_ref()
            .map(|s| s.user.username.clone()),
        _ => None,
    };

    let resp = state
        .http_client
        .post(format!("{}/api/v1/sessions/{}/join", base, clean))
        .json(&json!({
            "client_username": effective_client_user,
            "client_instance": client_instance,
            "client_modpack_hash": my_hash,
            "relay_mode": relay_mode,
            "force_modpack": force_modpack
        }))
        .send()
        .await
        .map_err(|e| format!("Failed to join session: {}", e))?;

    let status = resp.status();
    let val: Value = resp.json().await.map_err(|e| e.to_string())?;
    if !status.is_success() {
        return Err(extract_api_error(&val, "Could not join the session."));
    }
    state.log(format!(
        "MULTIPLAYER -> Join sent to room {} (mode={}, cookie={})",
        clean,
        val.get("mode").and_then(|v| v.as_str()).unwrap_or("?"),
        val.get("cookie").and_then(|v| v.as_u64()).unwrap_or(0)
    ));
    Ok(val)
}

// --- Direct 1-Click Friend Invites & Native In-Game Pause Menu Actions ---

#[tauri::command]
async fn send_game_invite(
    state: State<'_, LauncherState>,
    to_username: String,
) -> Result<Value, String> {
    let base = state.bridge_base_url().map_err(|e| e.to_string())?;
    let sess = state
        .active_session
        .lock()
        .unwrap()
        .clone()
        .ok_or_else(|| "Sign in first.".to_string())?;
    let game_dir = state.config.lock().unwrap().game_dir.clone();
    let mod_hash = if !game_dir.is_empty() && Path::new(&game_dir).exists() {
        compute_modpack_hash(Path::new(&game_dir))
    } else {
        String::new()
    };

    let resp = state
        .http_client
        .post(format!("{}/api/v1/invites/send", base))
        .header("Authorization", format!("BEARER {}", sess.access_token))
        .json(&json!({
            "from_username": sess.user.username,
            "to_username": to_username.trim(),
            "modpack_hash": mod_hash
        }))
        .send()
        .await
        .map_err(|e| format!("Failed to send invite: {}", e))?;

    let status = resp.status();
    let val: Value = resp.json().await.map_err(|e| e.to_string())?;
    if !status.is_success() {
        return Err(extract_api_error(&val, "Could not send invite."));
    }
    state.log(format!("INVITE -> Sent invite to '{}'", to_username.trim()));
    Ok(val)
}

#[tauri::command]
async fn poll_invites_and_actions(state: State<'_, LauncherState>) -> Result<Value, String> {
    let base = state.bridge_base_url().map_err(|e| e.to_string())?;
    let active_sess = state.active_session.lock().unwrap().clone();
    let mut watch_users: Vec<String> = Vec::new();
    if let Some(ref s) = active_sess {
        watch_users.push(s.user.username.clone());
    }
    for inst in state.running_instances() {
        if !watch_users.iter().any(|u| u.eq_ignore_ascii_case(&inst.username)) {
            watch_users.push(inst.username);
        }
    }
    if watch_users.is_empty() {
        return Ok(json!({ "invites": [], "ui_actions": [] }));
    }

    let joined = watch_users.join(",");
    let mut req = state
        .http_client
        .get(format!("{}/api/v1/invites/pending", base))
        .query(&[("users", joined.as_str())])
        .timeout(Duration::from_secs(3));
    if let Some(ref s) = active_sess {
        req = req.header("Authorization", format!("BEARER {}", s.access_token));
    }

    let resp = req
        .send()
        .await
        .map_err(|e| format!("Failed to check invites: {}", e))?;
    resp.json::<Value>().await.map_err(|e| e.to_string())
}

#[tauri::command]
async fn accept_game_invite(
    state: State<'_, LauncherState>,
    invite_id: u32,
    client_username: Option<String>,
    client_instance: Option<u32>,
    relay_mode: String,
) -> Result<Value, String> {
    let base = state.bridge_base_url().map_err(|e| e.to_string())?;
    let game_dir = state.config.lock().unwrap().game_dir.clone();
    let my_hash = if !game_dir.is_empty() && Path::new(&game_dir).exists() {
        compute_modpack_hash(Path::new(&game_dir))
    } else {
        String::new()
    };

    let resp = state
        .http_client
        .post(format!("{}/api/v1/invites/{}/accept", base, invite_id))
        .json(&json!({
            "client_username": client_username,
            "client_instance": client_instance,
            "client_modpack_hash": my_hash,
            "relay_mode": relay_mode,
            "force_modpack": true
        }))
        .send()
        .await
        .map_err(|e| format!("Failed to accept invite: {}", e))?;

    let status = resp.status();
    let val: Value = resp.json().await.map_err(|e| e.to_string())?;
    if !status.is_success() {
        return Err(extract_api_error(&val, "Could not accept invite."));
    }
    state.log(format!("INVITE -> Invite #{} accepted! Connecting to Toy Box...", invite_id));
    Ok(val)
}

#[tauri::command]
async fn decline_game_invite(
    state: State<'_, LauncherState>,
    invite_id: u32,
) -> Result<(), String> {
    let base = state.bridge_base_url().map_err(|e| e.to_string())?;
    let _ = state
        .http_client
        .post(format!("{}/api/v1/invites/{}/decline", base, invite_id))
        .send()
        .await
        .map_err(|e| format!("Failed to decline invite: {}", e))?;
    state.log(format!("INVITE -> Invite #{} declined.", invite_id));
    Ok(())
}

#[derive(Debug, Clone, Serialize)]
struct BaseToyDto {
    model_id: u32,
    game_sku: u32,
    display_name: String,
    category: String,
    franchise: String,
    icon: String,
    led_rgb: [u8; 3],
    warning: Option<String>,
    artwork_data_url: Option<String>,
}

#[derive(Debug, Clone, Serialize)]
struct XboxDriverDiagDto {
    family: String,
    vid: String,
    pid: String,
    service_name: String,
    winusb_ready: bool,
}

#[derive(Debug, Clone, Serialize)]
struct BaseStatusDto {
    connected: bool,
    family: String,
    description: String,
    game_connected: bool,
    removal_mode: String,
    leds_enabled: bool,
    led_brightness: u8,
    hex_led: [u8; 3],
    p1_led: [u8; 3],
    p2_led: [u8; 3],
    total_toys: usize,
    hex: Vec<BaseToyDto>,
    player1: Vec<BaseToyDto>,
    player2: Vec<BaseToyDto>,
    xbox_diagnostics: Vec<XboxDriverDiagDto>,
}

#[tauri::command]
fn get_base_status(state: State<'_, LauncherState>) -> Result<BaseStatusDto, String> {
    #[cfg(windows)]
    {
        let st = state.base_bridge.snapshot();
        let game_dir = PathBuf::from(&state.config.lock().unwrap().game_dir);
        let mut cache = state.artwork_cache.lock().unwrap();

        let map_toys = |items: &[base_revival::ipc::UiPadToy],
                        cache: &mut base_revival::artwork::ArtworkCache|
         -> Vec<BaseToyDto> {
            items
                .iter()
                .map(|t| {
                    let artwork_data_url = if !t.icon.is_empty() && game_dir.is_dir() {
                        cache.get_or_load(&game_dir, &t.icon)
                    } else {
                        None
                    };
                    BaseToyDto {
                        model_id: t.model_id,
                        game_sku: t.game_sku,
                        display_name: t.display_name.clone(),
                        category: t.category.clone(),
                        franchise: t.franchise.clone(),
                        icon: t.icon.clone(),
                        led_rgb: t.led_rgb,
                        warning: t.warning.clone(),
                        artwork_data_url,
                    }
                })
                .collect()
        };

        let hex = map_toys(&st.hex, &mut cache);
        let player1 = map_toys(&st.player1, &mut cache);
        let player2 = map_toys(&st.player2, &mut cache);
        let total_toys = hex.len() + player1.len() + player2.len();

        let xbox_diagnostics = base_revival::transport::diagnose_xbox_bases()
            .into_iter()
            .map(|d| XboxDriverDiagDto {
                family: format!("{}", d.family),
                vid: format!("0x{:04X}", d.vid),
                pid: format!("0x{:04X}", d.pid),
                service_name: d.service_name,
                winusb_ready: d.winusb_ready,
            })
            .collect();

        Ok(BaseStatusDto {
            connected: st.connected,
            family: st.family,
            description: st.description,
            game_connected: st.game_connected,
            removal_mode: st.removal_mode.as_str().to_string(),
            leds_enabled: st.leds_enabled,
            led_brightness: st.led_brightness,
            hex_led: st.hex_led,
            p1_led: st.p1_led,
            p2_led: st.p2_led,
            total_toys,
            hex,
            player1,
            player2,
            xbox_diagnostics,
        })
    }
    #[cfg(not(windows))]
    {
        let _ = state;
        Ok(BaseStatusDto {
            connected: false,
            family: "Unsupported".to_string(),
            description: "Physical Base Revival is Windows-only".to_string(),
            game_connected: false,
            removal_mode: "authentic".to_string(),
            leds_enabled: true,
            led_brightness: 100,
            hex_led: [0, 35, 90],
            p1_led: [0, 35, 90],
            p2_led: [0, 35, 90],
            total_toys: 0,
            hex: vec![],
            player1: vec![],
            player2: vec![],
            xbox_diagnostics: vec![],
        })
    }
}

#[tauri::command]
fn set_base_settings(
    state: State<'_, LauncherState>,
    removal_mode: String,
    leds_enabled: bool,
    led_brightness: u8,
) -> Result<(), String> {
    #[cfg(windows)]
    {
        let mode = if removal_mode.eq_ignore_ascii_case("seamless") {
            base_revival::ipc::RemovalMode::Seamless
        } else {
            base_revival::ipc::RemovalMode::Authentic
        };
        state
            .base_bridge
            .set_settings(mode, leds_enabled, led_brightness);
    }
    Ok(())
}

#[tauri::command]
fn test_base_leds(state: State<'_, LauncherState>) -> Result<(), String> {
    #[cfg(windows)]
    {
        state.base_bridge.test_leds();
    }
    Ok(())
}

#[tauri::command]
fn rescan_base(state: State<'_, LauncherState>) -> Result<(), String> {
    #[cfg(windows)]
    {
        state.base_bridge.rescan();
    }
    Ok(())
}

#[tauri::command]
fn bring_window_to_front(window: tauri::WebviewWindow) -> Result<(), String> {
    let _ = window.unminimize();
    let _ = window.show();
    let _ = window.set_focus();
    Ok(())
}

fn main() {
    let data_dir = dirs::data_local_dir()
        .unwrap_or_else(|| PathBuf::from("."))
        .join("InfinityOnlineRevival");
    let _ = std::fs::create_dir_all(&data_dir);

    let cfg_path = data_dir.join("config.json");
    let mut cfg: AppConfig = std::fs::read_to_string(&cfg_path)
        .ok()
        .and_then(|s| serde_json::from_str(&s).ok())
        .unwrap_or_default();
    if cfg.game_dir.is_empty() || !Path::new(&cfg.game_dir).join("DisneyInfinity3.exe").exists() {
        if let Some(found) = detect_game_dir() {
            cfg.game_dir = found;
        }
    }

    let initial_backend = if cfg.server_mode == "remote" {
        tauri::async_runtime::block_on(start_remote_bridge(&cfg.remote_url, cfg.local_port))
            .map(ActiveBackend::Remote)
            .unwrap_or(ActiveBackend::None)
    } else {
        let bind_host = if cfg.allow_lan { "0.0.0.0" } else { "127.0.0.1" };
        let pub_override = Some(cfg.public_host.trim().to_string()).filter(|s| !s.is_empty());
        tauri::async_runtime::block_on(start_embedded_server(&data_dir, bind_host, cfg.local_port, pub_override))
            .map(ActiveBackend::Local)
            .unwrap_or(ActiveBackend::None)
    };

    let initial_session = match &initial_backend {
        ActiveBackend::Local(srv) => srv.state.db.first_user_session().ok().flatten(),
        _ => None,
    };

    let http_client = reqwest::Client::builder()
        .timeout(Duration::from_secs(10))
        .build()
        .expect("Failed to create HTTP client");

    let app_logs = Arc::new(Mutex::new(vec![format!(
        "[{}] Infinity: Online Revival started.",
        chrono::Local::now().format("%H:%M:%S")
    )]));

    #[cfg(windows)]
    let base_bridge = {
        let logs_for_base = Arc::clone(&app_logs);
        base_revival::ipc::spawn_embedded_bridge(
            base_revival::ipc::DEFAULT_PIPE_NAME.to_string(),
            base_revival::ipc::RemovalMode::Authentic,
            move |msg| {
                let ts = chrono::Local::now().format("%H:%M:%S");
                if let Ok(mut guard) = logs_for_base.lock() {
                    guard.push(format!("[{}] {}", ts, msg));
                    if guard.len() > 400 {
                        let excess = guard.len() - 400;
                        guard.drain(0..excess);
                    }
                }
            },
        )
    };

    let state = LauncherState {
        data_dir,
        config: Mutex::new(cfg),
        backend: Mutex::new(initial_backend),
        active_session: Mutex::new(initial_session),
        game_instances: Mutex::new(HashMap::new()),
        http_client,
        app_logs,
        #[cfg(windows)]
        base_bridge,
        artwork_cache: Mutex::new(base_revival::artwork::ArtworkCache::new()),
    };

    tauri::Builder::default()
        .manage(state)
        .invoke_handler(tauri::generate_handler![
            get_dashboard,
            get_logs,
            pick_game_folder,
            pick_file,
            save_settings,
            install_proxy_dll,
            uninstall_proxy_dll,
            launch_game_online,
            launch_solo_test_instance,
            register_account,
            login_account,
            update_display_name,
            list_toyboxes,
            publish_toybox,
            like_toybox,
            delete_toybox,
            list_friends,
            add_friend,
            remove_friend,
            list_sessions,
            create_session,
            find_session_by_code,
            delete_session,
            toggle_session_lock,
            list_online_clients,
            join_session_by_code,
            send_game_invite,
            poll_invites_and_actions,
            accept_game_invite,
            decline_game_invite,
            bring_window_to_front,
            get_base_status,
            set_base_settings,
            test_base_leds,
            rescan_base,
        ])
        .run(tauri::generate_context!())
        .expect("Failed to run Infinity: Online Revival");
}
