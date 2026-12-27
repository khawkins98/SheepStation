fn has_executable_on_path(name: &str) -> bool {
    let Some(path) = std::env::var_os("PATH") else {
        return false;
    };
    #[cfg(unix)]
    use std::os::unix::fs::PermissionsExt;
    std::env::split_paths(&path).any(|dir| {
        let candidate = dir.join(name);
        match std::fs::metadata(&candidate) {
            Ok(meta) if meta.is_file() => {
                #[cfg(unix)]
                {
                    meta.permissions().mode() & 0o111 != 0
                }
                #[cfg(not(unix))]
                {
                    true
                }
            }
            _ => false,
        }
    })
}

fn configure_ns_ccache() {
    if !has_executable_on_path("ccache") {
        return;
    }
    let Ok(repo_root) = std::path::PathBuf::from("../..").canonicalize() else {
        return;
    };
    std::env::set_var("CCACHE_BASEDIR", &repo_root);
    if std::env::var_os("NS_CCACHE_HASHDIR").as_deref() == Some(std::ffi::OsStr::new("1")) {
        std::env::remove_var("CCACHE_NOHASHDIR");
        std::env::set_var("CCACHE_HASHDIR", "1");
    } else {
        std::env::set_var("CCACHE_NOHASHDIR", "1");
    }
    let ns_ccache = repo_root.join("SheepShaver/tools/core/ns-ccache");
    let wrapper = ns_ccache
        .to_str()
        .filter(|s| ns_ccache.is_file() && !s.chars().any(char::is_whitespace));
    if let Some(wrapper) = wrapper {
        if std::env::var_os("CC").is_none() || std::env::var_os("CXX").is_none() {
            std::env::set_var("CC_KNOWN_WRAPPER_CUSTOM", "ns-ccache");
        }
        if std::env::var_os("CC").is_none() {
            std::env::set_var("CC", format!("{wrapper} cc"));
        }
        if std::env::var_os("CXX").is_none() {
            std::env::set_var("CXX", format!("{wrapper} c++"));
        }
    } else {
        if std::env::var_os("CC").is_none() {
            std::env::set_var("CC", "ccache cc");
        }
        if std::env::var_os("CXX").is_none() {
            std::env::set_var("CXX", "ccache c++");
        }
    }
}

fn main() {
    configure_ns_ccache();
    tauri_build::build()
}
