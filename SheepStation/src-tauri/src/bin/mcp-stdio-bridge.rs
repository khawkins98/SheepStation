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

#[derive(Debug, PartialEq, Eq)]
enum TokenSource {
    Flag,
    File,
    Env,
}

/// Decide where the pairing token comes from, and what to tell the user about it.
///
/// Order: `--token`, then `--token-file`, then `SHEEPSTATION_MCP_TOKEN`. An explicit flag
/// wins because the environment is inherited and easy to forget: it used to override
/// `--token-file` without a word, so a stale exported token made a correct config fail to
/// authenticate. `--token` stays supported but is flagged, since command-line arguments are
/// readable by every local user through the process list.
fn choose_token_source(
    has_flag: bool,
    has_file: bool,
    has_env: bool,
) -> (Option<TokenSource>, Vec<&'static str>) {
    let mut warnings = Vec::new();
    let source = if has_flag {
        warnings.push(
            "warning: --token is visible to other local users in the process list; prefer --token-file",
        );
        if has_file {
            warnings.push("warning: --token-file is ignored because --token was given");
        }
        Some(TokenSource::Flag)
    } else if has_file {
        Some(TokenSource::File)
    } else if has_env {
        Some(TokenSource::Env)
    } else {
        None
    };
    if has_env && matches!(source, Some(TokenSource::Flag | TokenSource::File)) {
        warnings.push(
            "warning: SHEEPSTATION_MCP_TOKEN is set but ignored because a token option was given",
        );
    }
    (source, warnings)
}

fn run() -> Result<(), String> {
    let mut mcp_dir = bridge::default_mcp_dir();
    let env_token: Option<String> = env::var("SHEEPSTATION_MCP_TOKEN")
        .ok()
        .map(|s| s.trim().to_string())
        .filter(|s| !s.is_empty());
    let mut flag_token: Option<String> = None;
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
                flag_token = Some(val);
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

    let (source, warnings) = choose_token_source(
        flag_token.is_some(),
        token_file.is_some(),
        env_token.is_some(),
    );
    // stderr only: stdout carries the MCP stream.
    for warning in warnings {
        eprintln!("mcp-stdio-bridge: {warning}");
    }
    let token = match source {
        Some(TokenSource::Flag) => flag_token,
        Some(TokenSource::File) => match token_file {
            Some(ref tf) => Some(read_token_file(tf)?),
            None => None,
        },
        Some(TokenSource::Env) => env_token,
        None => None,
    };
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

#[cfg(test)]
mod tests {
    use super::{choose_token_source, TokenSource};

    #[test]
    fn explicit_token_options_beat_the_environment_and_say_so() {
        let (source, warnings) = choose_token_source(false, true, true);
        assert_eq!(source, Some(TokenSource::File));
        assert!(warnings.iter().any(|w| w.contains("SHEEPSTATION_MCP_TOKEN")));

        let (source, warnings) = choose_token_source(true, true, false);
        assert_eq!(source, Some(TokenSource::Flag));
        assert!(warnings.iter().any(|w| w.contains("process list")));
        assert!(warnings.iter().any(|w| w.contains("--token-file is ignored")));
    }

    #[test]
    fn single_sources_resolve_without_precedence_warnings() {
        assert_eq!(choose_token_source(false, true, false), (Some(TokenSource::File), vec![]));
        assert_eq!(choose_token_source(false, false, true), (Some(TokenSource::Env), vec![]));
        assert_eq!(choose_token_source(false, false, false), (None, vec![]));
    }
}
