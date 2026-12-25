//! Validate webview diagnostics before preparing a companion or launching an engine.
//! Snapshot restore and acceptance runs supply their own internal environment.

use std::collections::HashMap;

/// Mirror the controls in src/shared/debug-env.ts at the IPC boundary. The
/// frontend filters local storage, but a direct invoke can bypass that filter.
pub(crate) fn validate(vars: &HashMap<String, String>, machine_target: &str) -> Result<(), String> {
    for (key, value) in vars {
        let allowed = match key.as_str() {
            // In particular, a non-boolean NS_JIT_PROFILE can name an output file.
            "NS_JIT_VERIFY"
            | "NS_JIT_NO_CHAIN"
            | "NS_JIT_NO_ROM"
            | "NS_USE_JIT"
            | "NS_JIT_TRACE_RING"
            | "NS_INPUT_LOCKOUT"
            | "NS_VNC_INPUT_TRACE"
            | "NS_JIT_PROFILE"
            | "NS_UI_FOREGROUND_SNAPSHOT" => matches!(value.as_str(), "0" | "1"),
            "NS_JIT_WATCH_ADDR" | "NS_JIT_SKIP_OPC" => true,
            // Only the WebView acceptance build needs a caller-supplied
            // request directory for guest UI observations.
            #[cfg(feature = "ui-test")]
            "NS_UI_DUMP_DIR" => true,
            // OldWorld Diagnostics exposes a free-form log path. This trusts
            // the caller's destination as before. Authorizing the path would
            // require a separate native selection flow.
            "NS_JIT_DIAG_LOG" => machine_target == "oldworld",
            _ => false,
        };
        // An empty override can remove a launcher default. The UI omits unset keys.
        if !allowed || value.is_empty() || value.contains('\0') {
            return Err(format!("Unsupported launch environment override: {key}"));
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn check(key: &str, value: &str, target: &str) -> bool {
        validate(&HashMap::from([(key.to_owned(), value.to_owned())]), target).is_ok()
    }

    #[test]
    fn diagnostics_and_console_controls_match_supported_launches() {
        assert!(validate(&HashMap::new(), "newworld").is_ok());
        for (key, value) in [
            ("NS_JIT_VERIFY", "1"),
            ("NS_JIT_NO_CHAIN", "1"),
            ("NS_JIT_NO_ROM", "1"),
            ("NS_USE_JIT", "0"),
            ("NS_JIT_TRACE_RING", "1"),
            ("NS_JIT_WATCH_ADDR", "1234,5678"),
            ("NS_JIT_SKIP_OPC", "31"),
            ("NS_INPUT_LOCKOUT", "1"),
            ("NS_VNC_INPUT_TRACE", "1"),
            ("NS_JIT_PROFILE", "1"),
            ("NS_UI_FOREGROUND_SNAPSHOT", "1"),
        ] {
            assert!(check(key, value, "newworld"), "{key}");
        }
        assert!(check("NS_JIT_DIAG_LOG", "/tmp/log", "oldworld"));
        assert!(!check("NS_JIT_DIAG_LOG", "/tmp/log", "newworld"));
        assert!(!check("NS_JIT_DIAG_LOG", "/tmp/log", "unknown"));
    }

    #[test]
    fn only_acceptance_builds_allow_webview_dump_directories() {
        for target in ["oldworld", "newworld"] {
            assert_eq!(
                check("NS_UI_DUMP_DIR", "/tmp/UI tests", target),
                cfg!(feature = "ui-test")
            );
        }
    }

    #[test]
    fn untrusted_launch_cannot_replace_or_unset_internal_environment() {
        for target in ["oldworld", "newworld"] {
            for key in [
                "NS_DUMP_ROM",
                "NS_M18_DISK_ISO",
                "NS_JIT_RING_DUMP_PATH",
                "NS_ATA_DRIVER_OVERLAY",
                "HARNESS_DIAGNOSTICS",
                "NS_M18_GUEST_VM_OFF",
                "NS_SNAPSHOT_RAM_MMAP",
                "NS_GUEST_AGENT_NONCE",
                "NS_OTHER",
                "PATH",
                "DYLD_INSERT_LIBRARIES",
                "LD_PRELOAD",
                "ns_use_jit",
                "NS_USE_JIT=X",
            ] {
                for value in ["1", ""] {
                    let vars = HashMap::from([
                        ("NS_USE_JIT".to_owned(), "0".to_owned()),
                        (key.to_owned(), value.to_owned()),
                    ]);
                    assert!(validate(&vars, target).is_err(), "{target}: {key}");
                }
            }
            assert!(!check("NS_JIT_PROFILE", "/tmp/log", target));
            assert!(!check("NS_UI_DUMP_DIR", "a\0b", target));
            assert!(!check("NS_USE_JIT", "", target));
        }
    }
}
