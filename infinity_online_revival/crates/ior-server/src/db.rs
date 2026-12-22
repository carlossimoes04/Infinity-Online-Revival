use anyhow::{anyhow, Context, Result};
use chrono::Utc;
use rusqlite::{params, Connection, OptionalExtension};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::path::{Path, PathBuf};
use std::sync::Mutex;
use uuid::Uuid;

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct UserAccount {
    pub id: i64,
    pub swid: String,
    pub username: String,
    pub display_name: String,
    pub email: String,
    pub created_at: i64,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct AuthSession {
    pub user: UserAccount,
    pub access_token: String,
    pub refresh_token: String,
    pub launcher_token: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ToyBoxRecord {
    pub id: String,
    pub name: String,
    pub description: String,
    pub creator_swid: String,
    pub creator_display_name: String,
    pub creator_platform_name: String,
    pub kind: String, // "toybox" | "game"
    pub is_public: bool,
    pub is_featured: bool,
    pub version: i32,
    pub likes_count: i64,
    pub downloads_count: i64,
    pub created_at: i64,
    pub updated_at: i64,
    pub file_path: Option<String>,
    pub file_size: i64,
    pub screenshot_path: Option<String>,
    pub screenshot_meta: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct FriendRecord {
    pub swid: String,
    pub username: String,
    pub display_name: String,
    pub status: String, // "accepted" | "pending_in" | "pending_out"
    pub network_id: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct SessionRoom {
    pub id: String,
    pub code: String,
    pub name: String,
    pub host_swid: String,
    pub host_name: String,
    pub host_addr: String,
    pub modpack_hash: String,
    pub max_players: i32,
    pub current_players: i32,
    pub is_locked: bool,
    pub is_private: bool,
    pub created_at: i64,
    pub updated_at: i64,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct InboxMessage {
    pub id: String,
    pub recipient_swid: String,
    pub sender_name: String,
    pub subject: String,
    pub body: String,
    pub created_at: i64,
    pub is_read: bool,
}

pub struct Database {
    conn: Mutex<Connection>,
    storage_dir: PathBuf,
}

fn hash_secret(salt: &str, secret: &str) -> String {
    let mut h = Sha256::new();
    h.update(salt.as_bytes());
    h.update(b":ior-v1:");
    h.update(secret.as_bytes());
    hex::encode(h.finalize())
}

fn generate_room_code() -> String {
    const CHARS: &[u8] = b"ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    let u = Uuid::new_v4();
    let bytes = u.as_bytes();
    let mut out = String::with_capacity(7);
    for i in 0..6 {
        if i == 3 {
            out.push('-');
        }
        out.push(CHARS[(bytes[i] as usize) % CHARS.len()] as char);
    }
    out
}

impl Database {
    pub fn open(data_dir: &Path) -> Result<Self> {
        std::fs::create_dir_all(data_dir)?;
        let storage_dir = data_dir.join("storage");
        std::fs::create_dir_all(storage_dir.join("toyboxes"))?;
        std::fs::create_dir_all(storage_dir.join("screenshots"))?;
        std::fs::create_dir_all(storage_dir.join("profiles"))?;

        let db_path = data_dir.join("ior.db");
        let conn = Connection::open(&db_path)
            .with_context(|| format!("Failed to open SQLite database at {}", db_path.display()))?;

        conn.execute_batch(
            "
            PRAGMA journal_mode = WAL;
            PRAGMA foreign_keys = ON;

            CREATE TABLE IF NOT EXISTS users (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                swid TEXT NOT NULL UNIQUE,
                username TEXT NOT NULL UNIQUE COLLATE NOCASE,
                display_name TEXT NOT NULL,
                email TEXT NOT NULL DEFAULT '',
                password_salt TEXT NOT NULL,
                password_hash TEXT NOT NULL,
                access_token TEXT NOT NULL,
                refresh_token TEXT NOT NULL,
                launcher_token TEXT NOT NULL,
                created_at INTEGER NOT NULL
            );

            CREATE TABLE IF NOT EXISTS toyboxes (
                id TEXT PRIMARY KEY,
                name TEXT NOT NULL,
                description TEXT NOT NULL DEFAULT '',
                creator_swid TEXT NOT NULL,
                creator_display_name TEXT NOT NULL,
                creator_platform_name TEXT NOT NULL DEFAULT 'PC',
                kind TEXT NOT NULL DEFAULT 'toybox',
                is_public INTEGER NOT NULL DEFAULT 1,
                is_featured INTEGER NOT NULL DEFAULT 0,
                version INTEGER NOT NULL DEFAULT 3,
                likes_count INTEGER NOT NULL DEFAULT 0,
                downloads_count INTEGER NOT NULL DEFAULT 0,
                created_at INTEGER NOT NULL,
                updated_at INTEGER NOT NULL,
                file_path TEXT,
                file_size INTEGER NOT NULL DEFAULT 0,
                screenshot_path TEXT,
                screenshot_meta TEXT
            );

            CREATE TABLE IF NOT EXISTS toybox_likes (
                toybox_id TEXT NOT NULL,
                user_swid TEXT NOT NULL,
                created_at INTEGER NOT NULL,
                PRIMARY KEY (toybox_id, user_swid)
            );

            CREATE TABLE IF NOT EXISTS friends (
                user_swid TEXT NOT NULL,
                friend_swid TEXT NOT NULL,
                status TEXT NOT NULL,
                created_at INTEGER NOT NULL,
                PRIMARY KEY (user_swid, friend_swid)
            );

            CREATE TABLE IF NOT EXISTS sessions (
                id TEXT PRIMARY KEY,
                code TEXT NOT NULL UNIQUE,
                name TEXT NOT NULL,
                host_swid TEXT NOT NULL,
                host_name TEXT NOT NULL,
                host_addr TEXT NOT NULL DEFAULT '',
                modpack_hash TEXT NOT NULL DEFAULT '',
                max_players INTEGER NOT NULL DEFAULT 4,
                current_players INTEGER NOT NULL DEFAULT 1,
                is_locked INTEGER NOT NULL DEFAULT 0,
                is_private INTEGER NOT NULL DEFAULT 1,
                created_at INTEGER NOT NULL,
                updated_at INTEGER NOT NULL
            );

            CREATE TABLE IF NOT EXISTS inbox_messages (
                id TEXT PRIMARY KEY,
                recipient_swid TEXT NOT NULL,
                sender_name TEXT NOT NULL,
                subject TEXT NOT NULL,
                body TEXT NOT NULL,
                created_at INTEGER NOT NULL,
                is_read INTEGER NOT NULL DEFAULT 0
            );
            ",
        )?;

        // Non-destructive column migration for existing databases
        let _ = conn.execute("ALTER TABLE toyboxes ADD COLUMN screenshot_meta TEXT", []);

        let db = Self {
            conn: Mutex::new(conn),
            storage_dir,
        };
        db.seed_defaults()?;
        db.migrate_legacy_uploads()?;
        Ok(db)
    }

    pub fn storage_dir(&self) -> &Path {
        &self.storage_dir
    }

    fn seed_defaults(&self) -> Result<()> {
        let count: i64 = {
            let conn = self.conn.lock().unwrap();
            conn.query_row("SELECT COUNT(*) FROM users", [], |r| r.get(0))?
        };
        if count == 0 {
            let player = self.register_user("Player1", "Player1", "devpass", "player1@ior.local")?;
            let _ = self.add_inbox_message(
                &player.user.swid,
                "Infinity: Online Revival",
                "Welcome to Infinity: Online Revival!",
                "Your local server is active. Publish worlds in-game via Submit to Disney or manage everything in the app.",
            );
        }
        Ok(())
    }

    /// Automatically upgrades any raw gzipped-multipart .bin Toy Boxes captured by v0.1.0
    /// into full playable .json + .dds Toy Boxes, and removes unplayable 0-byte dummy seeds.
    fn migrate_legacy_uploads(&self) -> Result<()> {
        // Remove empty 0-byte dummy seed if present
        {
            let conn = self.conn.lock().unwrap();
            let _ = conn.execute(
                "DELETE FROM toyboxes WHERE file_size = 0 AND file_path IS NULL AND name = 'Hub de Boas-Vindas — Online Revival'",
                [],
            );
        }

        let legacy: Vec<(String, String, bool)> = {
            let conn = self.conn.lock().unwrap();
            let mut stmt = conn.prepare(
                "SELECT id, file_path, is_public FROM toyboxes WHERE file_path LIKE '%.bin'",
            )?;
            let rows = stmt
                .query_map([], |r| Ok((r.get(0)?, r.get(1)?, r.get::<_, i32>(2)? != 0)))?
                .collect::<std::result::Result<Vec<_>, _>>()?;
            rows
        };

        for (id, rel_bin, is_public) in legacy {
            let bin_full = self.storage_dir.join("toyboxes").join(&rel_bin);
            let Ok(raw) = std::fs::read(&bin_full) else {
                continue;
            };
            let Ok(parsed) = crate::ugc::parse_di3_toybox_upload(&raw, None) else {
                continue;
            };

            let json_rel = format!("{}.json", id);
            let json_bytes = serde_json::to_vec(&parsed.toybox_json)?;
            std::fs::write(self.storage_dir.join("toyboxes").join(&json_rel), &json_bytes)?;

            let mut ss_rel: Option<String> = None;
            if let Some(ss) = &parsed.screenshot_bytes {
                let rel = format!("{}.dds", id);
                std::fs::write(self.storage_dir.join("screenshots").join(&rel), ss)?;
                ss_rel = Some(rel);
            }

            let conn = self.conn.lock().unwrap();
            conn.execute(
                "UPDATE toyboxes
                 SET name = ?1, description = ?2, kind = ?3, version = ?4,
                     is_featured = ?5, file_path = ?6, file_size = ?7,
                     screenshot_path = COALESCE(?8, screenshot_path),
                     screenshot_meta = COALESCE(?9, screenshot_meta)
                 WHERE id = ?10",
                params![
                    parsed.name,
                    parsed.description,
                    parsed.kind,
                    parsed.version,
                    if is_public { 1 } else { 0 },
                    json_rel,
                    json_bytes.len() as i64,
                    ss_rel,
                    parsed.screenshot_info,
                    id
                ],
            )?;
            let _ = std::fs::remove_file(&bin_full);
        }
        Ok(())
    }

    pub fn register_user(
        &self,
        username: &str,
        display_name: &str,
        password: &str,
        email: &str,
    ) -> Result<AuthSession> {
        let username = username.trim();
        let display_name = if display_name.trim().is_empty() {
            username
        } else {
            display_name.trim()
        };
        if username.len() < 2 || username.len() > 32 {
            return Err(anyhow!("Username must be between 2 and 32 characters."));
        }
        if password.len() < 3 {
            return Err(anyhow!("Password must be at least 3 characters."));
        }

        let swid = format!("{{{}}}", Uuid::new_v4().to_string().to_uppercase());
        let salt = Uuid::new_v4().to_string();
        let pw_hash = hash_secret(&salt, password);
        let access_token = format!("ior_acc_{}", Uuid::new_v4().simple());
        let refresh_token = format!("ior_ref_{}", Uuid::new_v4().simple());
        let launcher_token = format!("ior_tok_{}", Uuid::new_v4().simple());
        let now = Utc::now().timestamp();

        let conn = self.conn.lock().unwrap();
        conn.execute(
            "INSERT INTO users (swid, username, display_name, email, password_salt, password_hash, access_token, refresh_token, launcher_token, created_at)
             VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10)",
            params![
                swid,
                username,
                display_name,
                email.trim(),
                salt,
                pw_hash,
                access_token,
                refresh_token,
                launcher_token,
                now
            ],
        )
        .map_err(|e| anyhow!("Could not create account (username already exists?): {}", e))?;

        let id = conn.last_insert_rowid();
        Ok(AuthSession {
            user: UserAccount {
                id,
                swid,
                username: username.to_string(),
                display_name: display_name.to_string(),
                email: email.trim().to_string(),
                created_at: now,
            },
            access_token,
            refresh_token,
            launcher_token,
        })
    }

    pub fn authenticate(&self, username: &str, password_or_token: &str) -> Result<AuthSession> {
        let conn = self.conn.lock().unwrap();
        let row = conn
            .query_row(
                "SELECT id, swid, username, display_name, email, password_salt, password_hash, access_token, refresh_token, launcher_token, created_at
                 FROM users WHERE username = ?1 COLLATE NOCASE",
                params![username.trim()],
                |r| {
                    Ok((
                        r.get::<_, i64>(0)?,
                        r.get::<_, String>(1)?,
                        r.get::<_, String>(2)?,
                        r.get::<_, String>(3)?,
                        r.get::<_, String>(4)?,
                        r.get::<_, String>(5)?,
                        r.get::<_, String>(6)?,
                        r.get::<_, String>(7)?,
                        r.get::<_, String>(8)?,
                        r.get::<_, String>(9)?,
                        r.get::<_, i64>(10)?,
                    ))
                },
            )
            .optional()?;

        let Some((id, swid, uname, dname, email, salt, pw_hash, access_token, refresh_token, launcher_token, created_at)) = row else {
            return Err(anyhow!("User '{}' not found.", username));
        };

        let valid_password = hash_secret(&salt, password_or_token) == pw_hash;
        let valid_launcher_token = !launcher_token.is_empty() && password_or_token == launcher_token;
        if !valid_password && !valid_launcher_token {
            return Err(anyhow!("Invalid password or token."));
        }

        Ok(AuthSession {
            user: UserAccount {
                id,
                swid,
                username: uname,
                display_name: dname,
                email,
                created_at,
            },
            access_token,
            refresh_token,
            launcher_token,
        })
    }

    pub fn user_by_access_token(&self, token: &str) -> Result<Option<UserAccount>> {
        let conn = self.conn.lock().unwrap();
        conn.query_row(
            "SELECT id, swid, username, display_name, email, created_at FROM users WHERE access_token = ?1",
            params![token],
            |r| {
                Ok(UserAccount {
                    id: r.get(0)?,
                    swid: r.get(1)?,
                    username: r.get(2)?,
                    display_name: r.get(3)?,
                    email: r.get(4)?,
                    created_at: r.get(5)?,
                })
            },
        )
        .optional()
        .map_err(Into::into)
    }

    pub fn user_by_swid(&self, swid: &str) -> Result<Option<UserAccount>> {
        let conn = self.conn.lock().unwrap();
        conn.query_row(
            "SELECT id, swid, username, display_name, email, created_at FROM users WHERE swid = ?1",
            params![swid],
            |r| {
                Ok(UserAccount {
                    id: r.get(0)?,
                    swid: r.get(1)?,
                    username: r.get(2)?,
                    display_name: r.get(3)?,
                    email: r.get(4)?,
                    created_at: r.get(5)?,
                })
            },
        )
        .optional()
        .map_err(Into::into)
    }

    pub fn user_by_username(&self, username: &str) -> Result<Option<UserAccount>> {
        let conn = self.conn.lock().unwrap();
        conn.query_row(
            "SELECT id, swid, username, display_name, email, created_at FROM users WHERE username = ?1 COLLATE NOCASE",
            params![username.trim()],
            |r| {
                Ok(UserAccount {
                    id: r.get(0)?,
                    swid: r.get(1)?,
                    username: r.get(2)?,
                    display_name: r.get(3)?,
                    email: r.get(4)?,
                    created_at: r.get(5)?,
                })
            },
        )
        .optional()
        .map_err(Into::into)
    }

    pub fn ensure_user_session(
        &self,
        username: &str,
        display_name: &str,
        password: &str,
    ) -> Result<AuthSession> {
        {
            let conn = self.conn.lock().unwrap();
            let existing = conn
                .query_row(
                    "SELECT id, swid, username, display_name, email, access_token, refresh_token, launcher_token, created_at
                     FROM users WHERE username = ?1 COLLATE NOCASE",
                    params![username.trim()],
                    |r| {
                        Ok(AuthSession {
                            user: UserAccount {
                                id: r.get(0)?,
                                swid: r.get(1)?,
                                username: r.get(2)?,
                                display_name: r.get(3)?,
                                email: r.get(4)?,
                                created_at: r.get(8)?,
                            },
                            access_token: r.get(5)?,
                            refresh_token: r.get(6)?,
                            launcher_token: r.get(7)?,
                        })
                    },
                )
                .optional()?;
            if let Some(sess) = existing {
                return Ok(sess);
            }
        }
        self.register_user(username, display_name, password, "")
    }

    pub fn first_user_session(&self) -> Result<Option<AuthSession>> {
        let conn = self.conn.lock().unwrap();
        conn.query_row(
            "SELECT id, swid, username, display_name, email, access_token, refresh_token, launcher_token, created_at
             FROM users ORDER BY id ASC LIMIT 1",
            [],
            |r| {
                Ok(AuthSession {
                    user: UserAccount {
                        id: r.get(0)?,
                        swid: r.get(1)?,
                        username: r.get(2)?,
                        display_name: r.get(3)?,
                        email: r.get(4)?,
                        created_at: r.get(8)?,
                    },
                    access_token: r.get(5)?,
                    refresh_token: r.get(6)?,
                    launcher_token: r.get(7)?,
                })
            },
        )
        .optional()
        .map_err(Into::into)
    }

    pub fn list_users(&self) -> Result<Vec<UserAccount>> {
        let conn = self.conn.lock().unwrap();
        let mut stmt = conn.prepare(
            "SELECT id, swid, username, display_name, email, created_at FROM users ORDER BY id ASC",
        )?;
        let rows = stmt
            .query_map([], |r| {
                Ok(UserAccount {
                    id: r.get(0)?,
                    swid: r.get(1)?,
                    username: r.get(2)?,
                    display_name: r.get(3)?,
                    email: r.get(4)?,
                    created_at: r.get(5)?,
                })
            })?
            .collect::<std::result::Result<Vec<_>, _>>()?;
        Ok(rows)
    }

    pub fn update_display_name(&self, swid: &str, new_name: &str) -> Result<()> {
        let conn = self.conn.lock().unwrap();
        conn.execute(
            "UPDATE users SET display_name = ?1 WHERE swid = ?2",
            params![new_name.trim(), swid],
        )?;
        Ok(())
    }

    // --- Toy Boxes (UGC) ---
    #[allow(clippy::too_many_arguments)]
    pub fn create_toybox(
        &self,
        name: &str,
        description: &str,
        creator_swid: &str,
        creator_display_name: &str,
        is_public: bool,
        is_featured: bool,
        binary_data: Option<&[u8]>,
        screenshot_data: Option<&[u8]>,
    ) -> Result<ToyBoxRecord> {
        let id = Uuid::new_v4().simple().to_string();
        let now = Utc::now().timestamp();

        let (file_path, file_size) = if let Some(bytes) = binary_data {
            let rel = format!("{}.bin", id);
            let full = self.storage_dir.join("toyboxes").join(&rel);
            std::fs::write(&full, bytes)?;
            (Some(rel), bytes.len() as i64)
        } else {
            (None, 0)
        };

        let screenshot_path = if let Some(bytes) = screenshot_data {
            let rel = format!("{}.png", id);
            let full = self.storage_dir.join("screenshots").join(&rel);
            std::fs::write(&full, bytes)?;
            Some(rel)
        } else {
            None
        };

        let conn = self.conn.lock().unwrap();
        conn.execute(
            "INSERT INTO toyboxes (id, name, description, creator_swid, creator_display_name, creator_platform_name, kind, is_public, is_featured, version, likes_count, downloads_count, created_at, updated_at, file_path, file_size, screenshot_path, screenshot_meta)
             VALUES (?1, ?2, ?3, ?4, ?5, 'PC', 'toybox', ?6, ?7, 3, 0, 0, ?8, ?8, ?9, ?10, ?11, NULL)",
            params![
                id,
                name.trim(),
                description.trim(),
                creator_swid,
                creator_display_name,
                if is_public { 1 } else { 0 },
                if is_featured { 1 } else { 0 },
                now,
                file_path,
                file_size,
                screenshot_path
            ],
        )?;

        Ok(ToyBoxRecord {
            id,
            name: name.trim().to_string(),
            description: description.trim().to_string(),
            creator_swid: creator_swid.to_string(),
            creator_display_name: creator_display_name.to_string(),
            creator_platform_name: "PC".to_string(),
            kind: "toybox".to_string(),
            is_public,
            is_featured,
            version: 3,
            likes_count: 0,
            downloads_count: 0,
            created_at: now,
            updated_at: now,
            file_path,
            file_size,
            screenshot_path,
            screenshot_meta: None,
        })
    }

    #[allow(clippy::too_many_arguments)]
    pub fn save_parsed_toybox(
        &self,
        existing_id: Option<&str>,
        parsed: &crate::ugc::ParsedToyBoxUpload,
        creator_swid: &str,
        creator_display_name: &str,
        is_public: bool,
        is_featured: bool,
    ) -> Result<ToyBoxRecord> {
        let id = existing_id
            .map(|s| s.to_string())
            .unwrap_or_else(|| Uuid::new_v4().simple().to_string());
        let now = Utc::now().timestamp();

        let json_rel = format!("{}.json", id);
        let json_bytes = serde_json::to_vec(&parsed.toybox_json)?;
        std::fs::write(self.storage_dir.join("toyboxes").join(&json_rel), &json_bytes)?;
        let file_size = json_bytes.len() as i64;

        let screenshot_path = if let Some(ss_bytes) = &parsed.screenshot_bytes {
            let rel = format!("{}.dds", id);
            std::fs::write(self.storage_dir.join("screenshots").join(&rel), ss_bytes)?;
            Some(rel)
        } else {
            None
        };

        let conn = self.conn.lock().unwrap();
        let exists: bool = conn
            .query_row("SELECT 1 FROM toyboxes WHERE id = ?1", params![id], |_| Ok(true))
            .optional()?
            .unwrap_or(false);

        if exists {
            conn.execute(
                "UPDATE toyboxes
                 SET name = ?1, description = ?2, kind = ?3, version = ?4,
                     is_public = ?5, is_featured = ?6, updated_at = ?7,
                     file_path = ?8, file_size = ?9,
                     screenshot_path = COALESCE(?10, screenshot_path),
                     screenshot_meta = COALESCE(?11, screenshot_meta)
                 WHERE id = ?12",
                params![
                    parsed.name,
                    parsed.description,
                    parsed.kind,
                    parsed.version,
                    if is_public { 1 } else { 0 },
                    if is_featured { 1 } else { 0 },
                    now,
                    json_rel,
                    file_size,
                    screenshot_path,
                    parsed.screenshot_info,
                    id
                ],
            )?;
        } else {
            conn.execute(
                "INSERT INTO toyboxes (id, name, description, creator_swid, creator_display_name, creator_platform_name, kind, is_public, is_featured, version, likes_count, downloads_count, created_at, updated_at, file_path, file_size, screenshot_path, screenshot_meta)
                 VALUES (?1, ?2, ?3, ?4, ?5, 'PC', ?6, ?7, ?8, ?9, 0, 0, ?10, ?10, ?11, ?12, ?13, ?14)",
                params![
                    id,
                    parsed.name,
                    parsed.description,
                    creator_swid,
                    creator_display_name,
                    parsed.kind,
                    if is_public { 1 } else { 0 },
                    if is_featured { 1 } else { 0 },
                    parsed.version,
                    now,
                    json_rel,
                    file_size,
                    screenshot_path,
                    parsed.screenshot_info
                ],
            )?;
        }
        drop(conn);
        self.get_toybox(&id)?.ok_or_else(|| anyhow!("Failed to reload saved Toy Box"))
    }

    pub fn list_toyboxes(
        &self,
        public_only: Option<bool>,
        creator_swid: Option<&str>,
        featured_only: bool,
        search_term: Option<&str>,
        sort_field: &str,
        sort_desc: bool,
        page: usize,
        page_size: usize,
    ) -> Result<(Vec<ToyBoxRecord>, i64)> {
        let order_col = match sort_field {
            "likes.count" | "likes" => "likes_count",
            "downloads.count" | "downloads" => "downloads_count",
            "name" => "name COLLATE NOCASE",
            _ => "updated_at",
        };
        let order_dir = if sort_desc { "DESC" } else { "ASC" };

        let mut where_clauses = vec!["1=1".to_string()];
        let mut bound: Vec<String> = Vec::new();

        if let Some(pub_flag) = public_only {
            where_clauses.push(format!("is_public = {}", if pub_flag { 1 } else { 0 }));
        }
        if let Some(swid) = creator_swid {
            bound.push(swid.to_string());
            where_clauses.push(format!("creator_swid = ?{} COLLATE NOCASE", bound.len()));
        }
        if featured_only {
            where_clauses.push("is_featured = 1".to_string());
        }
        if let Some(term) = search_term {
            let t = term.trim();
            if !t.is_empty() {
                bound.push(format!("%{}%", t));
                let idx = bound.len();
                where_clauses.push(format!("(name LIKE ?{0} OR description LIKE ?{0} OR creator_display_name LIKE ?{0})", idx));
            }
        }

        let where_sql = where_clauses.join(" AND ");
        let conn = self.conn.lock().unwrap();

        let count_sql = format!("SELECT COUNT(*) FROM toyboxes WHERE {}", where_sql);
        let total: i64 = conn.query_row(
            &count_sql,
            rusqlite::params_from_iter(bound.iter()),
            |r| r.get(0),
        )?;

        let limit = page_size.clamp(1, 100);
        let offset = page.saturating_sub(1) * limit;
        let query_sql = format!(
            "SELECT id, name, description, creator_swid, creator_display_name, creator_platform_name, kind, is_public, is_featured, version, likes_count, downloads_count, created_at, updated_at, file_path, file_size, screenshot_path, screenshot_meta
             FROM toyboxes WHERE {} ORDER BY {} {} LIMIT {} OFFSET {}",
            where_sql, order_col, order_dir, limit, offset
        );
        let mut stmt = conn.prepare(&query_sql)?;
        let rows = stmt
            .query_map(rusqlite::params_from_iter(bound.iter()), |r| {
                Ok(ToyBoxRecord {
                    id: r.get(0)?,
                    name: r.get(1)?,
                    description: r.get(2)?,
                    creator_swid: r.get(3)?,
                    creator_display_name: r.get(4)?,
                    creator_platform_name: r.get(5)?,
                    kind: r.get(6)?,
                    is_public: r.get::<_, i32>(7)? != 0,
                    is_featured: r.get::<_, i32>(8)? != 0,
                    version: r.get(9)?,
                    likes_count: r.get(10)?,
                    downloads_count: r.get(11)?,
                    created_at: r.get(12)?,
                    updated_at: r.get(13)?,
                    file_path: r.get(14)?,
                    file_size: r.get(15)?,
                    screenshot_path: r.get(16)?,
                    screenshot_meta: r.get(17)?,
                })
            })?
            .collect::<std::result::Result<Vec<_>, _>>()?;

        Ok((rows, total))
    }

    pub fn get_toybox(&self, id: &str) -> Result<Option<ToyBoxRecord>> {
        let conn = self.conn.lock().unwrap();
        conn.query_row(
            "SELECT id, name, description, creator_swid, creator_display_name, creator_platform_name, kind, is_public, is_featured, version, likes_count, downloads_count, created_at, updated_at, file_path, file_size, screenshot_path, screenshot_meta
             FROM toyboxes WHERE id = ?1",
            params![id],
            |r| {
                Ok(ToyBoxRecord {
                    id: r.get(0)?,
                    name: r.get(1)?,
                    description: r.get(2)?,
                    creator_swid: r.get(3)?,
                    creator_display_name: r.get(4)?,
                    creator_platform_name: r.get(5)?,
                    kind: r.get(6)?,
                    is_public: r.get::<_, i32>(7)? != 0,
                    is_featured: r.get::<_, i32>(8)? != 0,
                    version: r.get(9)?,
                    likes_count: r.get(10)?,
                    downloads_count: r.get(11)?,
                    created_at: r.get(12)?,
                    updated_at: r.get(13)?,
                    file_path: r.get(14)?,
                    file_size: r.get(15)?,
                    screenshot_path: r.get(16)?,
                    screenshot_meta: r.get(17)?,
                })
            },
        )
        .optional()
        .map_err(Into::into)
    }

    pub fn increment_download(&self, id: &str) -> Result<()> {
        let conn = self.conn.lock().unwrap();
        conn.execute(
            "UPDATE toyboxes SET downloads_count = downloads_count + 1 WHERE id = ?1",
            params![id],
        )?;
        Ok(())
    }

    pub fn like_toybox(&self, toybox_id: &str, user_swid: &str) -> Result<i64> {
        let conn = self.conn.lock().unwrap();
        let now = Utc::now().timestamp();
        let inserted = conn.execute(
            "INSERT OR IGNORE INTO toybox_likes (toybox_id, user_swid, created_at) VALUES (?1, ?2, ?3)",
            params![toybox_id, user_swid, now],
        )?;
        if inserted > 0 {
            conn.execute(
                "UPDATE toyboxes SET likes_count = likes_count + 1 WHERE id = ?1",
                params![toybox_id],
            )?;
        }
        let count: i64 = conn.query_row(
            "SELECT likes_count FROM toyboxes WHERE id = ?1",
            params![toybox_id],
            |r| r.get(0),
        )?;
        Ok(count)
    }

    pub fn delete_toybox(&self, id: &str) -> Result<()> {
        if let Some(tb) = self.get_toybox(id)? {
            if let Some(rel) = tb.file_path {
                let _ = std::fs::remove_file(self.storage_dir.join("toyboxes").join(rel));
            }
            if let Some(rel) = tb.screenshot_path {
                let _ = std::fs::remove_file(self.storage_dir.join("screenshots").join(rel));
            }
        }
        let conn = self.conn.lock().unwrap();
        conn.execute("DELETE FROM toybox_likes WHERE toybox_id = ?1", params![id])?;
        conn.execute("DELETE FROM toyboxes WHERE id = ?1", params![id])?;
        Ok(())
    }

    // --- Friends ---
    pub fn add_friend_by_username(&self, user_swid: &str, friend_username: &str) -> Result<FriendRecord> {
        let conn = self.conn.lock().unwrap();
        let target: Option<(i64, String, String, String)> = conn
            .query_row(
                "SELECT id, swid, username, display_name FROM users WHERE username = ?1 COLLATE NOCASE",
                params![friend_username.trim()],
                |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?, r.get(3)?)),
            )
            .optional()?;

        let Some((fid, fswid, funame, fdname)) = target else {
            return Err(anyhow!("Player '{}' not found on this server.", friend_username));
        };
        if fswid == user_swid {
            return Err(anyhow!("You cannot add yourself as a friend."));
        }
        let now = Utc::now().timestamp();
        conn.execute(
            "INSERT OR REPLACE INTO friends (user_swid, friend_swid, status, created_at) VALUES (?1, ?2, 'accepted', ?3)",
            params![user_swid, fswid, now],
        )?;
        conn.execute(
            "INSERT OR REPLACE INTO friends (user_swid, friend_swid, status, created_at) VALUES (?1, ?2, 'accepted', ?3)",
            params![fswid, user_swid, now],
        )?;

        Ok(FriendRecord {
            swid: fswid,
            username: funame,
            display_name: fdname,
            status: "accepted".to_string(),
            network_id: format!("10000{}", fid),
        })
    }

    pub fn remove_friend(&self, user_swid: &str, friend_swid: &str) -> Result<()> {
        let conn = self.conn.lock().unwrap();
        conn.execute(
            "DELETE FROM friends WHERE (user_swid = ?1 AND friend_swid = ?2) OR (user_swid = ?2 AND friend_swid = ?1)",
            params![user_swid, friend_swid],
        )?;
        Ok(())
    }

    pub fn list_friends(&self, user_swid: &str) -> Result<Vec<FriendRecord>> {
        let conn = self.conn.lock().unwrap();
        let mut stmt = conn.prepare(
            "SELECT u.id, u.swid, u.username, u.display_name, f.status
             FROM friends f
             JOIN users u ON u.swid = f.friend_swid
             WHERE f.user_swid = ?1
             ORDER BY u.display_name COLLATE NOCASE ASC",
        )?;
        let rows = stmt
            .query_map(params![user_swid], |r| {
                let id: i64 = r.get(0)?;
                Ok(FriendRecord {
                    swid: r.get(1)?,
                    username: r.get(2)?,
                    display_name: r.get(3)?,
                    status: r.get(4)?,
                    network_id: format!("10000{}", id),
                })
            })?
            .collect::<std::result::Result<Vec<_>, _>>()?;
        Ok(rows)
    }

    // --- Private & Public Multiplayer Sessions ---
    pub fn create_session(
        &self,
        name: &str,
        host_swid: &str,
        host_name: &str,
        host_addr: &str,
        modpack_hash: &str,
        max_players: i32,
        is_private: bool,
    ) -> Result<SessionRoom> {
        let id = Uuid::new_v4().simple().to_string();
        let code = generate_room_code();
        let now = Utc::now().timestamp();
        let conn = self.conn.lock().unwrap();
        conn.execute(
            "INSERT INTO sessions (id, code, name, host_swid, host_name, host_addr, modpack_hash, max_players, current_players, is_locked, is_private, created_at, updated_at)
             VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, 1, 0, ?9, ?10, ?10)",
            params![
                id,
                code,
                name.trim(),
                host_swid,
                host_name,
                host_addr.trim(),
                modpack_hash.trim(),
                max_players.clamp(2, 4),
                if is_private { 1 } else { 0 },
                now
            ],
        )?;
        Ok(SessionRoom {
            id,
            code,
            name: name.trim().to_string(),
            host_swid: host_swid.to_string(),
            host_name: host_name.to_string(),
            host_addr: host_addr.trim().to_string(),
            modpack_hash: modpack_hash.trim().to_string(),
            max_players: max_players.clamp(2, 4),
            current_players: 1,
            is_locked: false,
            is_private,
            created_at: now,
            updated_at: now,
        })
    }

    pub fn list_sessions(&self, include_private_for_swid: Option<&str>) -> Result<Vec<SessionRoom>> {
        let conn = self.conn.lock().unwrap();
        let mut stmt = conn.prepare(
            "SELECT id, code, name, host_swid, host_name, host_addr, modpack_hash, max_players, current_players, is_locked, is_private, created_at, updated_at
             FROM sessions
             WHERE is_private = 0 OR host_swid = ?1
             ORDER BY updated_at DESC",
        )?;
        let swid = include_private_for_swid.unwrap_or("");
        let rows = stmt
            .query_map(params![swid], |r| {
                Ok(SessionRoom {
                    id: r.get(0)?,
                    code: r.get(1)?,
                    name: r.get(2)?,
                    host_swid: r.get(3)?,
                    host_name: r.get(4)?,
                    host_addr: r.get(5)?,
                    modpack_hash: r.get(6)?,
                    max_players: r.get(7)?,
                    current_players: r.get(8)?,
                    is_locked: r.get::<_, i32>(9)? != 0,
                    is_private: r.get::<_, i32>(10)? != 0,
                    created_at: r.get(11)?,
                    updated_at: r.get(12)?,
                })
            })?
            .collect::<std::result::Result<Vec<_>, _>>()?;
        Ok(rows)
    }

    pub fn find_session_by_code(&self, code: &str) -> Result<Option<SessionRoom>> {
        let conn = self.conn.lock().unwrap();
        conn.query_row(
            "SELECT id, code, name, host_swid, host_name, host_addr, modpack_hash, max_players, current_players, is_locked, is_private, created_at, updated_at
             FROM sessions WHERE UPPER(code) = UPPER(?1)",
            params![code.trim()],
            |r| {
                Ok(SessionRoom {
                    id: r.get(0)?,
                    code: r.get(1)?,
                    name: r.get(2)?,
                    host_swid: r.get(3)?,
                    host_name: r.get(4)?,
                    host_addr: r.get(5)?,
                    modpack_hash: r.get(6)?,
                    max_players: r.get(7)?,
                    current_players: r.get(8)?,
                    is_locked: r.get::<_, i32>(9)? != 0,
                    is_private: r.get::<_, i32>(10)? != 0,
                    created_at: r.get(11)?,
                    updated_at: r.get(12)?,
                })
            },
        )
        .optional()
        .map_err(Into::into)
    }

    pub fn toggle_session_lock(&self, id: &str) -> Result<SessionRoom> {
        let now = Utc::now().timestamp();
        {
            let conn = self.conn.lock().unwrap();
            let updated = conn.execute(
                "UPDATE sessions SET is_locked = CASE WHEN is_locked = 0 THEN 1 ELSE 0 END, updated_at = ?1 WHERE id = ?2",
                params![now, id],
            )?;
            if updated == 0 {
                return Err(anyhow!("Session not found."));
            }
        }
        self.get_session_by_id(id)?
            .ok_or_else(|| anyhow!("Session not found."))
    }

    pub fn get_session_by_id(&self, id: &str) -> Result<Option<SessionRoom>> {
        let conn = self.conn.lock().unwrap();
        conn.query_row(
            "SELECT id, code, name, host_swid, host_name, host_addr, modpack_hash, max_players, current_players, is_locked, is_private, created_at, updated_at
             FROM sessions WHERE id = ?1",
            params![id],
            |r| {
                Ok(SessionRoom {
                    id: r.get(0)?,
                    code: r.get(1)?,
                    name: r.get(2)?,
                    host_swid: r.get(3)?,
                    host_name: r.get(4)?,
                    host_addr: r.get(5)?,
                    modpack_hash: r.get(6)?,
                    max_players: r.get(7)?,
                    current_players: r.get(8)?,
                    is_locked: r.get::<_, i32>(9)? != 0,
                    is_private: r.get::<_, i32>(10)? != 0,
                    created_at: r.get(11)?,
                    updated_at: r.get(12)?,
                })
            },
        )
        .optional()
        .map_err(Into::into)
    }

    pub fn bump_session_players(&self, id: &str, delta: i32) -> Result<Option<SessionRoom>> {
        let now = Utc::now().timestamp();
        {
            let conn = self.conn.lock().unwrap();
            conn.execute(
                "UPDATE sessions
                 SET current_players = MAX(1, MIN(max_players, current_players + ?1)),
                     updated_at = ?2
                 WHERE id = ?3",
                params![delta, now, id],
            )?;
        }
        self.get_session_by_id(id)
    }

    pub fn delete_session(&self, id: &str) -> Result<()> {
        let conn = self.conn.lock().unwrap();
        conn.execute("DELETE FROM sessions WHERE id = ?1", params![id])?;
        Ok(())
    }

    // --- Inbox ---
    pub fn add_inbox_message(
        &self,
        recipient_swid: &str,
        sender_name: &str,
        subject: &str,
        body: &str,
    ) -> Result<InboxMessage> {
        let id = Uuid::new_v4().simple().to_string();
        let now = Utc::now().timestamp();
        let conn = self.conn.lock().unwrap();
        conn.execute(
            "INSERT INTO inbox_messages (id, recipient_swid, sender_name, subject, body, created_at, is_read)
             VALUES (?1, ?2, ?3, ?4, ?5, ?6, 0)",
            params![id, recipient_swid, sender_name, subject, body, now],
        )?;
        Ok(InboxMessage {
            id,
            recipient_swid: recipient_swid.to_string(),
            sender_name: sender_name.to_string(),
            subject: subject.to_string(),
            body: body.to_string(),
            created_at: now,
            is_read: false,
        })
    }

    pub fn list_inbox(&self, recipient_swid: &str) -> Result<Vec<InboxMessage>> {
        let conn = self.conn.lock().unwrap();
        let mut stmt = conn.prepare(
            "SELECT id, recipient_swid, sender_name, subject, body, created_at, is_read
             FROM inbox_messages WHERE recipient_swid = ?1 ORDER BY created_at DESC LIMIT 50",
        )?;
        let rows = stmt
            .query_map(params![recipient_swid], |r| {
                Ok(InboxMessage {
                    id: r.get(0)?,
                    recipient_swid: r.get(1)?,
                    sender_name: r.get(2)?,
                    subject: r.get(3)?,
                    body: r.get(4)?,
                    created_at: r.get(5)?,
                    is_read: r.get::<_, i32>(6)? != 0,
                })
            })?
            .collect::<std::result::Result<Vec<_>, _>>()?;
        Ok(rows)
    }

    // --- Profile binary sync (unlocks & stats) ---
    pub fn save_profile_blob(&self, swid: &str, kind: &str, data: &[u8]) -> Result<()> {
        let safe_swid: String = swid
            .chars()
            .filter(|c| c.is_ascii_alphanumeric() || *c == '-')
            .collect();
        let path = self
            .storage_dir
            .join("profiles")
            .join(format!("{}_{}.bin", safe_swid, kind));
        std::fs::write(path, data)?;
        Ok(())
    }
}
