use anyhow::Result;
use ior_server::start_embedded_server;
use std::path::PathBuf;

#[tokio::main]
async fn main() -> Result<()> {
    let bind_host = std::env::var("IOR_HOST").unwrap_or_else(|_| "0.0.0.0".to_string());
    let bind_port: u16 = std::env::var("IOR_PORT")
        .ok()
        .and_then(|v| v.parse().ok())
        .unwrap_or(28080);
    let public_host = std::env::var("IOR_PUBLIC_HOST").ok();
    let data_dir = std::env::var("IOR_DATA_DIR")
        .map(PathBuf::from)
        .unwrap_or_else(|_| PathBuf::from("./ior_server_data"));

    let srv = start_embedded_server(&data_dir, &bind_host, bind_port, public_host.clone()).await?;
    println!("=== Infinity: Online Revival — Dedicated Server ===");
    println!("HTTP API + Game: http://{}", srv.addr);
    println!("NATNeg v4 UDP:   {}:{}", bind_host, srv.natneg_port);
    println!(
        "UDP Relay:       {}:{}-{}",
        bind_host, srv.relay_port_range.0, srv.relay_port_range.1
    );
    println!(
        "Firewall (VPS):  Open {}/TCP, {}/UDP, and {}-{}/UDP",
        srv.addr.port(),
        srv.natneg_port,
        srv.relay_port_range.0,
        srv.relay_port_range.1
    );
    if public_host.is_none() {
        println!("Public IP:       Auto-detection active via Host header (or set IOR_PUBLIC_HOST=<IP/domain>)");
    }
    println!("Data stored in   {}", data_dir.display());
    println!("Press Ctrl+C to shut down.");

    tokio::signal::ctrl_c().await?;
    println!("\nServer stopped.");
    Ok(())
}
