# Guest files and AppleScript for MCP (#353)

> **Decisions 1 to 5 approved on 2026-12-30.** Stages 1 and 2 (messages and cancel, then reading) are
> built. Scripts (Stage 3) and creating files (Stage 4) are not built, and each waits for its own
> review. Decision 6 is provisional; 7 and 8 are open. See [Decisions](#decisions).

An AI client could see and drive Mac OS 9 but not read a file in it or run a script. This adds both
through the one Guest Agent channel, with three new permissions and three new MCP tools.

## What the code did before

Checked in the source on 2026-12-30, before Stage 1. Several points add to or correct the issue text.

| Topic | Today |
|---|---|
| Message size | 2,048 bytes each way with headers: 2,032 for a request body, 2,040 for a reply body. |
| Rate | A burst of 4 requests, then one every 500 ms. |
| Line breaks | Refused in requests, also as `\n` or `\u000a`. In replies they are **silently dropped**, with every other control character. |
| Time limit | 5 s by default, 15 s at most. The Rust and Python clients allow for 30 s, which the engine never grants. |
| Cancel | None. A request that times out before the agent took it never runs. One the agent took may still finish, and its late reply is rejected. |
| Long requests | An agent that works for more than 5 s without polling counts as absent. |
| Unknown verbs | The engine refuses them first (`unlisted verb`). An old agent that got one would answer -50, like many other errors. |
| Permissions file | An unknown permission name makes the **whole** `clients.json` unreadable. RC4 then starts with an empty temporary store: no client can connect. The real file is left alone. |
| Shared Folders | A writable folder can be added while the Mac runs, so one check before a script is not enough. |

## Messages

Existing verbs keep their format. New verbs send and return long content in parts, using the same trap,
nonce, sequence number and 2,048-byte buffer.

Built in Stage 1. The exact calls are in
[GUEST-AGENT-DESIGN.md](GUEST-AGENT-DESIGN.md#requests-and-replies-in-parts-353).

- **Request.** The first packet arrives by `poll` as now, with the total length. The agent
  fetches the rest with `more seq= off= nonce=`. The engine copies the bytes at that offset, so asking
  twice is harmless.
- **Reply.** The agent sends `part seq= off= nonce=` with its buffer, in order, then the usual `reply`,
  which must state the same total. Until then the caller sees nothing. A gap, an overlap or a total
  above the verb's limit fails the request.
- **Speed.** All parts move in one turn of the agent's event loop, so 64 KB is about 32 calls and still
  one request for the rate limit.
- **Text.** Only the fields `script` and `text` may hold line breaks and tabs. LF and CRLF become CR on
  the way in. Replies turn CR into LF. A character that Mac Roman lacks is refused, not replaced.
  Names and paths keep today's strict rule.

### Cancel, timeout and restart

- **`check seq= nonce=`** is a new call the agent makes at least every 250 ms while it works. It answers
  continue, with the time left, or stop. Any answer except continue means stop, including a
  wrong nonce after a snapshot is restored.
- **Who cancels.** Stop Control, Pause, a withdrawn permission, the user's own input, a client that
  disconnects, or the deadline. There is no cancel tool: a client's connection is busy during its call.
  The app sends the cancel on a second engine connection.
- **Deadline.** The engine keeps the time, and `check` passes it on, so there is one clock. The engine
  waits 3 s longer for the guest to confirm.
- **Replies say what is known.** `started: false` means nothing ran. `started: true` with
  `stopped: false` means the guest did not confirm. Neither MCP nor the engine ever repeats a request.
- **After an unconfirmed stop** the engine answers `agent-busy` until the agent polls again. Today it
  frees the slot at once and the next request waits behind the old work.
- **Mac restarts or is restored:** `stale-session`, with `started`. **Agent restarts:** `interrupted`, which
  MCP shows as `agent-interrupted`; the client keeps its session. Temporary files are removed when the agent
  next starts. Saving a snapshot during a script is refused.

## Permissions

| Permission | Shown as | Allows | Choices |
|---|---|---|---|
| `read_files` | Read files in Mac OS 9 | List folders, read files and script dictionaries | Deny, Allow This Session |
| `run_scripts` | Run AppleScript in Mac OS 9 | Run any script. The prompt says it can change or delete files, control apps and use the network | Deny, Allow This Session |
| `create_files` | Create files in Mac OS 9 | Create new files | Deny, Allow This Session |

- **Separate from `agent_verbs`.** An existing Always Allow gains nothing. All three show the control
  indicator and stop for Pause, Stop Control and the user's own input, like `agent_verbs`.
- **No Always Allow at first.** The app must also refuse it if a caller asks for it, not only hide the
  button.
- **The permissions file does not change,** because only Always Allow is saved. An older app reads a
  newer app's file and the reverse, with no loss.
- **If a later version saves one of them,** it must not go into `clients.json`, where RC4 would lock out
  every client. A separate file keyed by client ID works, and the app must ignore entries for clients it
  does not know. An older app would then not show or revoke those grants. Loading should also skip unknown
  names and keep them on save, starting now, to make later changes cheaper.

## MCP tools

Three tools, one per permission. All replies are marked as untrusted guest content.

**`agent_read`** (`read_files`, Stage 2; dictionaries in Stage 3)

- Takes `vm_id`, `path`, `fork?` (`data` or `resource`), `offset?`, `limit?`, `encoding?` (`base64`, to get
  text as exact bytes) and, from Stage 3, `dictionary?`. Any other argument is refused.
- A folder returns `entries`: name, kind, type, creator, both fork sizes, modified date.
- A file returns `text` or, if it is not plain text, `data_base64`, with type, creator and fork sizes.
- `dictionary: true` returns an application's commands without starting it. It reads the static `aete`
  resource only.
- Every reply has `total`, `next_offset`, `eof` and `modified`. If `modified` changes between pages, the
  client must start again.

**`agent_run_script`** (`run_scripts`, Stage 3)

- Takes `vm_id`, `script`, `timeout_ms?`.
- Returns `result`, or an error with `stage` (`compile`, `run` or `display`), `error_number`, `message`,
  `started` and `timed_out`.

**`agent_create_file`** (`create_files`, Stage 4)

- Takes `vm_id`, `path`, `type`, `creator`, and either `text` or `data_base64`. Data fork only.
- Returns the size written. Refuses if the name exists.

## Limits

These numbers are proposals. None has been measured on Mac OS 9.

| Item | Limit |
|---|---|
| Read | 16 KB per page by default, 64 KB at most. Folders: 200 entries per page |
| Script source, result | 32 KB, 32 KB. A longer result is cut and says so |
| New file | 256 KB, only if the disk keeps 5 MB free |
| Script time | 10 s by default, 60 s at most. Other verbs keep 15 s |
| Rate | The existing limit. One request at a time |

### How a runaway script stops

The agent hands AppleScript two callbacks. One runs regularly during the script: it gives time to other
apps, calls `check` and ends the script at the deadline. The other handles each Apple event the script
sends and shortens its wait to the time left. Scripts may not show dialogs of their own. The idea is from
Sprout's `script.c`; the code would be ours.

**What this cannot stop:**

- A scripting addition that never returns. Mac OS 9 has no preemption between apps, so the whole Mac
  hangs, and Force Stop is the only way out.
- Work another app has already started, or a dialog it opened. The script ends, the app carries on.
- Anything the script saved or left running, such as an applet in Startup Items.

AppleScript also needs more memory than the agent's 256 to 384 KB. Stage 3 must measure this and raise the
agent's size, or load AppleScript into temporary memory. The agent must still start if the AppleScript
extension is off.

## Risks and refusals

| Risk | Rule |
|---|---|
| Reading or changing real Mac files | File tools accept only local HFS and HFS Plus disks, by file system ID. Shared Folders, network and foreign disks are refused. The disk's name is not evidence. |
| A script and a writable shared folder | `agent_run_script` is refused while one is mounted. Adding one is refused while a script runs. Read-only folders are fine. The engine decides from its own list. |
| A script that acts later | **Not prevented.** Something it left behind can write to a folder shared afterwards. The prompt must say so. |
| Other ways to real data | **Not prevented.** A script can use the network and any writable disk attached to the Mac. |
| System Folder | Creating files is refused in the System Folder of every disk, checked by folder ID up to the root, so a name or path trick does not help. |
| Aliases | Reported as aliases, never followed. |
| Half-written files | Written to a temporary file in the same folder, then renamed. The rename fails if the name exists. |
| Creating plus opening | With `agent_open`, a new file can be a program the client wrote. Refusing some file types would not help. Treat `create_files` as equal to `run_scripts`. |
| Instructions hidden in guest text | Names, contents, results and error messages all carry the untrusted marker. |
| Private data in the log | The audit log keeps the tool, path, sizes, stage, error number and time. Never source, contents, results or AppleScript's own message, which can quote the script. Each new tool logs a fixed list of arguments, so a misspelt name leaks nothing. The engine log follows the same rule. |

## Old and new parts together

The engine ships inside the app, so only the agent can be out of step.

| Agent | App and engine | Result |
|---|---|---|
| Old | New | The four old verbs work. New tools fail with `agent-outdated` before anything reaches the guest. `get_vm_status` says `outdated`. |
| New | Old (RC4) | The agent falls back to the old poll. The four old verbs work. |
| Newer still | This version or later | The app ignores capability bits it does not know. |

Each new verb gets a number and so a capability bit. Having the bit means the agent also knows `more`,
`part` and `check`, so there is no separate protocol version. A snapshot can bring back an old agent; its
next poll shows that. Each stage that ships needs a new Guest Tools disc, and users run Setup Agent again.

## Testing each stage

All on a private clone of Mac OS 9.2.2 (ROM v02.28), each also with the agent from Guest Tools 15.
Agent replies are what is being tested, so they never decide that something happened in the guest.

| Stage | Live test | Evidence |
|---|---|---|
| 1: messages, cancel | Pages of known sizes around 2,048 and 64 KB. Cancel before pickup, during work and at the deadline. Restart, and snapshot restore, during a request | Engine log and process list. A test-only verb in a test build of the agent, never on the disc |
| 2: reading | A fixture disk with known files: both forks, Mac Roman names, empty and large files, an alias, and a file changed between pages. Shared Folders, CD and a renamed `Unix` disk | Bytes compared with the fixture the harness made. The stopped disk is unchanged |
| 3: scripts | A script that writes a file; a compile error; an endless loop; an endless Apple event; a quit during a script; a writable folder before and during a script | The file on the stopped disk; UI snapshots and guest ticks still moving; the Mac shuts down normally |
| 4: creating | New file, taken name, full disk, System Folder by several routes, power loss during a write | The stopped disk, read on the host by the existing tools |

Offline tests cover part order, limits, cancel in every state, the permission rules, an RC4-format
permissions file and the log contents. `test_gate_verdict_boundaries.py` keeps agent replies out of every
other test. Comparing a read with its fixture tests the tool and says nothing about the state of the Mac.

### Results for Stages 1 and 2

Mac OS 9.2.2 on private clones, 2026-12-30:

- **Messages.** Replies from 0 to 65,536 bytes and text up to 65,536 characters arrived exactly.
  Cancel, the time limit, an unconfirmed stop, saving a snapshot during work and restoring one behaved as
  described above.
- **Reading.** 23 forks compared with bytes made on the host all matched, apart from the line breaks in text: empty, 1 byte, around 2,048
  bytes, 64 KB and 200 KB, both forks, Mac Roman names, an alias and codes that do not print. So did a folder of
  250 files over two pages. Both an HFS and an HFS Plus disk were read, and the System Folder. A file
  saved between two pages showed a new `modified`. The `Unix` disk was refused, and the RC4 agent gave
  `agent-outdated`. No contents were in the audit or engine log.
- **Agent lost.** A test build of the agent quit in the middle of a request. The request timed out
  with `stopped: false`. About 15 s later requests and `get_vm_status` said that the agent was gone, and
  requests also said how to start it again. After it was opened from the Finder, requests worked.
- **Taking control back.** A real read is over too soon to interrupt, so `mcp-headless --slow-reads` sent
  the test agent's `test_work` in its place, through the same permission checks, cancel, engine and agent.
  Pause, Stop Control and simulated input each ended a request of 6 s within 0.35 s, with `stopped: true`
  from the guest, and the agent took the next request. After Stop Control and Resume the client had to ask
  again. This does not cover stopping inside the agent's file calls, which check after every entry or piece.
- **Restart during a request.** Mac OS waits for the agent, so the request finishes first and the next one gets
  `stale-session`. A killed engine ends the request at once.
- **Ejected disks.** Reading a disk that was ejected but still on the desktop stopped the whole Mac behind a request
  to insert it. So did opening an item on it, with or without a named application, and looking for any application
  that is not running, on any disk. The agent now answers -53 without touching the disk, which MCP shows as
  `disk-ejected`, and leaves ejected disks out of the search.
- **Renaming the `Unix` disk** is refused by Shared Folders (-44), so it cannot take a local disk's name.
- **Speed.** Reading 64 KB held the agent for at most 35 ms. A 200-entry page in a folder of 4,000 files took
  at most 110 ms. These are engine times, on a Mac whose disk image was probably cached. Nobody watched the
  mouse. The agent therefore does not pause within a page.
- **Found only live.** Host paths were removed from file contents, which damaged base64 that happened to
  look like a path. A busy agent was reported as absent.
- **Not tried live.** A file changed during a page, a disk ejected during a page, a real AppleShare server, a foreign
  disk, forks over 2 GB, and folders of more than 32,767 items.

Differences from the plan above: the agent asks `check` for the time left and keeps no deadline of its
own; a cancelled request has its own outcome, `cancelled`; the slot rule after an unconfirmed stop also
applies to the old verbs; and only `text` may hold line breaks until scripts exist.

## Decisions

Approved on 2026-12-30:

1. **Reverse the "no AppleScript, no file transfer" rule**, for these three tools only. A script has no
   real sandbox.
2. **No Always Allow for the new permissions.** Session only, refused in the backend too.
3. **Reading covers every local HFS and HFS Plus disk, System Folder included.** The prompt warns that
   mail and saved passwords may be in there. Blocking the System Folder would hide the preferences and
   extensions that help with troubleshooting, and still leave documents readable.
4. **Scripts are refused while a writable shared folder is mounted**, and adding one is refused while a
   script runs.
5. **One permission per session, no approval for each script.** People stop reading after a few, and it
   would make unattended work impossible.

Not answered:

6. **Paths in the audit log.** Provisional: logged, as `agent_open` does. You can see what was read, but
   file names can be private.
7. **Run scripts inside the agent, or in a separate helper app?** Recommended: inside, if the memory
   measurement allows. A helper would keep the agent alive after a script crash, but in Mac OS 9 a crash
   often takes everything down anyway, and it is one more thing to install.
8. **Is Stage 4 wanted?** Recommended: decide after Stage 3. Scripts can already write small files.

## Edits after approval

Each edit is made when the part it describes ships. Until then the text stays as it is.

| File | Edit |
|---|---|
| `GUEST-AGENT-DESIGN.md` | Section 1.2: add `more`, `part`, `check` and the new verb numbers. Section 5: add verbs to the table; the `list Finder windows` row stays; cut "`do script` / AppleScript compilation" and "file read/write/copy/delete" from "Explicitly excluded from v1" as each ships, keeping raw `AESend`. Section 6: add `started`, `stopped` and the new refusals. Section 7: the slot after an unconfirmed stop. Section 9: the row "Arbitrary AppleScript or raw Apple Event passthrough" keeps only raw Apple events, with a note that #353 reversed the rest and why. |
| `docs/ARCHITECTURE.md` | "Cooperative Guest Agent": the verb list. "Limits that hold without a guest agent": "strict 4-verb allowlist (no arbitrary AppleScript, raw Apple Event passthrough, or file transfer)". |
| `SheepShaver/e2e/AGENT-API.md` | The verb list in "Capability tiers", the permission list in "In-app MCP server", and "Strict allowlist" under "Non-goals and bounds". |
| `MCP-SERVER-DESIGN.md` | Section 3.1 (five permissions become more; session-only ones), the tool table, "strict 4-verb allowlist" in section 6, and the logging rules in 8.1. |
| User docs | `SheepStation/README.md` ("MCP has no file tools"), `USER-HANDBOOK.md` (permission list), the Guest Tools read-me, `CHANGELOG.md`. |
| Credits | `CREDITS.md`: Sprout, for the shared deadline, error stages, reading dictionaries without launching, and paging fields. If any code is copied, its MIT notice goes in `COPYRIGHT` after checking that file's own origins. |

Sources read at the commit pinned in the issue: Sprout's
[`script.c`](https://github.com/georgebohnisch/sprout/blob/38063041fd2735612a2c358583b0f1c710563fbf/native/classic/script.c),
[`dictionary.c`](https://github.com/georgebohnisch/sprout/blob/38063041fd2735612a2c358583b0f1c710563fbf/native/classic/dictionary.c) and
[`files.c`](https://github.com/georgebohnisch/sprout/blob/38063041fd2735612a2c358583b0f1c710563fbf/guest/files.c). Ideas only.
