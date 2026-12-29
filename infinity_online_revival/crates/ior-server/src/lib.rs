pub mod db;
pub mod natneg_relay;
pub mod routes;
pub mod signaling;
pub mod ugc;

use anyhow::Result;
use db::Database;
use natneg_relay::{start_natneg_server, RunningNatNeg};
use routes::{build_router, AppState};
use signaling::SignalingHub;
use std::net::SocketAddr;
use std::path::Path;
use std::sync::{Arc, Mutex};
use tokio::net::TcpListener;

pub struct RunningServer {
    pub addr: SocketAddr,
    pub natneg_port: u16,
    pub relay_port_range: (u16, u16),
    pub state: AppState,
    shutdown_tx: Option<tokio::sync::oneshot::Sender<()>>,
    natneg: RunningNatNeg,
}

impl RunningServer {
    pub fn stop(&mut self) {
        if let Some(tx) = self.shutdown_tx.take() {
            let _ = tx.send(());
        }
        self.natneg.stop();
    }
}

pub async fn start_embedded_server(
    data_dir: &Path,
    bind_host: &str,
    bind_port: u16,
    public_host_override: Option<String>,
) -> Result<RunningServer> {
    let db = Arc::new(Database::open(data_dir)?);
    let listener = TcpListener::bind((bind_host, bind_port)).await?;
    let addr = listener.local_addr()?;

    let pub_host = public_host_override
        .map(|s| s.trim().to_string())
        .filter(|s| !s.is_empty())
        .unwrap_or_else(|| {
            if bind_host == "0.0.0.0" {
                "127.0.0.1".to_string()
            } else {
                bind_host.to_string()
            }
        });
    let public_base_url = format!("http://{}:{}", pub_host, addr.port());

    let recent_events = Arc::new(Mutex::new(Vec::new()));
    let preferred_natneg = std::env::var("IOR_NATNEG_PORT")
        .ok()
        .and_then(|v| v.parse::<u16>().ok())
        .unwrap_or_else(|| addr.port().saturating_add(1));
    let relay_start = std::env::var("IOR_RELAY_PORT_START")
        .ok()
        .and_then(|v| v.parse::<u16>().ok())
        .unwrap_or(28100);
    let relay_end = std::env::var("IOR_RELAY_PORT_END")
        .ok()
        .and_then(|v| v.parse::<u16>().ok())
        .unwrap_or(28200);

    let running_natneg = start_natneg_server(
        bind_host,
        preferred_natneg,
        &pub_host,
        relay_start,
        relay_end,
        recent_events.clone(),
    )
    .await?;
    let natneg_port = running_natneg.handle.natneg_port;
    let relay_port_range = running_natneg.handle.relay_port_range();

    let state = AppState {
        db,
        public_base_url: Arc::new(public_base_url),
        natneg_host: Arc::new("revival.local".to_string()),
        public_host: Arc::new(pub_host),
        recent_events,
        natneg: running_natneg.handle.clone(),
        signaling: SignalingHub::new(),
        snapshots: Arc::new(Mutex::new(std::collections::HashMap::new())),
    };
    state.push_event(format!(
        "Server active at http://{} (NATNeg UDP :{}, Relay UDP :{}-{})",
        addr, natneg_port, relay_port_range.0, relay_port_range.1
    ));

    let router = build_router(state.clone());
    let (tx, rx) = tokio::sync::oneshot::channel::<()>();

    tokio::spawn(async move {
        let _ = axum::serve(
            listener,
            router.into_make_service_with_connect_info::<SocketAddr>(),
        )
        .with_graceful_shutdown(async move {
            let _ = rx.await;
        })
        .await;
    });

    Ok(RunningServer {
        addr,
        natneg_port,
        relay_port_range,
        state,
        shutdown_tx: Some(tx),
        natneg: running_natneg,
    })
}
