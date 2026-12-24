//! Transparent stdio-to-Unix-socket MCP bridge client (#161 D2, Q1 `099b6ace`).
//!
//! Resolves SheepStation's `mcp.sock` / `endpoint` file, verifies server peer UID ownership,
//! performs the out-of-band `mcp/authenticate` handshake before reading stdin, and then relays
//! JSON-RPC 2.0 frames 1:1 between stdin/stdout and the Unix socket.

use serde_json::{json, Value};
use std::fs::{self, OpenOptions};
use std::io::{self, BufRead, BufReader, Read, Write};
use std::net::Shutdown;
use std::os::unix::fs::{FileTypeExt, MetadataExt, OpenOptionsExt, PermissionsExt};
use std::os::unix::io::AsRawFd;
use std::os::unix::net::UnixStream;
use std::path::{Path, PathBuf};
use std::thread;
use std::time::Duration;

pub const SOCKET_FILE_NAME: &str = "mcp.sock";
pub const ENDPOINT_FILE_NAME: &str = "endpoint";

pub fn peer_uid_of(stream: &UnixStream) -> io::Result<u32> {
    #[cfg(any(
        target_os = "macos",
        target_os = "freebsd",
        target_os = "openbsd",
        target_os = "netbsd",
        target_os = "dragonfly"
    ))]
    {
        let mut uid: libc::uid_t = 0;
        let mut gid: libc::gid_t = 0;
        let rc = unsafe { libc::getpeereid(stream.as_raw_fd(), &mut uid, &mut gid) };
        if rc != 0 {
            return Err(io::Error::last_os_error());
        }
        Ok(uid)
    }
    #[cfg(target_os = "linux")]
    {
        let mut cred = libc::ucred {
            pid: 0,
            uid: 0,
            gid: 0,
        };
        let mut len = std::mem::size_of::<libc::ucred>() as libc::socklen_t;
        let rc = unsafe {
            libc::getsockopt(
                stream.as_raw_fd(),
                libc::SOL_SOCKET,
                libc::SO_PEERCRED,
                (&mut cred as *mut libc::ucred).cast(),
                &mut len,
            )
        };
        if rc != 0 {
            return Err(io::Error::last_os_error());
        }
        Ok(cred.uid)
    }
}

pub fn default_mcp_dir() -> PathBuf {
    if let Ok(raw) = std::env::var("SHEEPSTATION_MCP_DIR") {
        let trimmed = raw.trim();
        if !trimmed.is_empty() {
            return PathBuf::from(trimmed);
        }
    }
    dirs::data_dir()
        .unwrap_or_else(|| PathBuf::from("/tmp"))
        .join("SheepStation")
        .join("mcp")
}

fn check_private_owner(meta: &fs::Metadata, label: &str) -> Result<(), String> {
    let expected_uid = unsafe { libc::geteuid() };
    if meta.uid() != expected_uid {
        return Err(format!("{label} is not owned by the current user"));
    }
    let mode = meta.permissions().mode() & 0o777;
    if (mode & 0o077) != 0 {
        return Err(format!("{label} has overly permissive mode {mode:03o}"));
    }
    Ok(())
}

pub fn resolve_endpoint_socket(mcp_dir: &Path) -> Result<PathBuf, String> {
    let dir_meta = fs::symlink_metadata(mcp_dir)
        .map_err(|e| format!("SheepStation MCP is not active or cannot inspect MCP directory: {e}"))?;
    if dir_meta.file_type().is_symlink() || !dir_meta.is_dir() {
        return Err("SheepStation MCP directory is not a regular directory".to_string());
    }
    check_private_owner(&dir_meta, "MCP directory")?;

    let endpoint_path = mcp_dir.join(ENDPOINT_FILE_NAME);
    let sock_path = if endpoint_path.exists() {
        let mut opts = OpenOptions::new();
        opts.read(true)
            .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC);
        let mut file = opts
            .open(&endpoint_path)
            .map_err(|e| format!("Cannot open MCP endpoint file: {e}"))?;
        let meta = file
            .metadata()
            .map_err(|e| format!("Cannot inspect MCP endpoint file: {e}"))?;
        if !meta.is_file() {
            return Err("MCP endpoint must be a regular file".to_string());
        }
        check_private_owner(&meta, "MCP endpoint file")?;
        let mut buf = String::new();
        file.read_to_string(&mut buf)
            .map_err(|e| format!("Cannot read MCP endpoint file: {e}"))?;
        let trimmed = buf.trim();
        if trimmed.is_empty() {
            return Err("MCP endpoint file is empty".to_string());
        }
        PathBuf::from(trimmed)
    } else {
        mcp_dir.join(SOCKET_FILE_NAME)
    };

    let sock_meta = fs::symlink_metadata(&sock_path)
        .map_err(|e| format!("SheepStation MCP socket is unavailable: {e}"))?;
    if sock_meta.file_type().is_symlink() || !sock_meta.file_type().is_socket() {
        return Err("SheepStation MCP endpoint is not a Unix domain socket".to_string());
    }
    check_private_owner(&sock_meta, "MCP socket")?;
    Ok(sock_path)
}

pub fn connect_and_authenticate(mcp_dir: &Path, token: &str) -> Result<UnixStream, String> {
    let trimmed_token = token.trim();
    if trimmed_token.is_empty() {
        return Err("Missing pairing token (pass --token or set SHEEPSTATION_MCP_TOKEN)".to_string());
    }
    let sock_path = resolve_endpoint_socket(mcp_dir)?;
    let mut stream = UnixStream::connect(&sock_path)
        .map_err(|e| format!("Failed to connect to SheepStation MCP socket: {e}"))?;
    let expected_uid = unsafe { libc::geteuid() };
    let peer_uid = peer_uid_of(&stream)
        .map_err(|e| format!("Failed to verify MCP server peer UID: {e}"))?;
    if peer_uid != expected_uid {
        let _ = stream.shutdown(Shutdown::Both);
        return Err("Refusing MCP server owned by a different user".to_string());
    }

    let _ = stream.set_read_timeout(Some(Duration::from_secs(10)));
    let _ = stream.set_write_timeout(Some(Duration::from_secs(10)));
    let auth_frame = json!({
        "jsonrpc": "2.0",
        "id": "ss-bridge-auth-1",
        "method": "mcp/authenticate",
        "params": { "token": trimmed_token },
    });
    let encoded = serde_json::to_string(&auth_frame).map_err(|e| e.to_string())?;
    stream
        .write_all(encoded.as_bytes())
        .and_then(|_| stream.write_all(b"\n"))
        .and_then(|_| stream.flush())
        .map_err(|e| format!("Failed to send MCP authentication frame: {e}"))?;

    let mut reader = BufReader::new(
        stream
            .try_clone()
            .map_err(|e| format!("Cannot clone socket for auth reply: {e}"))?,
    );
    let mut line = String::new();
    let n = reader
        .read_line(&mut line)
        .map_err(|e| format!("Failed to read MCP authentication reply: {e}"))?;
    if n == 0 {
        return Err("SheepStation closed connection during MCP authentication".to_string());
    }
    let reply: Value = serde_json::from_str(line.trim())
        .map_err(|e| format!("Malformed MCP authentication reply: {e}"))?;
    if let Some(err_obj) = reply.get("error") {
        let msg = err_obj
            .get("message")
            .and_then(|v| v.as_str())
            .unwrap_or("Authentication rejected");
        return Err(format!("MCP authentication failed: {msg}"));
    }
    let authed = reply
        .get("result")
        .and_then(|r| r.get("authenticated"))
        .and_then(|v| v.as_bool())
        .unwrap_or(false);
    if !authed {
        return Err("MCP authentication did not succeed".to_string());
    }

    let _ = stream.set_read_timeout(None);
    let _ = stream.set_write_timeout(Some(Duration::from_secs(30)));
    Ok(stream)
}

pub fn relay_stdio_stream<R, W>(stream: UnixStream, stdin: R, mut stdout: W) -> Result<(), String>
where
    R: Read + Send + 'static,
    W: Write,
{
    let mut sock_write = stream
        .try_clone()
        .map_err(|e| format!("Cannot clone MCP stream: {e}"))?;
    let sock_shutdown = stream
        .try_clone()
        .map_err(|e| format!("Cannot clone MCP stream: {e}"))?;

    let upstream = thread::Builder::new()
        .name("ss-mcp-bridge-in".to_string())
        .spawn(move || {
            let mut reader = BufReader::new(stdin);
            let mut line = String::new();
            loop {
                line.clear();
                match reader.read_line(&mut line) {
                    Ok(0) | Err(_) => {
                        let _ = sock_shutdown.shutdown(Shutdown::Write);
                        break;
                    }
                    Ok(_) => {
                        if line.trim().is_empty() {
                            continue;
                        }
                        if sock_write.write_all(line.as_bytes()).is_err()
                            || sock_write.flush().is_err()
                        {
                            break;
                        }
                    }
                }
            }
        })
        .map_err(|e| format!("Failed to spawn stdin relay thread: {e}"))?;

    let mut sock_reader = BufReader::new(stream);
    let mut line = String::new();
    let mut result = Ok(());
    loop {
        line.clear();
        match sock_reader.read_line(&mut line) {
            Ok(0) => break,
            Ok(_) => {
                if stdout.write_all(line.as_bytes()).is_err() || stdout.flush().is_err() {
                    result = Err("Failed to write JSON-RPC response to stdout".to_string());
                    break;
                }
            }
            Err(e) => {
                result = Err(format!("MCP socket read error: {e}"));
                break;
            }
        }
    }

    // Shut down the socket before returning so the upstream thread cannot write further
    // frames after server EOF or stdout failure. Do not block on `upstream.join()` unless
    // the stdin reader has already finished: generic `R: Read` (e.g., an MCP host keeping
    // stdin open) cannot be cancelled portably mid-read, and returning promptly lets
    // `mcp-stdio-bridge` exit cleanly when the server closes the connection.
    let _ = sock_reader.get_ref().shutdown(Shutdown::Both);
    if upstream.is_finished() {
        let _ = upstream.join();
    }
    result
}
