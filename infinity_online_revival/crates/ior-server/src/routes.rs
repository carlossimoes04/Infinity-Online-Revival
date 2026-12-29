use crate::db::{Database, ToyBoxRecord};
use crate::natneg_relay::{resolve_ipv4_host, NatNegRelayHandle};
use crate::signaling::{ClientCommand, SignalingHub};
use axum::{
    body::Bytes,
    extract::{ConnectInfo, Path as AxumPath, Query, State},
    http::{HeaderMap, HeaderValue, StatusCode},
    response::{IntoResponse, Response},
    routing::{delete, get, post, put},
    Json, Router,
};
use serde::Deserialize;
use serde_json::{json, Value};
use std::collections::HashMap;
use std::net::{Ipv4Addr, SocketAddr};
use std::sync::{Arc, Mutex};
use tower_http::cors::{Any, CorsLayer};

#[derive(Clone)]
pub struct PlaySetSnapshot {
    pub generation: u64,
    pub playset_id: String,
    pub zone_name: String,
    pub layer: String,
    pub content_encoding: String,
    pub payload: Bytes,
    pub updated_at_ms: i64,
}

#[derive(Clone)]
pub struct AppState {
    pub db: Arc<Database>,
    pub public_base_url: Arc<String>,
    pub natneg_host: Arc<String>,
    pub public_host: Arc<String>,
    pub recent_events: Arc<Mutex<Vec<String>>>,
    pub natneg: NatNegRelayHandle,
    pub signaling: SignalingHub,
    pub snapshots: Arc<Mutex<HashMap<String, PlaySetSnapshot>>>,
}

impl AppState {
    pub fn push_event(&self, line: String) {
        let mut guard = self.recent_events.lock().unwrap();
        let ts = chrono::Local::now().format("%H:%M:%S").to_string();
        guard.push(format!("[{}] {}", ts, line));
        if guard.len() > 200 {
            let excess = guard.len() - 200;
            guard.drain(0..excess);
        }
    }
}

fn extract_request_host_name(headers: &HeaderMap) -> Option<String> {
    let raw = headers
        .get("x-forwarded-host")
        .or_else(|| headers.get("host"))
        .and_then(|v| v.to_str().ok())?;
    let first = raw.split(',').next()?.trim();
    if first.is_empty() || first.to_ascii_lowercase().contains("disney.com") {
        return None;
    }
    let host_only = if first.starts_with('[') {
        first.split(']').next()?.trim_start_matches('[')
    } else if let Some((h, _port)) = first.rsplit_once(':') {
        h
    } else {
        first
    };
    let clean = host_only.trim();
    if clean.is_empty() {
        None
    } else {
        Some(clean.to_string())
    }
}

fn non_loopback_ipv4_from_host(host: &str) -> Option<Ipv4Addr> {
    let ip = resolve_ipv4_host(host)?;
    if !ip.is_loopback() && !ip.is_unspecified() {
        Some(ip)
    } else {
        None
    }
}

fn extract_bearer_token(headers: &HeaderMap) -> Option<String> {
    let raw = headers.get("authorization")?.to_str().ok()?;
    for part in raw.split(',') {
        let trimmed = part.trim();
        if let Some(rest) = trimmed.strip_prefix("BEARER ").or_else(|| trimmed.strip_prefix("Bearer ")) {
            return Some(rest.trim().to_string());
        }
        if let Some(rest) = trimmed.strip_prefix("AuthZ ") {
            if !rest.starts_with("DI-") {
                return Some(rest.trim().to_string());
            }
        }
    }
    None
}

fn resolve_user_swid(state: &AppState, headers: &HeaderMap) -> Option<String> {
    if let Some(tok) = extract_bearer_token(headers) {
        if let Ok(Some(u)) = state.db.user_by_access_token(&tok) {
            return Some(u.swid);
        }
    }
    state
        .db
        .first_user_session()
        .ok()
        .flatten()
        .map(|s| s.user.swid)
}

fn toybox_to_di3_json(tb: &ToyBoxRecord) -> Value {
    json!({
        "_id": tb.id,
        "name": tb.name,
        "desc": tb.description,
        "_creatorId": tb.creator_swid,
        "creator_display_name": tb.creator_display_name,
        "creator_platform_name": tb.creator_platform_name,
        "type": tb.kind,
        "last_update_time": tb.updated_at,
        "creation_time": tb.created_at,
        "version": tb.version,
        "likes": { "count": tb.likes_count },
        "downloads": { "count": tb.downloads_count },
        "shared": tb.is_public,
        "user_can_like": true,
        "hasTextToy": false,
        "leaderboard_id": "",
        "video_id": "",
        "_status": 1,
        "genres": []
    })
}

pub fn build_router(state: AppState) -> Router {
    let cors = CorsLayer::new()
        .allow_origin(Any)
        .allow_methods(Any)
        .allow_headers(Any);

    Router::new()
        // --- Health & IOR Management API ---
        .route("/api/v1/health", get(api_health))
        .route("/api/v1/auth/register", post(api_register))
        .route("/api/v1/auth/login", post(api_login))
        .route("/api/v1/auth/display_name", post(api_update_display_name))
        .route("/api/v1/toyboxes", get(api_list_toyboxes).post(api_create_toybox))
        .route("/api/v1/toyboxes/:id/like", post(api_like_toybox))
        .route("/api/v1/toyboxes/:id", delete(api_delete_toybox))
        .route("/api/v1/friends", get(api_list_friends).post(api_add_friend))
        .route("/api/v1/friends/:swid", delete(api_remove_friend))
        .route("/api/v1/sessions", get(api_list_sessions).post(api_create_session))
        .route("/api/v1/sessions/code/:code", get(api_find_session_code))
        .route("/api/v1/sessions/:code/join", post(api_join_session_code))
        .route(
            "/api/v1/sessions/:code/snapshot",
            get(api_get_session_snapshot)
                .post(api_upload_session_snapshot)
                .delete(api_delete_session_snapshot),
        )
        .route("/api/v1/sessions/:id/lock", post(api_toggle_session_lock))
        .route("/api/v1/sessions/:id", delete(api_delete_session))
        .route("/api/v1/invites/send", post(api_send_invite))
        .route("/api/v1/invites/pending", get(api_pending_invites))
        .route("/api/v1/invites/:id/accept", post(api_accept_invite))
        .route("/api/v1/invites/:id/decline", post(api_decline_invite))
        .route("/api/v1/client/poll", get(api_client_poll))
        .route("/api/v1/client/ui_action", post(api_client_ui_action))
        .route("/api/v1/clients", get(api_list_clients))
        // --- Disney Infinity 3.0 Native Game Endpoints ---
        .route("/coregames/config/v1/infinity3/steam/", get(di3_bootstrap_config))
        .route("/coregames/config/v1/infinity3/steam", get(di3_bootstrap_config))
        .route("/coregames/did/v3/authenticate", post(di3_authenticate))
        .route("/coregames/did/v3/*rest", post(di3_authenticate).get(di3_ok_stub))
        .route("/infinity/access/v1", get(di3_access))
        .route("/infinity/profile/v2/steam/platforms", get(di3_profile_platforms))
        .route("/infinity/profile/v2/steam/import/*file", get(di3_profile_import_not_found))
        .route("/infinity/profile/v2/steam/unlocks", put(di3_profile_put_unlocks).post(di3_profile_put_unlocks))
        .route("/infinity/profile/v2/steam/stats", put(di3_profile_put_stats).post(di3_profile_put_stats))
        .route("/infinity/entitlement/v1/steam", get(di3_entitlements))
        .route("/infinity/entitlement/v1/steam/sparks", get(di3_sparks).post(di3_sparks))
        .route("/infinity/ugc/v2/steam/public/toybox", get(di3_ugc_public_list).post(di3_ugc_upload_public))
        .route("/infinity/ugc/v2/steam/private/toybox", get(di3_ugc_private_list).post(di3_ugc_upload_private))
        .route("/infinity/ugc/v2/steam/public/toybox/:id", get(di3_ugc_download).put(di3_ugc_update_public))
        .route("/infinity/ugc/v2/steam/private/toybox/:id", get(di3_ugc_download).put(di3_ugc_update_private))
        .route("/infinity/ugc/v2/steam/public/toybox/:id/screenshot", get(di3_ugc_screenshot))
        .route("/infinity/ugc/v2/steam/private/toybox/:id/screenshot", get(di3_ugc_screenshot))
        .route("/infinity/ugc/v2/steam/public/toybox/:id/like", post(di3_ugc_like))
        .route("/infinity/ugc/v2/steam/special/scopes", get(di3_ugc_special_scopes))
        .route("/coregames/friends/v1/steam", get(di3_friends_list))
        .route("/UMFrontier/guests/:swid/inboxes/1/messages", get(di3_inbox_messages))
        .route("/coregames/sessions/v1/", get(di3_sessions_list).post(di3_sessions_create))
        .route("/coregames/sessions/v1/*rest", get(di3_sessions_list).post(di3_sessions_create).put(di3_ok_stub).delete(di3_ok_stub))
        .fallback(di3_fallback)
        .layer(cors)
        .with_state(state)
}

// ---------------------------------------------------------------------------
// Native Disney Infinity 3.0 Protocol Handlers
// ---------------------------------------------------------------------------

async fn di3_bootstrap_config(
    State(state): State<AppState>,
    headers: HeaderMap,
) -> Json<Value> {
    let dynamic_base = headers
        .get("host")
        .and_then(|h| h.to_str().ok())
        .filter(|h| !h.is_empty() && !h.contains("disney.com"))
        .map(|h| format!("http://{}", h));
    let base_owned = dynamic_base.unwrap_or_else(|| state.public_base_url.as_str().trim_end_matches('/').to_string());
    let base = base_owned.trim_end_matches('/');
    state.push_event(format!("GAME -> GET /coregames/config/v1/infinity3/steam/ (base={})", base));
    Json(json!({
        "url_cg_did_auth": format!("{}/coregames/did/v3/", base),
        "url_cg_friends": format!("{}/coregames/friends/v1/steam", base),
        "url_cg_p2p_session": format!("{}/coregames/sessions/v1/", base),
        "url_cg_matchmaking": format!("{}/coregames/matchmaking/v1", base),
        "url_inf_ugc": format!("{}/infinity/ugc/v2/steam/", base),
        "url_inf_save": format!("{}/infinity/save/v1/steam/", base),
        "url_inf_profile": format!("{}/infinity/profile/v2/steam/", base),
        "url_inf_access": format!("{}/infinity/access/v1", base),
        "url_inf_entitlement": format!("{}/infinity/entitlement/v1/steam", base),
        "url_inf_ticker": format!("{}/infinity/ticker/v1/steam/", base),
        "url_inf_leaderboard": format!("{}/infinity/leaderboard/v1/steam/", base),
        "url_inf_moderation": format!("{}/infinity/moderation/v1", base),
        "url_inf_prestige": format!("{}/infinity/prestige/v1", base),
        "url_inf_videolist": format!("{}/infinity/videolist/v1/", base),
        "url_inf_magic_band": format!("{}/infinity/magicband/v1/", base),
        "url_inf_ums": format!("{}/UMFrontier/", base),
        "url_activity_stream_social": format!("{}/disneynetwork/activitystream/v2/", base),
        "url_activity_stream_icons": format!("{}/infinity3cdn/as", base),
        "url_activity_stream_links": format!("{}/", base),
        "url_ums_icons": format!("{}/infinity3cdn/ums", base),
        "url_social_report_player": format!("{}/gxtools/report/v2/queue", base),
        "url_cg_bi": format!("{}/datatech/log/v1/batch", base),
        "url_cdn_posters": format!("{}/infinity3cdn/posters", base),
        "url_prestige_icons": format!("{}/infinity3cdn/prestige", base),
        "url_web_disney_shop": format!("{}/pc-shop", base),
        "domain_cg_natneg": state.natneg_host.as_str(),
        "big_endians": ["wiiu", "ps3", "x360"]
    }))
}

#[derive(Deserialize)]
struct DidAuthRequest {
    username: Option<String>,
    login_username: Option<String>,
    password: Option<String>,
}

async fn di3_authenticate(
    State(state): State<AppState>,
    Json(req): Json<DidAuthRequest>,
) -> Response {
    let uname = req
        .username
        .or(req.login_username)
        .unwrap_or_else(|| "Player1".to_string());
    let secret = req.password.unwrap_or_default();

    let auth = match state.db.authenticate(&uname, &secret) {
        Ok(s) => s,
        Err(_) => {
            // Fallback only if local dev account exists and secret matches nothing -> reject cleanly
            state.push_event(format!("GAME -> AUTH FALHOU para '{}'", uname));
            return (
                StatusCode::UNAUTHORIZED,
                Json(json!({ "code": "INVALID_CREDENTIALS", "error": "Invalid username or token" })),
            )
                .into_response();
        }
    };

    state.push_event(format!("GAME -> AUTH OK ({})", auth.user.display_name));
    // Exact keys parsed by DisneyInfinity3.exe @ 0x01337800 (MUST NOT include "code" or "error" on success!)
    Json(json!({
        "access_token": auth.access_token,
        "refresh_token": auth.refresh_token,
        "swid": auth.user.swid,
        "username": auth.user.username,
        "login_username": auth.user.username,
        "displayName": auth.user.display_name,
        "first_name": auth.user.display_name,
        "last_name": "Revival",
        "email": auth.user.email,
        "date_of_birth": "1995-01-01",
        "age": 30,
        "ageBand": "ADULT",
        "countryCodeDetected": "PT",
        "gender": "M"
    }))
    .into_response()
}

async fn di3_access() -> Json<Value> {
    Json(json!({ "status": "online", "allowed": true, "maintenance": false }))
}

async fn di3_profile_platforms() -> Json<Value> {
    Json(json!([]))
}

async fn di3_profile_import_not_found() -> (StatusCode, Json<Value>) {
    (StatusCode::NOT_FOUND, Json(json!({ "error": "not_found" })))
}

async fn di3_profile_put_unlocks(
    State(state): State<AppState>,
    headers: HeaderMap,
    body: Bytes,
) -> Json<Value> {
    if let Some(swid) = resolve_user_swid(&state, &headers) {
        let _ = state.db.save_profile_blob(&swid, "unlocks", &body);
        state.push_event(format!("GAME -> PUT /profile/unlocks ({} B)", body.len()));
    }
    Json(json!({ "status": "ok" }))
}

async fn di3_profile_put_stats(
    State(state): State<AppState>,
    headers: HeaderMap,
    body: Bytes,
) -> Json<Value> {
    if let Some(swid) = resolve_user_swid(&state, &headers) {
        let _ = state.db.save_profile_blob(&swid, "stats", &body);
        state.push_event(format!("GAME -> PUT /profile/stats ({} B)", body.len()));
    }
    Json(json!({ "status": "ok" }))
}

async fn di3_entitlements() -> Json<Value> {
    Json(json!({ "inventory_items": [], "inventory_items_gained": [] }))
}

async fn di3_sparks() -> Json<Value> {
    Json(json!({}))
}

fn decode_creator_param(q: &HashMap<String, String>) -> Option<String> {
    let raw = q.get("creators")?.trim();
    if raw.is_empty() {
        return None;
    }
    // Disney Infinity double-URL-encodes SWIDs (e.g. %257B...%257D -> %7B...%7D after Axum decode)
    let first = urlencoding::decode(raw)
        .map(|s| s.into_owned())
        .unwrap_or_else(|_| raw.to_string());
    let decoded = if first.contains('%') {
        urlencoding::decode(&first)
            .map(|s| s.into_owned())
            .unwrap_or(first)
    } else {
        first
    };
    let clean = decoded.split(',').next().unwrap_or("").trim().to_string();
    if clean.is_empty() { None } else { Some(clean) }
}

async fn di3_ugc_public_list(
    State(state): State<AppState>,
    Query(q): Query<HashMap<String, String>>,
) -> Json<Value> {
    let page = q.get("page").and_then(|v| v.parse().ok()).unwrap_or(1);
    let page_size = q.get("page_size").and_then(|v| v.parse().ok()).unwrap_or(50);
    let sort_field = q.get("sort_field").map(|s| s.as_str()).unwrap_or("last_update_time");
    let sort_desc = q.get("sort_direction").map(|s| s != "asc").unwrap_or(true);
    let featured = q.get("isFeatured").map(|s| s == "true").unwrap_or(false);
    let term = q.get("term").map(|s| s.as_str());
    let creators = decode_creator_param(&q);

    let (items, total) = state
        .db
        .list_toyboxes(Some(true), creators.as_deref(), featured, term, sort_field, sort_desc, page, page_size)
        .unwrap_or_default();

    state.push_event(format!(
        "GAME -> GET /ugc/public/toybox (sort={}, featured={}, found={})",
        sort_field, featured, total
    ));
    let mapped: Vec<Value> = items.iter().map(toybox_to_di3_json).collect();
    Json(json!({
        "total_count": total,
        "items": mapped
    }))
}

async fn di3_ugc_private_list(
    State(state): State<AppState>,
    headers: HeaderMap,
    Query(q): Query<HashMap<String, String>>,
) -> Json<Value> {
    let page = q.get("page").and_then(|v| v.parse().ok()).unwrap_or(1);
    let page_size = q.get("page_size").and_then(|v| v.parse().ok()).unwrap_or(50);
    let sort_field = q.get("sort_field").map(|s| s.as_str()).unwrap_or("name");
    let sort_desc = q.get("sort_direction").map(|s| s == "desc").unwrap_or(false);
    let my_swid = resolve_user_swid(&state, &headers);
    let requested_creator = decode_creator_param(&q);

    // When Community Content -> Friends -> <Friend> queries with creators=<friend_swid>,
    // return ONLY that friend's shared Toy Boxes (both public & private) instead of the caller's own!
    let is_friend_browse = match (&requested_creator, &my_swid) {
        (Some(req), Some(me)) => !req.eq_ignore_ascii_case(me),
        (Some(_), None) => true,
        _ => false,
    };
    let target_creator = requested_creator.as_deref().or(my_swid.as_deref());
    let public_filter = if is_friend_browse { None } else { Some(false) };

    let (items, total) = state
        .db
        .list_toyboxes(public_filter, target_creator, false, None, sort_field, sort_desc, page, page_size)
        .unwrap_or_default();

    state.push_event(format!(
        "GAME -> GET /ugc/private/toybox ({}found={})",
        if is_friend_browse { "friend, " } else { "" },
        total
    ));
    let mapped: Vec<Value> = items.iter().map(toybox_to_di3_json).collect();
    Json(json!({
        "total_count": total,
        "items": mapped
    }))
}

async fn di3_ugc_upload_public(
    State(state): State<AppState>,
    headers: HeaderMap,
    body: Bytes,
) -> Response {
    handle_di3_ugc_upload(state, headers, body, true, None).await
}

async fn di3_ugc_upload_private(
    State(state): State<AppState>,
    headers: HeaderMap,
    body: Bytes,
) -> Response {
    handle_di3_ugc_upload(state, headers, body, false, None).await
}

async fn di3_ugc_update_public(
    State(state): State<AppState>,
    AxumPath(id): AxumPath<String>,
    headers: HeaderMap,
    body: Bytes,
) -> Response {
    handle_di3_ugc_upload(state, headers, body, true, Some(id)).await
}

async fn di3_ugc_update_private(
    State(state): State<AppState>,
    AxumPath(id): AxumPath<String>,
    headers: HeaderMap,
    body: Bytes,
) -> Response {
    handle_di3_ugc_upload(state, headers, body, false, Some(id)).await
}

async fn handle_di3_ugc_upload(
    state: AppState,
    headers: HeaderMap,
    body: Bytes,
    is_public: bool,
    existing_id: Option<String>,
) -> Response {
    let swid = resolve_user_swid(&state, &headers).unwrap_or_default();
    let display = state
        .db
        .user_by_swid(&swid)
        .ok()
        .flatten()
        .map(|u| u.display_name)
        .unwrap_or_else(|| "Player1".to_string());

    let content_type = headers
        .get("content-type")
        .and_then(|v| v.to_str().ok());

    match crate::ugc::parse_di3_toybox_upload(&body, content_type) {
        Ok(parsed) => {
            let has_ss = parsed.screenshot_bytes.as_ref().map(|b| b.len()).unwrap_or(0);
            match state.db.save_parsed_toybox(
                existing_id.as_deref(),
                &parsed,
                &swid,
                &display,
                is_public,
                is_public, // public Toy Boxes automatically appear in Featured tab
            ) {
                Ok(tb) => {
                    state.push_event(format!(
                        "GAME -> UPLOAD OK '{}' ({}, JSON={} B, DDS={} B)",
                        tb.name,
                        if is_public { "Public" } else { "Private" },
                        tb.file_size,
                        has_ss
                    ));
                    Json(toybox_to_di3_json(&tb)).into_response()
                }
                Err(e) => {
                    state.push_event(format!("GAME -> UPLOAD DB ERROR: {}", e));
                    (StatusCode::INTERNAL_SERVER_ERROR, Json(json!({ "error": e.to_string() }))).into_response()
                }
            }
        }
        Err(e) => {
            state.push_event(format!("GAME -> UPLOAD PARSE ERROR ({} B): {}", body.len(), e));
            (StatusCode::BAD_REQUEST, Json(json!({ "error": e.to_string() }))).into_response()
        }
    }
}

async fn di3_ugc_download(
    State(state): State<AppState>,
    AxumPath(id): AxumPath<String>,
) -> Response {
    let Ok(Some(tb)) = state.db.get_toybox(&id) else {
        return (StatusCode::NOT_FOUND, Json(json!({ "error": "Toy Box not found" }))).into_response();
    };
    let Some(rel) = &tb.file_path else {
        return (StatusCode::NOT_FOUND, Json(json!({ "error": "Toy Box has no level data" }))).into_response();
    };
    let Ok(raw_bytes) = std::fs::read(state.db.storage_dir().join("toyboxes").join(rel)) else {
        return (StatusCode::NOT_FOUND, Json(json!({ "error": "Toy Box file is missing" }))).into_response();
    };

    let _ = state.db.increment_download(&id);
    let dl_count = tb.downloads_count + 1;

    // Parse stored Toy Box JSON (contains 'levels': setheader, slot0..N, setbody) and merge fresh server metadata
    let mut obj: Value = match serde_json::from_slice(&raw_bytes) {
        Ok(v) => v,
        Err(_) => {
            // Fallback: try parsing if it was still gzipped multipart
            match crate::ugc::parse_di3_toybox_upload(&raw_bytes, None) {
                Ok(p) => p.toybox_json,
                Err(_) => return (StatusCode::INTERNAL_SERVER_ERROR, Json(json!({ "error": "Invalid format" }))).into_response(),
            }
        }
    };

    if let Some(map) = obj.as_object_mut() {
        map.insert("_id".to_string(), json!(tb.id));
        map.insert("name".to_string(), json!(tb.name));
        map.insert("desc".to_string(), json!(tb.description));
        map.insert("_creatorId".to_string(), json!(tb.creator_swid));
        map.insert("creator_display_name".to_string(), json!(tb.creator_display_name));
        map.insert("creator_platform_name".to_string(), json!(tb.creator_platform_name));
        map.insert("shared".to_string(), json!(tb.is_public));
        map.insert("last_update_time".to_string(), json!(tb.updated_at));
        map.insert("creation_time".to_string(), json!(tb.created_at));
        map.insert("version".to_string(), json!(tb.version));
        map.insert("likes".to_string(), json!({ "count": tb.likes_count }));
        map.insert("downloads".to_string(), json!({ "count": dl_count }));
        map.insert("user_can_like".to_string(), json!(true));
    }

    let out_bytes = serde_json::to_vec(&obj).unwrap_or_default();
    state.push_event(format!(
        "GAME -> DOWNLOAD OK '{}' ({} B JSON, total downloads={})",
        tb.name,
        out_bytes.len(),
        dl_count
    ));

    let mut headers = HeaderMap::new();
    headers.insert("content-type", HeaderValue::from_static("application/json; charset=utf-8"));
    (StatusCode::OK, headers, out_bytes).into_response()
}

async fn di3_ugc_screenshot(
    State(state): State<AppState>,
    AxumPath(id): AxumPath<String>,
) -> Response {
    let Ok(Some(tb)) = state.db.get_toybox(&id) else {
        return StatusCode::NOT_FOUND.into_response();
    };
    let Some(rel) = tb.screenshot_path else {
        return StatusCode::NOT_FOUND.into_response();
    };
    let Ok(bytes) = std::fs::read(state.db.storage_dir().join("screenshots").join(&rel)) else {
        return StatusCode::NOT_FOUND.into_response();
    };
    let is_dds = rel.to_ascii_lowercase().ends_with(".dds");
    let meta = tb.screenshot_meta.unwrap_or_else(|| {
        json!({
            "filename": rel,
            "size": bytes.len(),
            "width": 512,
            "height": 288,
            "format": 0,
            "platform": 6
        })
        .to_string()
    });
    let mut headers = HeaderMap::new();
    headers.insert(
        "content-type",
        HeaderValue::from_static(if is_dds { "image/x-dds" } else { "image/png" }),
    );
    if let Ok(hv) = HeaderValue::from_str(&meta) {
        headers.insert("x-binary-metadata", hv);
    }
    (StatusCode::OK, headers, bytes).into_response()
}

async fn di3_ugc_like(
    State(state): State<AppState>,
    headers: HeaderMap,
    AxumPath(id): AxumPath<String>,
) -> Json<Value> {
    let swid = resolve_user_swid(&state, &headers).unwrap_or_default();
    let count = state.db.like_toybox(&id, &swid).unwrap_or(0);
    state.push_event(format!("GAME -> LIKE Toy Box {} (total={})", id, count));
    Json(json!({ "status": "ok", "likes": { "count": count } }))
}

async fn di3_ugc_special_scopes() -> Json<Value> {
    Json(json!({ "public": [], "private": [] }))
}

async fn di3_friends_list(
    State(state): State<AppState>,
    headers: HeaderMap,
) -> Json<Value> {
    let swid = resolve_user_swid(&state, &headers).unwrap_or_default();
    let friends = state.db.list_friends(&swid).unwrap_or_default();
    state.push_event(format!("GAME -> GET /friends (friends={})", friends.len()));
    let items: Vec<Value> = friends
        .iter()
        .map(|f| {
            json!({
                "network_id": f.network_id,
                "network_name": f.display_name,
                "swid": f.swid,
                "disney_name": f.display_name
            })
        })
        .collect();
    Json(json!({
        "page_size": 100,
        "page_count": 1,
        "total_items": items.len(),
        "items": items
    }))
}

async fn di3_inbox_messages(
    State(state): State<AppState>,
    AxumPath(raw_swid): AxumPath<String>,
) -> Json<Value> {
    let swid = urlencoding::decode(&raw_swid)
        .map(|s| s.into_owned())
        .unwrap_or(raw_swid);
    let msgs = state.db.list_inbox(&swid).unwrap_or_default();
    let mapped: Vec<Value> = msgs
        .iter()
        .map(|m| {
            json!({
                "id": m.id,
                "sender": m.sender_name,
                "subject": m.subject,
                "body": m.body,
                "timestamp": m.created_at,
                "read": m.is_read
            })
        })
        .collect();
    Json(json!({ "messages": mapped }))
}

async fn di3_sessions_list(
    State(state): State<AppState>,
    headers: HeaderMap,
) -> Json<Value> {
    let swid = resolve_user_swid(&state, &headers);
    let list = state.db.list_sessions(swid.as_deref()).unwrap_or_default();
    state.push_event(format!("GAME -> GET /coregames/sessions/v1/ (rooms={})", list.len()));
    Json(json!({ "sessions": list, "status": "OK" }))
}

async fn di3_sessions_create(
    State(state): State<AppState>,
    headers: HeaderMap,
    body: Bytes,
) -> Json<Value> {
    let swid = resolve_user_swid(&state, &headers).unwrap_or_default();
    let host_name = state
        .db
        .user_by_swid(&swid)
        .ok()
        .flatten()
        .map(|u| u.display_name)
        .unwrap_or_else(|| "Host".to_string());
    let name = format!("{}'s Session", host_name);
    state.push_event(format!("GAME -> POST /coregames/sessions/v1/ ({} B)", body.len()));
    match state.db.create_session(&name, &swid, &host_name, "", "", 4, true) {
        Ok(room) => Json(json!({ "status": "OK", "session": room })),
        Err(e) => Json(json!({ "status": "ERROR", "error": e.to_string() })),
    }
}

async fn di3_ok_stub() -> Json<Value> {
    Json(json!({ "status": "ok" }))
}

async fn di3_fallback(State(state): State<AppState>, uri: axum::http::Uri) -> Json<Value> {
    state.push_event(format!("GAME -> [CAPTURED] {}", uri));
    Json(json!({ "status": "ok", "captured": true, "path": uri.to_string() }))
}

// ---------------------------------------------------------------------------
// IOR Desktop / Community REST API (/api/v1/...)
// ---------------------------------------------------------------------------

async fn api_health(State(state): State<AppState>) -> Json<Value> {
    let users = state.db.list_users().map(|v| v.len()).unwrap_or(0);
    let (_, toyboxes) = state
        .db
        .list_toyboxes(None, None, false, None, "updated_at", true, 1, 1)
        .unwrap_or_default();
    let sessions = state.db.list_sessions(None).map(|v| v.len()).unwrap_or(0);
    let online_clients = state.signaling.list_online().len();
    let (relay_start, relay_end) = state.natneg.relay_port_range();
    Json(json!({
        "service": "Infinity: Online Revival",
        "version": env!("CARGO_PKG_VERSION"),
        "status": "online",
        "users": users,
        "toyboxes": toyboxes,
        "sessions": sessions,
        "natneg_port": state.natneg.natneg_port,
        "relay_port_range": [relay_start, relay_end],
        "public_host": state.public_host.as_str(),
        "online_clients": online_clients
    }))
}

#[derive(Deserialize)]
struct RegisterPayload {
    username: String,
    display_name: Option<String>,
    password: String,
    email: Option<String>,
}

async fn api_register(
    State(state): State<AppState>,
    Json(p): Json<RegisterPayload>,
) -> Response {
    match state.db.register_user(
        &p.username,
        p.display_name.as_deref().unwrap_or(&p.username),
        &p.password,
        p.email.as_deref().unwrap_or(""),
    ) {
        Ok(sess) => (StatusCode::CREATED, Json(json!(sess))).into_response(),
        Err(e) => (StatusCode::BAD_REQUEST, Json(json!({ "error": e.to_string() }))).into_response(),
    }
}

#[derive(Deserialize)]
struct LoginPayload {
    username: String,
    password: String,
}

async fn api_login(State(state): State<AppState>, Json(p): Json<LoginPayload>) -> Response {
    match state.db.authenticate(&p.username, &p.password) {
        Ok(sess) => Json(json!(sess)).into_response(),
        Err(e) => (StatusCode::UNAUTHORIZED, Json(json!({ "error": e.to_string() }))).into_response(),
    }
}

#[derive(Deserialize)]
struct UpdateDisplayNamePayload {
    new_name: String,
}

async fn api_update_display_name(
    State(state): State<AppState>,
    headers: HeaderMap,
    Json(p): Json<UpdateDisplayNamePayload>,
) -> Response {
    let Some(swid) = resolve_user_swid(&state, &headers) else {
        return (StatusCode::UNAUTHORIZED, Json(json!({ "error": "Invalid session." }))).into_response();
    };
    match state.db.update_display_name(&swid, &p.new_name) {
        Ok(_) => Json(json!({ "status": "ok", "display_name": p.new_name.trim() })).into_response(),
        Err(e) => (StatusCode::BAD_REQUEST, Json(json!({ "error": e.to_string() }))).into_response(),
    }
}

async fn api_list_toyboxes(
    State(state): State<AppState>,
    Query(q): Query<HashMap<String, String>>,
) -> Json<Value> {
    let term = q.get("q").map(|s| s.as_str());
    let sort = q.get("sort").map(|s| s.as_str()).unwrap_or("updated_at");
    let filter = q.get("filter").map(|s| s.as_str()).unwrap_or("all");
    let creator_swid = q.get("creator_swid").map(|s| s.as_str()).filter(|s| !s.is_empty());
    let (pub_opt, creator_opt, featured) = match filter {
        "featured" => (Some(true), None, true),
        "mine" => (None, creator_swid, false),
        "public" => (Some(true), None, false),
        _ => (None, None, false),
    };
    let (items, total) = state
        .db
        .list_toyboxes(pub_opt, creator_opt, featured, term, sort, true, 1, 100)
        .unwrap_or_default();
    Json(json!({ "total": total, "items": items }))
}

#[derive(Deserialize)]
struct CreateToyboxPayload {
    name: String,
    description: String,
    creator_swid: String,
    creator_display_name: String,
    is_public: bool,
}

async fn api_create_toybox(
    State(state): State<AppState>,
    Json(p): Json<CreateToyboxPayload>,
) -> Response {
    match state.db.create_toybox(
        &p.name,
        &p.description,
        &p.creator_swid,
        &p.creator_display_name,
        p.is_public,
        false,
        None,
        None,
    ) {
        Ok(tb) => (StatusCode::CREATED, Json(json!(tb))).into_response(),
        Err(e) => (StatusCode::BAD_REQUEST, Json(json!({ "error": e.to_string() }))).into_response(),
    }
}

async fn api_like_toybox(
    State(state): State<AppState>,
    headers: HeaderMap,
    AxumPath(id): AxumPath<String>,
) -> Json<Value> {
    let swid = resolve_user_swid(&state, &headers).unwrap_or_default();
    let count = state.db.like_toybox(&id, &swid).unwrap_or(0);
    Json(json!({ "likes_count": count }))
}

async fn api_delete_toybox(
    State(state): State<AppState>,
    AxumPath(id): AxumPath<String>,
) -> Json<Value> {
    let _ = state.db.delete_toybox(&id);
    Json(json!({ "deleted": true }))
}

async fn api_list_friends(
    State(state): State<AppState>,
    headers: HeaderMap,
) -> Json<Value> {
    let swid = resolve_user_swid(&state, &headers).unwrap_or_default();
    let items = state.db.list_friends(&swid).unwrap_or_default();
    Json(json!({ "friends": items }))
}

#[derive(Deserialize)]
struct AddFriendPayload {
    user_swid: String,
    friend_username: String,
}

async fn api_add_friend(
    State(state): State<AppState>,
    Json(p): Json<AddFriendPayload>,
) -> Response {
    match state.db.add_friend_by_username(&p.user_swid, &p.friend_username) {
        Ok(f) => Json(json!(f)).into_response(),
        Err(e) => (StatusCode::BAD_REQUEST, Json(json!({ "error": e.to_string() }))).into_response(),
    }
}

async fn api_remove_friend(
    State(state): State<AppState>,
    headers: HeaderMap,
    AxumPath(friend_swid): AxumPath<String>,
) -> Json<Value> {
    let swid = resolve_user_swid(&state, &headers).unwrap_or_default();
    let _ = state.db.remove_friend(&swid, &friend_swid);
    Json(json!({ "removed": true }))
}

async fn api_list_sessions(
    State(state): State<AppState>,
    headers: HeaderMap,
) -> Json<Value> {
    let swid = resolve_user_swid(&state, &headers);
    let rooms = state.db.list_sessions(swid.as_deref()).unwrap_or_default();
    Json(json!({ "sessions": rooms }))
}

#[derive(Deserialize)]
struct CreateSessionPayload {
    name: String,
    host_swid: String,
    host_name: String,
    host_addr: Option<String>,
    modpack_hash: Option<String>,
    max_players: Option<i32>,
    is_private: Option<bool>,
}

async fn api_create_session(
    State(state): State<AppState>,
    Json(p): Json<CreateSessionPayload>,
) -> Response {
    match state.db.create_session(
        &p.name,
        &p.host_swid,
        &p.host_name,
        p.host_addr.as_deref().unwrap_or(""),
        p.modpack_hash.as_deref().unwrap_or(""),
        p.max_players.unwrap_or(4),
        p.is_private.unwrap_or(true),
    ) {
        Ok(room) => (StatusCode::CREATED, Json(json!(room))).into_response(),
        Err(e) => (StatusCode::BAD_REQUEST, Json(json!({ "error": e.to_string() }))).into_response(),
    }
}

async fn api_find_session_code(
    State(state): State<AppState>,
    AxumPath(code): AxumPath<String>,
) -> Response {
    match state.db.find_session_by_code(&code) {
        Ok(Some(room)) => Json(json!(room)).into_response(),
        _ => (StatusCode::NOT_FOUND, Json(json!({ "error": "Room code not found." }))).into_response(),
    }
}

async fn api_delete_session(
    State(state): State<AppState>,
    AxumPath(id): AxumPath<String>,
) -> Json<Value> {
    let _ = state.db.delete_session(&id);
    Json(json!({ "deleted": true }))
}

async fn api_upload_session_snapshot(
    State(state): State<AppState>,
    AxumPath(code): AxumPath<String>,
    headers: HeaderMap,
    Query(q): Query<HashMap<String, String>>,
    body: Bytes,
) -> Response {
    const MAX_SNAPSHOT_BYTES: usize = 16 * 1024 * 1024;
    if body.len() > MAX_SNAPSHOT_BYTES {
        return (
            StatusCode::PAYLOAD_TOO_LARGE,
            Json(json!({ "error": "Snapshot exceeds 16 MiB limit." })),
        )
            .into_response();
    }

    let key = code.trim().to_ascii_uppercase();
    if key.is_empty() {
        return (
            StatusCode::BAD_REQUEST,
            Json(json!({ "error": "Session code is required." })),
        )
            .into_response();
    }

    let get_meta = |q_key: &str, h_key: &str, default_val: &str| -> String {
        q.get(q_key)
            .map(|s| s.trim().to_string())
            .filter(|s| !s.is_empty())
            .or_else(|| {
                headers
                    .get(h_key)
                    .and_then(|v| v.to_str().ok())
                    .map(|s| s.trim().to_string())
                    .filter(|s| !s.is_empty())
            })
            .unwrap_or_else(|| default_val.to_string())
    };

    let playset_id = get_meta("playset", "x-snapshot-playset", "");
    let zone_name = get_meta("zone", "x-snapshot-zone", "");
    let layer = get_meta("layer", "x-snapshot-layer", "full");
    let content_encoding = get_meta("encoding", "content-encoding", "identity");
    let size = body.len();

    let generation = {
        let mut guard = state.snapshots.lock().unwrap();
        let next_gen = guard
            .get(&key)
            .map(|prev| prev.generation.saturating_add(1))
            .unwrap_or(1);
        // Prevent unbounded memory growth if many transient rooms upload snapshots
        if guard.len() >= 64 && !guard.contains_key(&key) {
            if let Some(oldest_key) = guard
                .iter()
                .min_by_key(|(_, v)| v.updated_at_ms)
                .map(|(k, _)| k.clone())
            {
                guard.remove(&oldest_key);
            }
        }
        guard.insert(
            key.clone(),
            PlaySetSnapshot {
                generation: next_gen,
                playset_id: playset_id.clone(),
                zone_name: zone_name.clone(),
                layer: layer.clone(),
                content_encoding,
                payload: body,
                updated_at_ms: chrono::Utc::now().timestamp_millis(),
            },
        );
        next_gen
    };

    state.push_event(format!(
        "SNAPSHOT -> Room {} gen={} layer={} zone='{}' ({} bytes)",
        key, generation, layer, zone_name, size
    ));

    Json(json!({
        "ok": true,
        "code": key,
        "generation": generation,
        "playset": playset_id,
        "zone": zone_name,
        "layer": layer,
        "size": size
    }))
    .into_response()
}

async fn api_get_session_snapshot(
    State(state): State<AppState>,
    AxumPath(code): AxumPath<String>,
    Query(q): Query<HashMap<String, String>>,
) -> Response {
    let key = code.trim().to_ascii_uppercase();
    let since_gen = q.get("since").and_then(|v| v.parse::<u64>().ok()).unwrap_or(0);

    let snap = {
        let guard = state.snapshots.lock().unwrap();
        guard.get(&key).cloned()
    };

    let Some(snap) = snap else {
        return (
            StatusCode::NOT_FOUND,
            Json(json!({ "error": "No snapshot available for this session." })),
        )
            .into_response();
    };

    if since_gen > 0 && snap.generation <= since_gen {
        return StatusCode::NOT_MODIFIED.into_response();
    }

    let mut resp = Response::new(axum::body::Body::from(snap.payload.clone()));
    *resp.status_mut() = StatusCode::OK;
    let h = resp.headers_mut();
    h.insert(
        axum::http::header::CONTENT_TYPE,
        HeaderValue::from_static("application/octet-stream"),
    );
    if let Ok(v) = HeaderValue::from_str(&snap.generation.to_string()) {
        h.insert("x-snapshot-generation", v);
    }
    if let Ok(v) = HeaderValue::from_str(&snap.playset_id) {
        h.insert("x-snapshot-playset", v);
    }
    if let Ok(v) = HeaderValue::from_str(&snap.zone_name) {
        h.insert("x-snapshot-zone", v);
    }
    if let Ok(v) = HeaderValue::from_str(&snap.layer) {
        h.insert("x-snapshot-layer", v);
    }
    if let Ok(v) = HeaderValue::from_str(&snap.content_encoding) {
        h.insert("x-snapshot-encoding", v);
    }
    if let Ok(v) = HeaderValue::from_str(&snap.payload.len().to_string()) {
        h.insert("x-snapshot-size", v);
    }
    resp
}

async fn api_delete_session_snapshot(
    State(state): State<AppState>,
    AxumPath(code): AxumPath<String>,
) -> Json<Value> {
    let key = code.trim().to_ascii_uppercase();
    let removed = state.snapshots.lock().unwrap().remove(&key).is_some();
    Json(json!({ "deleted": removed }))
}

async fn api_toggle_session_lock(
    State(state): State<AppState>,
    AxumPath(id): AxumPath<String>,
) -> Response {
    match state.db.toggle_session_lock(&id) {
        Ok(room) => {
            state.push_event(format!(
                "SESSION -> Room {} ({}) {}",
                room.code,
                room.name,
                if room.is_locked { "LOCKED" } else { "UNLOCKED" }
            ));
            Json(json!(room)).into_response()
        }
        Err(e) => (StatusCode::NOT_FOUND, Json(json!({ "error": e.to_string() }))).into_response(),
    }
}

async fn api_client_poll(
    State(state): State<AppState>,
    ConnectInfo(peer_addr): ConnectInfo<SocketAddr>,
    headers: HeaderMap,
    Query(q): Query<HashMap<String, String>>,
) -> Json<Value> {
    let username = q
        .get("user")
        .map(|s| s.trim().to_string())
        .filter(|s| !s.is_empty())
        .unwrap_or_else(|| "Player1".to_string());
    let instance_id = q
        .get("instance")
        .and_then(|v| v.parse::<u32>().ok())
        .unwrap_or(1)
        .max(1);
    let udp_port = q
        .get("udp_port")
        .and_then(|v| v.parse::<u16>().ok())
        .unwrap_or(0);

    let (display_name, swid) = state
        .db
        .user_by_username(&username)
        .ok()
        .flatten()
        .map(|u| (u.display_name, u.swid))
        .unwrap_or_else(|| (username.clone(), String::new()));

    let remote_ip = peer_addr.ip().to_string();
    let server_host_seen = extract_request_host_name(&headers).unwrap_or_default();
    match state.signaling.heartbeat_and_pop(
        &username,
        &display_name,
        &swid,
        instance_id,
        udp_port,
        &remote_ip,
        &server_host_seen,
    ) {
        Some(cmd) => Json(json!(cmd)),
        None => Json(json!({ "cmd": "none" })),
    }
}

async fn api_list_clients(State(state): State<AppState>) -> Json<Value> {
    Json(json!({
        "clients": state.signaling.list_online(),
        "natneg_port": state.natneg.natneg_port
    }))
}

#[derive(Deserialize, Default)]
struct JoinSessionPayload {
    client_username: Option<String>,
    client_instance: Option<u32>,
    client_modpack_hash: Option<String>,
    relay_mode: Option<String>,
    force_modpack: Option<bool>,
}

async fn api_join_session_code(
    State(state): State<AppState>,
    headers: HeaderMap,
    AxumPath(code): AxumPath<String>,
    Json(p): Json<JoinSessionPayload>,
) -> Response {
    let room = match state.db.find_session_by_code(&code) {
        Ok(Some(r)) => r,
        _ => {
            return (
                StatusCode::NOT_FOUND,
                Json(json!({ "error": format!("Room code '{}' not found.", code) })),
            )
                .into_response();
        }
    };

    if room.is_locked {
        return (
            StatusCode::FORBIDDEN,
            Json(json!({ "error": "This session is locked by the host." })),
        )
            .into_response();
    }

    if room.current_players >= room.max_players {
        return (
            StatusCode::CONFLICT,
            Json(json!({ "error": "This session has already reached the maximum number of players." })),
        )
            .into_response();
    }

    let force_modpack = p.force_modpack.unwrap_or(false);
    if !force_modpack && !room.modpack_hash.is_empty() {
        if let Some(ref c_hash) = p.client_modpack_hash {
            let trimmed = c_hash.trim();
            if !trimmed.is_empty()
                && trimmed != "N/D"
                && trimmed != "N/A"
                && !trimmed.eq_ignore_ascii_case(&room.modpack_hash)
            {
                return (
                    StatusCode::CONFLICT,
                    Json(json!({
                        "error": format!(
                            "Modpack mismatch (Host: {}, Yours: {}). Use 'Force Join Anyway' if you still want to try.",
                            room.modpack_hash, trimmed
                        ),
                        "modpack_mismatch": true
                    })),
                )
                    .into_response();
            }
        }
    }

    let Some(host) = state.signaling.find_host_client(&room.host_swid, &room.host_name) else {
        return (
            StatusCode::CONFLICT,
            Json(json!({
                "error": format!(
                    "Host '{}' does not have Disney Infinity 3.0 open in Online Mode.",
                    room.host_name
                )
            })),
        )
            .into_response();
    };

    if host.udp_port == 0 {
        return (
            StatusCode::CONFLICT,
            Json(json!({
                "error": format!(
                    "Host '{}' is still on the Main Menu. Enter a Toy Box on the host window first to open the multiplayer port!",
                    host.display_name
                )
            })),
        )
            .into_response();
    }

    let Some(client) = state.signaling.find_joining_client(
        p.client_username.as_deref(),
        p.client_instance,
        &host.key,
    ) else {
        return (
            StatusCode::CONFLICT,
            Json(json!({
                "error": "No other Disney Infinity 3.0 window is open in Online Mode to join this session. Launch window #2 (Player2) first!"
            })),
        )
            .into_response();
    };

    let relay_pref = p
        .relay_mode
        .as_deref()
        .unwrap_or("auto")
        .trim()
        .to_ascii_lowercase();
    let both_loopback = (host.remote_ip == "127.0.0.1" || host.remote_ip == "::1")
        && (client.remote_ip == "127.0.0.1" || client.remote_ip == "::1");
    let use_relay = match relay_pref.as_str() {
        "relay" => true,
        "direct" => false,
        _ => !both_loopback,
    };

    let configured_pub = state.natneg.public_ipv4();
    let req_host_ip = extract_request_host_name(&headers)
        .as_deref()
        .and_then(non_loopback_ipv4_from_host);
    let client_seen_ip = non_loopback_ipv4_from_host(&client.server_host_seen);
    let host_seen_ip = non_loopback_ipv4_from_host(&host.server_host_seen);
    let server_reachable_ipv4 = if !configured_pub.is_loopback() && !configured_pub.is_unspecified() {
        Some(configured_pub)
    } else {
        req_host_ip.or(client_seen_ip).or(host_seen_ip)
    };

    let cookie = state.signaling.next_cookie();
    let relay_port = match state
        .natneg
        .register_cookie(
            cookie,
            use_relay,
            server_reachable_ipv4,
            room.code.clone(),
            host.display_name.clone(),
            client.display_name.clone(),
        )
        .await
    {
        Ok(rp) => rp,
        Err(e) => {
            return (
                StatusCode::INTERNAL_SERVER_ERROR,
                Json(json!({ "error": format!("Failed to prepare NATNeg/Relay: {}", e) })),
            )
                .into_response();
        }
    };

    let host_is_loopback = host.remote_ip == "127.0.0.1" || host.remote_ip == "::1";
    let client_is_loopback = client.remote_ip == "127.0.0.1" || client.remote_ip == "::1";

    let (target_ip, target_port, mode_label) = if use_relay {
        if let Some(rport) = relay_port {
            let ip = if client_is_loopback {
                "127.0.0.1".to_string()
            } else {
                server_reachable_ipv4
                    .unwrap_or_else(|| state.natneg.public_ipv4())
                    .to_string()
            };
            (ip, rport, format!("UDP Relay :{}", rport))
        } else {
            let ip = if host_is_loopback && !client_is_loopback {
                server_reachable_ipv4
                    .unwrap_or_else(|| state.natneg.public_ipv4())
                    .to_string()
            } else if host.remote_ip == "::1" {
                "127.0.0.1".to_string()
            } else {
                host.remote_ip.clone()
            };
            (ip, host.udp_port, "Direct P2P".to_string())
        }
    } else {
        let ip = if host_is_loopback && !client_is_loopback {
            server_reachable_ipv4
                .unwrap_or_else(|| state.natneg.public_ipv4())
                .to_string()
        } else if host.remote_ip == "::1" {
            "127.0.0.1".to_string()
        } else {
            host.remote_ip.clone()
        };
        (ip, host.udp_port, "Direct LAN/P2P".to_string())
    };

    let host_ok = state.signaling.enqueue(
        &host.key,
        ClientCommand::HostAccept {
            cookie,
            peer_name: client.display_name.clone(),
            session_code: room.code.clone(),
        },
    );
    let client_ok = state.signaling.enqueue(
        &client.key,
        ClientCommand::JoinSession {
            host_ip: target_ip.clone(),
            host_port: target_port,
            cookie,
            session_name: room.name.clone(),
            session_code: room.code.clone(),
            mode: mode_label.clone(),
        },
    );

    if !host_ok || !client_ok {
        return (
            StatusCode::INTERNAL_SERVER_ERROR,
            Json(json!({ "error": "Failed to send signaling commands to game instances." })),
        )
            .into_response();
    }

    let _ = state.db.bump_session_players(&room.id, 1);
    state.push_event(format!(
        "MULTIPLAYER -> '{}' joining room {} ('{}') hosted by '{}' [cookie={}, target={}:{}, mode={}]",
        client.display_name, room.code, room.name, host.display_name, cookie, target_ip, target_port, mode_label
    ));

    Json(json!({
        "status": "ok",
        "cookie": cookie,
        "mode": mode_label,
        "target_ip": target_ip,
        "target_port": target_port,
        "host": host.display_name,
        "client": client.display_name,
        "session_code": room.code,
        "session_name": room.name
    }))
    .into_response()
}

// ---------------------------------------------------------------------------
// Direct Friend Invites & Native In-Game Pause Menu UI Actions
// ---------------------------------------------------------------------------

#[derive(Deserialize)]
struct SendInvitePayload {
    from_username: Option<String>,
    to_username: String,
    session_code: Option<String>,
    modpack_hash: Option<String>,
}

async fn api_send_invite(
    State(state): State<AppState>,
    headers: HeaderMap,
    Json(p): Json<SendInvitePayload>,
) -> Response {
    let token_user = extract_bearer_token(&headers)
        .and_then(|tok| state.db.user_by_access_token(&tok).ok().flatten());
    let from_user = if let Some(acc) = token_user {
        Some(acc)
    } else if let Some(ref u) = p.from_username {
        state.db.user_by_username(u).ok().flatten()
    } else {
        None
    };

    let Some(host_acc) = from_user else {
        return (
            StatusCode::UNAUTHORIZED,
            Json(json!({ "error": "Host account is not authenticated." })),
        )
            .into_response();
    };

    let Some(target_acc) = state.db.user_by_username(&p.to_username).ok().flatten() else {
        return (
            StatusCode::NOT_FOUND,
            Json(json!({ "error": format!("Player '{}' was not found on this server.", p.to_username) })),
        )
            .into_response();
    };

    if target_acc.swid == host_acc.swid {
        return (
            StatusCode::BAD_REQUEST,
            Json(json!({ "error": "You cannot invite yourself." })),
        )
            .into_response();
    }

    let Some(host_live) = state
        .signaling
        .find_host_client(&host_acc.swid, &host_acc.username)
    else {
        return (
            StatusCode::CONFLICT,
            Json(json!({ "error": "Launch Disney Infinity 3.0 in Online Mode first to invite friends." })),
        )
            .into_response();
    };

    if host_live.udp_port == 0 {
        return (
            StatusCode::CONFLICT,
            Json(json!({ "error": "Enter a Toy Box first to open the multiplayer port before inviting friends!" })),
        )
            .into_response();
    }

    // Find an existing unlocked session owned by host, or auto-create a private session seamlessly!
    let mut chosen_room = if let Some(ref code) = p.session_code {
        if !code.trim().is_empty() {
            state.db.find_session_by_code(code).ok().flatten()
        } else {
            None
        }
    } else {
        None
    };

    if chosen_room.is_none() {
        let all_rooms = state.db.list_sessions(Some(&host_acc.swid)).unwrap_or_default();
        chosen_room = all_rooms
            .into_iter()
            .find(|r| r.host_swid == host_acc.swid && !r.is_locked);
    }

    let room = match chosen_room {
        Some(r) => r,
        None => {
            let name = format!("{}'s Toy Box", host_acc.display_name);
            let hash = p.modpack_hash.as_deref().unwrap_or("");
            match state
                .db
                .create_session(&name, &host_acc.swid, &host_acc.display_name, "", hash, 4, true)
            {
                Ok(r) => r,
                Err(e) => {
                    return (
                        StatusCode::INTERNAL_SERVER_ERROR,
                        Json(json!({ "error": format!("Failed to prepare room: {}", e) })),
                    )
                        .into_response();
                }
            }
        }
    };

    let invite = state.signaling.create_invite(
        &host_acc.username,
        &host_acc.display_name,
        &host_acc.swid,
        &target_acc.username,
        &target_acc.display_name,
        &target_acc.swid,
        &room.id,
        &room.code,
        &room.name,
    );

    // Push the REAL native in-game GameInvitePopup to every running game instance of the target player!
    let target_live_instances = state
        .signaling
        .find_all_clients_for_user(&target_acc.username, &target_acc.swid);
    let mut sent_to_game = 0usize;
    for inst in &target_live_instances {
        if state.signaling.enqueue(
            &inst.key,
            ClientCommand::ShowInvitePopup {
                invite_id: invite.id,
                from_name: host_acc.display_name.clone(),
                session_code: room.code.clone(),
                session_name: room.name.clone(),
            },
        ) {
            sent_to_game += 1;
        }
    }

    state.push_event(format!(
        "INVITE -> '{}' invited '{}' to '{}' (room {}, id=#{}, in-game popup={})",
        host_acc.display_name,
        target_acc.display_name,
        room.name,
        room.code,
        invite.id,
        sent_to_game
    ));

    (
        StatusCode::CREATED,
        Json(json!({
            "invite": invite,
            "sent_to_game": sent_to_game
        })),
    )
        .into_response()
}

async fn api_pending_invites(
    State(state): State<AppState>,
    headers: HeaderMap,
    Query(q): Query<HashMap<String, String>>,
) -> Json<Value> {
    let mut users: Vec<String> = Vec::new();
    if let Some(raw) = q.get("users").or_else(|| q.get("user")) {
        for part in raw.split(',') {
            let trimmed = part.trim();
            if !trimmed.is_empty() {
                users.push(trimmed.to_string());
            }
        }
    }
    if let Some(acc) = extract_bearer_token(&headers)
        .and_then(|tok| state.db.user_by_access_token(&tok).ok().flatten())
    {
        if !users.iter().any(|u| u.eq_ignore_ascii_case(&acc.username)) {
            users.push(acc.username);
        }
    }

    let invites = if users.is_empty() {
        Vec::new()
    } else {
        state.signaling.list_pending_invites_for(&users)
    };
    let ui_actions = if users.is_empty() {
        Vec::new()
    } else {
        state.signaling.pop_ui_actions_for(&users)
    };

    Json(json!({
        "invites": invites,
        "ui_actions": ui_actions
    }))
}

#[derive(Deserialize, Default)]
struct AcceptInvitePayload {
    client_username: Option<String>,
    client_instance: Option<u32>,
    client_modpack_hash: Option<String>,
    relay_mode: Option<String>,
    force_modpack: Option<bool>,
}

async fn api_accept_invite(
    State(state): State<AppState>,
    headers: HeaderMap,
    AxumPath(invite_id): AxumPath<u32>,
    Json(p): Json<AcceptInvitePayload>,
) -> Response {
    let Some(inv) = state.signaling.get_invite(invite_id) else {
        return (
            StatusCode::NOT_FOUND,
            Json(json!({ "error": "Invite expired or not found." })),
        )
            .into_response();
    };
    if inv.status != "pending" {
        return (
            StatusCode::CONFLICT,
            Json(json!({ "error": "This invite has already been answered." })),
        )
            .into_response();
    }

    let join_payload = JoinSessionPayload {
        client_username: p.client_username.or_else(|| Some(inv.to_username.clone())),
        client_instance: p.client_instance,
        client_modpack_hash: p.client_modpack_hash,
        relay_mode: p.relay_mode,
        force_modpack: Some(p.force_modpack.unwrap_or(true)),
    };

    let resp = api_join_session_code(
        State(state.clone()),
        headers,
        AxumPath(inv.session_code.clone()),
        Json(join_payload),
    )
    .await;

    if resp.status().is_success() {
        state.signaling.set_invite_status(invite_id, "accepted");
        state.push_event(format!(
            "INVITE -> '{}' accepted invite #{} from '{}' (room {})!",
            inv.to_display_name, invite_id, inv.from_display_name, inv.session_code
        ));
    }
    resp
}

async fn api_decline_invite(
    State(state): State<AppState>,
    AxumPath(invite_id): AxumPath<u32>,
) -> Response {
    let Some(inv) = state.signaling.set_invite_status(invite_id, "declined") else {
        return (
            StatusCode::NOT_FOUND,
            Json(json!({ "error": "Invite not found." })),
        )
            .into_response();
    };
    state.push_event(format!(
        "INVITE -> '{}' declined invite #{} from '{}'.",
        inv.to_display_name, invite_id, inv.from_display_name
    ));
    Json(json!({ "status": "declined", "invite_id": invite_id })).into_response()
}

#[derive(Deserialize)]
struct ClientUiActionPayload {
    user: String,
    instance: Option<u32>,
    action: String, // "open_invite_picker" | "sync_lock"
    locked: Option<bool>,
}

async fn api_client_ui_action(
    State(state): State<AppState>,
    Json(p): Json<ClientUiActionPayload>,
) -> Response {
    let inst = p.instance.unwrap_or(1).max(1);
    match p.action.as_str() {
        "open_invite_picker" => {
            // If user already has a pending incoming invite, re-send native GameInvitePopup immediately!
            let pending = state
                .signaling
                .list_pending_invites_for(&[p.user.clone()]);
            if let Some(inv) = pending.last() {
                let key = SignalingHub::make_key(&p.user, inst);
                state.signaling.enqueue(
                    &key,
                    ClientCommand::ShowInvitePopup {
                        invite_id: inv.id,
                        from_name: inv.from_display_name.clone(),
                        session_code: inv.session_code.clone(),
                        session_name: inv.session_name.clone(),
                    },
                );
                state.push_event(format!(
                    "GAME -> Native invite button triggered by '{}': reopened invite #{} from '{}'!",
                    p.user, inv.id, inv.from_display_name
                ));
                return Json(json!({ "status": "reopened_invite", "invite_id": inv.id })).into_response();
            }

            // Otherwise notify launcher to bring Friends Invite panel to foreground!
            state.signaling.push_ui_action(
                &p.user,
                inst,
                "open_invite_picker",
                "Pick an online friend to invite to your Toy Box!",
            );
            state.push_event(format!(
                "GAME -> Native Friends/Invite button clicked by '{}' (#{}) — opening invite panel!",
                p.user, inst
            ));
            Json(json!({ "status": "ok", "action": "open_invite_picker" })).into_response()
        }
        "sync_lock" => {
            let want_locked = p.locked.unwrap_or(true);
            if let Ok(Some(acc)) = state.db.user_by_username(&p.user) {
                let rooms = state.db.list_sessions(Some(&acc.swid)).unwrap_or_default();
                for r in rooms {
                    if r.host_swid == acc.swid && r.is_locked != want_locked {
                        let _ = state.db.toggle_session_lock(&r.id);
                        state.push_event(format!(
                            "GAME -> Pause menu {} room {} ('{}')!",
                            if want_locked { "LOCKED" } else { "UNLOCKED" },
                            r.code,
                            r.name
                        ));
                    }
                }
            }
            Json(json!({ "status": "ok", "locked": want_locked })).into_response()
        }
        _ => (
            StatusCode::BAD_REQUEST,
            Json(json!({ "error": "Unknown UI action." })),
        )
            .into_response(),
    }
}
