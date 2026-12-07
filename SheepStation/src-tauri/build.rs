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
    tauri_build::build()
}
