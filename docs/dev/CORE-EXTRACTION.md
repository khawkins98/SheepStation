# SheepStation Rust workspace boundaries

[Issue #172](https://github.com/khawkins98/SheepStation/issues/172) separates the VM model
and MCP tools from the desktop shell. See [development commands](../../SheepStation/DEVELOPMENT.md#rust-workspace)
and [persistent format owners](PERSISTENT-FORMATS.md).

## Where changes belong

- `SheepStation/core` owns the VM model and its storage, firmware and boot policies.
  Keep the VM model independent of windows and application state. The shell supplies
  the UnClassic installer at the rollback boundary and passes the console owner PID to
  the native launcher. Restore admission and RPC peer checks stay with the supervisor.
- Core's build script compiles the native NVRAM and frame helpers, plus power and media
  helpers on macOS. Keep the NVRAM input scanner and creator cache tests in sync when
  adding native inputs. The shell build script handles Tauri only.
- MCP and the desktop use the same RPC and console implementations. Build the two
  binaries from the core package. Only the stdio bridge ships in the release bundle.
  Preserve guest-text markers and resource-fork bounds from
  [#178](https://github.com/khawkins98/SheepStation/pull/178).
- Core owns staging records and cancellation state. The shell handles command dispatch,
  user consent, optical checks and process supervision. Keep the guest session token
  and restart receipt checks together when changing optical handling.

## Test boundaries

Cargo does not propagate a caller's `cfg(test)` to its dependencies. The shell enables
`test-support` on its core **dev-dependency**. Keep the VM library override setter and
reader under the same condition so shell tests cannot fall through to the user library.
Never enable the feature on the production dependency. The core build script rejects
it in release builds.

Supervisor-dependent VM worker pairs remain in the shell's `src/vm/tests.rs`. Their
self-exec wrappers must select exactly one worker in the same binary. Run
`python3 tools/check_rust_lease_isolation.py` from the repository root. Private media
tests select the core library explicitly. Check filtered runs for a positive test count.

At the pre-move baseline `4b1d3d0e5`, the workspace listed 1,047 entries for 967 unique
tests. The headless binary used to compile 45 MCP, 29 RPC and six console tests a second
time through source includes. They now run once in the library. The optical restart test
`private_disc_restart_during_validation_cancels_publication` moved from
`guest_services::depot_tests` to `main_tests` so it can exercise the real shell guard.
Compare test names as well as counts when moving code.
