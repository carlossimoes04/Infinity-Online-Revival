use chrono::Utc;
use serde::{Deserialize, Serialize};
use std::collections::{HashMap, VecDeque};
use std::sync::atomic::{AtomicU32, Ordering};
use std::sync::{Arc, Mutex};

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(tag = "cmd", rename_all = "snake_case")]
pub enum ClientCommand {
    HostAccept {
        cookie: u32,
        peer_name: String,
        session_code: String,
    },
    JoinSession {
        host_ip: String,
        host_port: u16,
        cookie: u32,
        session_name: String,
        session_code: String,
        mode: String,
    },
    ShowInvitePopup {
        invite_id: u32,
        from_name: String,
        session_code: String,
        session_name: String,
    },
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct GameInvite {
    pub id: u32,
    pub from_username: String,
    pub from_display_name: String,
    pub from_swid: String,
    pub to_username: String,
    pub to_display_name: String,
    pub to_swid: String,
    pub session_id: String,
    pub session_code: String,
    pub session_name: String,
    pub created_at_unix: i64,
    pub status: String, // "pending" | "accepted" | "declined"
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct LauncherUiAction {
    pub action: String, // "open_invite_picker" | "show_toast"
    pub message: String,
    pub from_username: String,
    pub instance_id: u32,
    pub created_at_unix: i64,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct OnlineClientView {
    pub key: String,
    pub username: String,
    pub display_name: String,
    pub swid: String,
    pub instance_id: u32,
    pub udp_port: u16,
    pub remote_ip: String,
    pub server_host_seen: String,
    pub in_world: bool,
    pub last_seen_unix: i64,
}

#[derive(Debug, Clone)]
struct LiveClientEntry {
    view: OnlineClientView,
    commands: VecDeque<ClientCommand>,
}

#[derive(Clone)]
pub struct SignalingHub {
    clients: Arc<Mutex<HashMap<String, LiveClientEntry>>>,
    invites: Arc<Mutex<HashMap<u32, GameInvite>>>,
    ui_actions: Arc<Mutex<HashMap<String, VecDeque<LauncherUiAction>>>>,
    cookie_seq: Arc<AtomicU32>,
    invite_seq: Arc<AtomicU32>,
}

impl Default for SignalingHub {
    fn default() -> Self {
        Self::new()
    }
}

impl SignalingHub {
    pub fn new() -> Self {
        let seed = ((Utc::now().timestamp_millis() as u32) % 20000) + 2000;
        Self {
            clients: Arc::new(Mutex::new(HashMap::new())),
            invites: Arc::new(Mutex::new(HashMap::new())),
            ui_actions: Arc::new(Mutex::new(HashMap::new())),
            cookie_seq: Arc::new(AtomicU32::new(seed)),
            invite_seq: Arc::new(AtomicU32::new(1001)),
        }
    }

    /// Generates a positive NATNeg cookie in [1000..30000] (matching DI3's native rand(0..0x7FFF) range).
    pub fn next_cookie(&self) -> u32 {
        let v = self.cookie_seq.fetch_add(1, Ordering::Relaxed);
        1000 + (v % 29000)
    }

    pub fn make_key(username: &str, instance_id: u32) -> String {
        format!("{}#{}", username.trim().to_ascii_lowercase(), instance_id.max(1))
    }

    pub fn heartbeat_and_pop(
        &self,
        username: &str,
        display_name: &str,
        swid: &str,
        instance_id: u32,
        udp_port: u16,
        remote_ip: &str,
        server_host_seen: &str,
    ) -> Option<ClientCommand> {
        let key = Self::make_key(username, instance_id);
        let now = Utc::now().timestamp();
        let mut map = self.clients.lock().unwrap();
        let entry = map.entry(key.clone()).or_insert_with(|| LiveClientEntry {
            view: OnlineClientView {
                key,
                username: username.to_string(),
                display_name: display_name.to_string(),
                swid: swid.to_string(),
                instance_id: instance_id.max(1),
                udp_port,
                remote_ip: remote_ip.to_string(),
                server_host_seen: server_host_seen.to_string(),
                in_world: udp_port > 0,
                last_seen_unix: now,
            },
            commands: VecDeque::new(),
        });

        entry.view.username = username.to_string();
        entry.view.display_name = display_name.to_string();
        if !swid.is_empty() {
            entry.view.swid = swid.to_string();
        }
        entry.view.udp_port = udp_port;
        entry.view.in_world = udp_port > 0;
        if !remote_ip.is_empty() {
            entry.view.remote_ip = remote_ip.to_string();
        }
        if !server_host_seen.is_empty() {
            entry.view.server_host_seen = server_host_seen.to_string();
        }
        entry.view.last_seen_unix = now;

        entry.commands.pop_front()
    }

    pub fn list_online(&self) -> Vec<OnlineClientView> {
        let now = Utc::now().timestamp();
        let mut map = self.clients.lock().unwrap();
        map.retain(|_, v| now - v.view.last_seen_unix <= 15);
        let mut list: Vec<OnlineClientView> = map.values().map(|e| e.view.clone()).collect();
        list.sort_by(|a, b| a.instance_id.cmp(&b.instance_id).then(a.username.cmp(&b.username)));
        list
    }

    pub fn find_host_client(&self, host_swid: &str, host_name: &str) -> Option<OnlineClientView> {
        let list = self.list_online();
        // Prefer an instance already hosting in a Toy Box (udp_port > 0)
        list.iter()
            .filter(|c| {
                (!host_swid.is_empty() && c.swid == host_swid)
                    || c.username.eq_ignore_ascii_case(host_name)
                    || c.display_name.eq_ignore_ascii_case(host_name)
            })
            .max_by_key(|c| (c.udp_port > 0, c.last_seen_unix))
            .cloned()
    }

    pub fn find_joining_client(
        &self,
        username: Option<&str>,
        instance_id: Option<u32>,
        exclude_key: &str,
    ) -> Option<OnlineClientView> {
        let list = self.list_online();
        if let Some(u) = username.filter(|s| !s.trim().is_empty()) {
            let target_u = u.trim();
            if let Some(inst) = instance_id {
                let exact_key = Self::make_key(target_u, inst);
                if let Some(c) = list.iter().find(|c| c.key == exact_key && c.key != exclude_key) {
                    return Some(c.clone());
                }
            }
            if let Some(c) = list
                .iter()
                .find(|c| (c.username.eq_ignore_ascii_case(target_u) || c.display_name.eq_ignore_ascii_case(target_u)) && c.key != exclude_key)
            {
                return Some(c.clone());
            }
        }
        // Fallback: pick any other online game instance that isn't the host
        list.into_iter().find(|c| c.key != exclude_key)
    }

    pub fn enqueue(&self, client_key: &str, cmd: ClientCommand) -> bool {
        let mut map = self.clients.lock().unwrap();
        if let Some(entry) = map.get_mut(client_key) {
            entry.commands.push_back(cmd);
            return true;
        }
        false
    }

    pub fn create_invite(
        &self,
        from_username: &str,
        from_display_name: &str,
        from_swid: &str,
        to_username: &str,
        to_display_name: &str,
        to_swid: &str,
        session_id: &str,
        session_code: &str,
        session_name: &str,
    ) -> GameInvite {
        let now = Utc::now().timestamp();
        let id = self.invite_seq.fetch_add(1, Ordering::Relaxed);
        let inv = GameInvite {
            id,
            from_username: from_username.to_string(),
            from_display_name: from_display_name.to_string(),
            from_swid: from_swid.to_string(),
            to_username: to_username.to_string(),
            to_display_name: to_display_name.to_string(),
            to_swid: to_swid.to_string(),
            session_id: session_id.to_string(),
            session_code: session_code.to_string(),
            session_name: session_name.to_string(),
            created_at_unix: now,
            status: "pending".to_string(),
        };
        let mut map = self.invites.lock().unwrap();
        // Prune invites older than 10 minutes
        map.retain(|_, v| now - v.created_at_unix < 600);
        // Replace any older pending invite between the same pair so user isn't spammed
        for existing in map.values_mut() {
            if existing.status == "pending"
                && existing.from_username.eq_ignore_ascii_case(from_username)
                && existing.to_username.eq_ignore_ascii_case(to_username)
            {
                existing.status = "superseded".to_string();
            }
        }
        map.insert(id, inv.clone());
        inv
    }

    pub fn get_invite(&self, id: u32) -> Option<GameInvite> {
        let map = self.invites.lock().unwrap();
        map.get(&id).cloned()
    }

    pub fn set_invite_status(&self, id: u32, status: &str) -> Option<GameInvite> {
        let mut map = self.invites.lock().unwrap();
        if let Some(inv) = map.get_mut(&id) {
            inv.status = status.to_string();
            return Some(inv.clone());
        }
        None
    }

    pub fn list_pending_invites_for(&self, usernames: &[String]) -> Vec<GameInvite> {
        let now = Utc::now().timestamp();
        let mut map = self.invites.lock().unwrap();
        map.retain(|_, v| now - v.created_at_unix < 600);
        let mut out: Vec<GameInvite> = map
            .values()
            .filter(|v| {
                v.status == "pending"
                    && (usernames.is_empty()
                        || usernames.iter().any(|u| {
                            v.to_username.eq_ignore_ascii_case(u)
                                || v.to_display_name.eq_ignore_ascii_case(u)
                        }))
            })
            .cloned()
            .collect();
        out.sort_by_key(|v| v.id);
        out
    }

    pub fn find_all_clients_for_user(&self, username: &str, swid: &str) -> Vec<OnlineClientView> {
        let list = self.list_online();
        list.into_iter()
            .filter(|c| {
                (!swid.is_empty() && c.swid == swid)
                    || c.username.eq_ignore_ascii_case(username)
                    || c.display_name.eq_ignore_ascii_case(username)
            })
            .collect()
    }

    pub fn push_ui_action(&self, username: &str, instance_id: u32, action: &str, message: &str) {
        let key = username.trim().to_ascii_lowercase();
        let now = Utc::now().timestamp();
        let mut map = self.ui_actions.lock().unwrap();
        let q = map.entry(key).or_default();
        q.push_back(LauncherUiAction {
            action: action.to_string(),
            message: message.to_string(),
            from_username: username.to_string(),
            instance_id,
            created_at_unix: now,
        });
        while q.len() > 16 {
            q.pop_front();
        }
    }

    pub fn pop_ui_actions_for(&self, usernames: &[String]) -> Vec<LauncherUiAction> {
        let now = Utc::now().timestamp();
        let mut map = self.ui_actions.lock().unwrap();
        let mut out = Vec::new();
        for u in usernames {
            let key = u.trim().to_ascii_lowercase();
            if let Some(q) = map.get_mut(&key) {
                while let Some(a) = q.pop_front() {
                    if now - a.created_at_unix <= 30 {
                        out.push(a);
                    }
                }
            }
        }
        out
    }
}
