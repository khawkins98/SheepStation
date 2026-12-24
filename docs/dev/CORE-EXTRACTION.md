# Moving the VM model into sheepstation-core

Scope: [#172](https://github.com/khawkins98/SheepStation/issues/172), after
[#177](https://github.com/khawkins98/SheepStation/pull/177). VERIFIED by source inspection at
`22ec05181`. Paths below start in `SheepStation/src-tauri/src` unless specified. This is a
migration checklist. The proposed move has no build or guest verdict yet.

## What can move separately

The shell already supplies the UnClassic installer to `vm::create_profile_with_installer`.
Keep that boundary. The original issue comment overstates the production dependency cycle.

- The core now contains `media_ops`, `guest_su_editor` and `ns_flock`. Their callers
  can stay in the shell. The shell's dev-dependency enables `test-support` for the
  synthetic Software Update image and the macOS detach failure test. Keep that
  feature out of production dependencies. The release build rejects it.
- `manifest_store` includes `manifest_fs.rs` by path. Move both together and preserve shared
  fault injection for the shell tests. Update the manifest owner in
  [persistent formats](PERSISTENT-FORMATS.md) after #178 lands.
- Defer moving `guest_tools` until [#178](https://github.com/khawkins98/SheepStation/pull/178)
  lands. `VmProfile` stores its types, but only the ignored `check_local_runtime_image` test
  imports `guest_services::Disc`. Ignored tests still compile. Either move the disc validator
  with that test or extract a narrow shared reader first. Preserve the checks for wrong disc
  kinds and damaged catalog records.
- Also wait for #178 before moving `vm.rs`, `vm/tests.rs`, `staging_ops`, MCP and the stdio
  bridge. Re-read the merged changes to resource-fork bounds and guest-text handling.
  Preserve the launch restrictions from #176 when adapting supervisor calls.

## What belongs in the same compile step

Unless the following edges have been cut, move these modules together. Include the
`vm/` children and the sibling `profile_policy.rs` loaded by `#[path]`.

| From the VM model | Dependency back to the model |
| --- | --- |
| `ram_policy::validate_saved`, `system_architecture::apply_pref`, `machine_type::parse_setting` | All three use `vm::VmProfile`. |
| `newclassic_snapshot::take_with` | The snapshot policy reads `system_architecture::NEWCLASSIC`. Architecture calls `native_launcher::build_direct_managed_command`, which uses `vm::ConsoleTransport`. |
| `vm/writable_volumes.rs` calls `volumes::verify_native_hfsplus` | `volumes` calls `vm::find_host_tool`. Include `vm/exchange.rs` too. |
| `software_update::save_receipt` | `software_update::recover_before_start` takes `vm::StorageLock`. |
| `nvram_ownership::require_no_full_state_transition` | Ownership checks call `vm::require_no_policy_marker` and use `nvram_reset::MARKER`. Reset locks storage through `vm`. |

Pass the console owner PID into the launcher from the shell. Preserve
`acceptance_cli::console_owner_pid()` for managed launches. Move the battery query with
`machine_type` and expose a Rust wrapper for the supervisor's watch on the same
`host_power.c` implementation. For later moves, share `SAMEPID_RESTART_RECEIPT` with
`guest_services`, replace its update cache's `tauri::Url` dependency, and extract the plain
types and helpers imported by `staging_ops` from `commands::staging`.

## Checks before accepting the split

1. From `SheepStation/src-tauri`, capture `cargo test --locked --workspace -- --list` before
   and after each move. Compare sorted test names **with duplicates** and record intentional
   renames. Run the tests as well. The original scout's count predates new regression tests.
2. Keep the four shell-dependent worker pairs from `vm/tests.rs` with their supervisor
   fixtures. Search for `recover_refused_put_back`, `require_exchange_disk_attachable_at_launch`,
   `refresh_running_vms` and `spawn_vm`. Move `fake_running_vm` too. Update each self-exec
   `--exact` path and verify the child ran one test. Keep
   `private_disc_restart_during_validation_cancels_publication` beside shell optical checks.
3. Shell tests call `vm::test_with_library_root`. Keep the override setter and the reader
   in `overridden_library_dir` behind the **same** test configuration in core. A dependency
   does not inherit the caller's `cfg(test)`. Exercise a disposable library through the shell
   before running storage tests. Verify release builds exclude test hooks. Run
   `python3 tools/check_rust_lease_isolation.py` from the repository root.
4. Move the native NVRAM build and `full_state` callbacks together. Update
   `SheepShaver/e2e/sse2e/native_nvram.py` and its cache tests. `build_rs_cpp_inputs` reads
   only the shell build script at this baseline. The core build script now participates in freshness.
   Prove a newer C++ unit or included header makes the creator stale too. Run the archive fixture with a custom
   `CARGO_TARGET_DIR` to expose its hard-coded `CARGO_MANIFEST_DIR/target/debug` parent.
5. Check the startup chime path in `vm.rs`, rerun `pnpm check:ipc-codegen` in
   `SheepStation`, and exercise both private test selectors with `--list` before using media.
   The `check_loopback_disc` test lives in `guest_services/update_cache.rs`. Ensure the selected
   package actually lists each requested test. Use the full issue checklist for MCP packaging,
   release notices and final gates.
