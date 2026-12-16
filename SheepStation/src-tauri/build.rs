fn main() {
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
    }
    // Both controllers belong to the developer checkout. Bind them together
    // at build time so an incomplete kit fails before either launch path runs.
    // The release verifier rejects a GUI with these dependencies.
    #[cfg(feature = "unclassic-dev")]
    {
        let unclassic = std::path::Path::new("../../SheepShaver/tools/unclassic")
            .canonicalize()
            .expect("UnClassic needs a complete developer checkout");
        for (key, script) in [
            ("UNCLASSIC_DEV_PROVISION", "debian/provision.py"),
            ("UNCLASSIC_DEV_SUPERVISOR", "supervisor/Cargo.toml"),
        ] {
            let controller = unclassic.join(script);
            let path = controller.to_str().expect("UTF-8 checkout path");
            assert!(
                !controller.is_symlink(),
                "UnClassic requires a checkout file for {script}"
            );
            assert!(controller.is_file() && !path.contains(['\n', '\r']));
            println!("cargo:rerun-if-changed={path}");
            println!("cargo:rustc-env={key}={path}");
        }
    }
    tauri_build::build()
}
