//! Stdio-to-Unix-socket MCP bridge binary (`mcp-stdio-bridge`, #161 D2 Q1).
//!
//! Bundled inside `SheepStation.app/Contents/MacOS/mcp-stdio-bridge`. Speaks standard
//! MCP JSON-RPC 2.0 on stdin/stdout while transparently authenticating over SheepStation's
//! `0600` Unix socket before reading stdin.

#[path = "../mcp/bridge.rs"]
mod bridge;

use std::env;
use std::fs;
use std::io;
use std::path::PathBuf;
use std::process;

fn print_usage() {
    eprintln!(
        "Usage: mcp-stdio-bridge [--mcp-dir <dir>] [--token <tok> | --token-file <path>]\n\
         Environment: SHEEPSTATION_MCP_TOKEN, SHEEPSTATION_MCP_DIR"
    );
}

fn read_token_file(path: &PathBuf) -> Result<String, String> {
    #[cfg(unix)]
    {
        use std::io::Read;
        use std::os::unix::fs::{MetadataExt, OpenOptionsExt, PermissionsExt};
        let mut opts = fs::OpenOptions::new();
        opts.read(true)
            .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC);
        let mut file = opts
            .open(path)
            .map_err(|e| format!("Cannot open token file: {e}"))?;
        let meta = file
            .metadata()
            .map_err(|e| format!("Cannot inspect token file: {e}"))?;
        if !meta.is_file() {
            return Err("Token file must be a regular file".to_string());
        }
        let uid = unsafe { libc::geteuid() };
        if meta.uid() != uid {
            return Err("Token file must be owned by the current user".to_string());
        }
        let mode = meta.permissions().mode() & 0o777;
        if (mode & 0o077) != 0 {
            return Err(format!(
                "Token file has overly permissive mode {mode:03o} (expected 0600)"
            ));
        }
        let mut out = String::new();
        file.read_to_string(&mut out)
            .map_err(|e| format!("Cannot read token file: {e}"))?;
        Ok(out.trim().to_string())
    }
    #[cfg(not(unix))]
    {
        fs::read_to_string(path)
            .map(|s| s.trim().to_string())
            .map_err(|e| format!("Cannot read token file: {e}"))
    }
}

fn run() -> Result<(), String> {
    let mut mcp_dir = bridge::default_mcp_dir();
    let mut token: Option<String> = env::var("SHEEPSTATION_MCP_TOKEN")
        .ok()
        .map(|s| s.trim().to_string())
        .filter(|s| !s.is_empty());
    let mut token_file: Option<PathBuf> = None;

    let mut args = env::args().skip(1);
    while let Some(arg) = args.next() {
        match arg.as_str() {
            "--help" | "-h" => {
                print_usage();
                return Ok(());
            }
            "--version" | "-V" => {
                println!("mcp-stdio-bridge {}", env!("CARGO_PKG_VERSION"));
                return Ok(());
            }
            "--mcp-dir" => {
                let val = args
                    .next()
                    .ok_or_else(|| "--mcp-dir requires a directory argument".to_string())?;
                mcp_dir = PathBuf::from(val);
            }
            "--token" => {
                let val = args
                    .next()
                    .ok_or_else(|| "--token requires a token argument".to_string())?;
                token = Some(val);
            }
            "--token-file" => {
                let val = args
                    .next()
                    .ok_or_else(|| "--token-file requires a path argument".to_string())?;
                token_file = Some(PathBuf::from(val));
            }
            other => {
                return Err(format!("Unknown argument: {other}"));
            }
        }
    }

    if token.is_none() {
        if let Some(ref tf) = token_file {
            token = Some(read_token_file(tf)?);
        }
    }
    let token = token.ok_or_else(|| {
        "Missing MCP pairing token (pass --token, --token-file, or SHEEPSTATION_MCP_TOKEN)"
            .to_string()
    })?;

    let stream = bridge::connect_and_authenticate(&mcp_dir, &token)?;
    bridge::relay_stdio_stream(stream, io::stdin(), io::stdout())
}

fn main() {
    if let Err(err) = run() {
        eprintln!("mcp-stdio-bridge: {err}");
        process::exit(1);
    }
}
