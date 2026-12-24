fn main() {
    // Fault injection belongs only in tests. Cargo can enable debug assertions
    // in a release build, so check the profile independently of that setting.
    println!("cargo:rerun-if-changed=build.rs");
    if std::env::var_os("CARGO_FEATURE_TEST_SUPPORT").is_some()
        && std::env::var("PROFILE").as_deref() == Ok("release")
    {
        panic!("sheepstation-core test-support is forbidden in release builds");
    }
}
