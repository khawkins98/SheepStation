fn main() {
    // Fault injection belongs only in tests. Cargo can enable debug assertions
    // in a release build, so check the profile independently of that setting.
    println!("cargo:rerun-if-changed=build.rs");
    configure_ns_ccache();
    if std::env::var_os("CARGO_FEATURE_TEST_SUPPORT").is_some()
        && std::env::var("PROFILE").as_deref() == Ok("release")
    {
        panic!("sheepstation-core test-support is forbidden in release builds");
    }
    // This private host library has no runtime binding or launch entry point.
    // Keep the actual Store/creation decoder shared with the engine so the
    // archive owner cannot invent a weaker native-state admission contract.
    let root = std::path::Path::new("../../SheepShaver/src");
    let sources = [
        "Unix/nvram_full_state_owner.cpp",
        "Unix/nvram_recovery_owner.cpp",
        "Unix/nvram_store_unix.cpp",
        "Unix/nvram_launch_owner.cpp",
        "Unix/nvram_durable_flash.cpp",
        "machine/nvram_image.cpp",
        "machine/nvram_micron_flash.cpp",
        "machine/nvram_firmware_format.cpp",
        "machine/nvram_firmware_transaction.cpp",
    ];
    let mut native = cc::Build::new();
    native.cpp(true).std("c++17").include(root.join("include"));
    for source in sources {
        let path = root.join(source);
        println!("cargo:rerun-if-changed={}", path.display());
        native.file(path);
    }
    println!("cargo:rerun-if-changed={}", root.join("include").display());
    println!(
        "cargo:rerun-if-changed={}",
        root.join("Unix/nvram_full_state_archive.hpp").display()
    );
    for helper in [
        "nvram_full_state_restore.hpp",
        "nvram_full_state_store.hpp",
        "nvram_archive_producer_lock.hpp",
    ] {
        println!(
            "cargo:rerun-if-changed={}",
            root.join("Unix").join(helper).display()
        );
    }
    native.compile("newsheep_full_state");
    if std::env::var("CARGO_CFG_TARGET_FAMILY").as_deref() == Ok("unix") {
        println!("cargo:rerun-if-changed=src/console_frame_shm.c");
        cc::Build::new()
            .file("src/console_frame_shm.c")
            .include(root.join("include"))
            .compile("console_frame_shm");
    }
    if std::env::var("CARGO_CFG_TARGET_OS").as_deref() == Ok("macos") {
        println!("cargo:rerun-if-changed=src/host_power.c");
        cc::Build::new()
            .file("src/host_power.c")
            .compile("host_power");
        println!("cargo:rerun-if-changed=src/sheeppkg_sec_macos.c");
        cc::Build::new()
            .file("src/sheeppkg_sec_macos.c")
            .compile("sheeppkg_sec_macos");
        println!("cargo:rerun-if-changed=src/media_devices_macos.mm");
        cc::Build::new()
            .cpp(true)
            .file("src/media_devices_macos.mm")
            .flag("-fobjc-arc")
            .compile("media_devices_macos");
        println!("cargo:rustc-link-lib=framework=IOKit");
        println!("cargo:rustc-link-lib=framework=CoreFoundation");
        println!("cargo:rustc-link-lib=framework=Foundation");
        println!("cargo:rustc-link-lib=framework=AVFoundation");
        println!("cargo:rustc-link-lib=framework=Security");
    }
}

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
