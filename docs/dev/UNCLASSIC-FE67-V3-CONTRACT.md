# UnClassic FE67 v3 + Framed virtio-serial MUX Contract

This document specifies the wire contract across the three UnClassic layers:
1. Classic Mac client (`SheepShaver/tools/unclassic/applications/mac/`)
2. SheepShaver C++ engine + Tauri launcher (`SheepShaver/src/include/unclassic_sessions.h`, `unclassic_sessions_mem.h`, `unclassic_sessions_transport.h`, `SheepStation/src-tauri/src/unclassic_mac.rs`)
3. Host RFB terminator + Debian 13 headless Sway / `wayvnc` supervisor (`SheepShaver/tools/unclassic/supervisor/`, Linux `mux`)

Canonical C/C++ constants live in [`SheepShaver/src/include/unclassic_abi_v3.h`](../../SheepShaver/src/include/unclassic_abi_v3.h).

---

## 1. Guest <-> Emulator `FE67` v3 ABI (`[UNCLASSIC3]`)

All multi-byte fields on the wire are big-endian. Requests are passed as a Pascal string (`len <= 255`) to `M68K_EMUL_OP_DEBUG_STR` (`0xfe67`). Replies return in `D0..D3`.

### 1.1 Request Header (28 bytes)

| Offset | Size | Field | Notes |
|---|---:|---|---|
| `0` | 12 | `magic` | `"[UNCLASSIC3]"` |
| `12` | 1 | `version` | `3` (`UC3_ABI_VERSION`) |
| `13` | 1 | `op` | `Uc3Op` ASCII tag (`O, Q, P, F, I, Z, C, U, X, L, N, G, B`) |
| `14` | 2 | `flags` | Op-specific subop/flags (`be16`) |
| `16` | 4 | `session_id` | Dynamic session ID (`be32`, `0` on `Open`/`List`/`InstallRequest`) |
| `20` | 4 | `generation` | Monotonic session generation (`be32`, `0` on `Open`/`List`/`InstallRequest`) |
| `24` | 4 | `grant` | Focus grant token (`be32`, `0` unless required) |

### 1.2 Reply Status (`D0`)

- `0`: uninitialized, bad magic, or transport absent.
- `(D0 & 0xFFFF8000) == 0x55430000`: Success (`low 15 bits` = op-specific flags/count).
- `(D0 & 0xFFFF8000) == 0x55438000`: Explicit refusal (`low 15 bits` = `Uc3Error`).

### 1.3 Operations

| Op | Code | Request Payload (after 28-byte header) | `D0..D3` Reply |
|---|---|---|---|
| `Open` | `'O'` | `buf_addr(be32)`, `buf_len(be32)`, `width(be16)`, `height(be16)`, `row_bytes(be16)`, `pixel_depth(u8: 32 or 16)`, `app_id_len(u8: 1..64)`, `app_id` | `D0=ok`, `D1=session_id`, `D2=generation`, `D3=3` |
| `Acquire` | `'Q'` | empty (`flags` bit 0 = request refresh) | `D0=ok \| acq_flags`, `D1=rev` (on `FRAME`) / `(w<<16)\|h` (on `RESIZED`) / `close_reason` (`0..3`, on `CLOSED`), `D2=(top<<16)\|left`, `D3=(bottom<<16)\|right` |
| `Present` | `'P'` | `revision(be32)` (`flags` bit 0 = `UC3_PRESENT_DROPPED`) | `D0=ok`, `D1=revision` |
| `Focus` | `'F'` | empty (`flags`: `1`=acquire, `0`=release) | `D0=ok`, `D1=grant` (acquire) or `0` (release) |
| `Input` | `'I'` | `flags=Uc3InputKind`; `KEY_DOWN/UP`: `mac_vkey(u8), key_flags(u8), modifiers(be16), char(u8), rsv(u8)`; `MODIFIERS`: `modifiers(be16)`; `POINTER_MOVE/BTN`: `x(be16), y(be16), buttons(u8), rsv(u8)`; `WHEEL`: `x,y,dx,dy(be16)`; `RELEASE_ALL`: `reason(be16)`; `MENU (8)`: `active(u8), rsv(u8)` (translated by engine to `UC3H_MENU (14)`) | `D0=ok` |
| `Resize` | `'Z'` | `buf_addr(be32)`, `buf_len(be32)`, `width(be16)`, `height(be16)`, `row_bytes(be16)`, `pixel_depth(u8)`, `rsv(u8)` | `D0=ok`, `D1=generation` |
| `ClipboardOp` | `'C'` | `flags=Uc3ClipOp`; `PUT`: `buf_addr(be32), byte_len(be32)`; `GET`: `buf_addr(be32), cap_len(be32)`; `ARM_COPY`: empty | `PUT`: `D0=ok`; `ARM`: `D0=ok`, `D1=req_id`; `GET`: `D0=ok`, `D1=written`, `D2=total` |
| `Pause` | `'U'` | empty (`flags`: `1`=pause, `0`=resume) | `D0=ok`, `D1=paused` |
| `Close` | `'X'` | empty | `D0=ok` |
| `List` | `'L'` | `buf_addr(be32), buf_cap(be32)` | `D0=ok \| count` (`UC3_ERR_NOT_READY` while pending; `UC3_ERR_BUSY` on concurrent op; `UC3_ERR_OVERFLOW` with `D2=total` if `buf_cap < total`), `D1=written`, `D2=total` |
| `InstallRequest` | `'N'` | `buf_addr(be32), buf_cap(be32), op_kind(u8: 1=install,0=uninstall), flatpak_id_len(u8), flatpak_id` | `D0=ok \| status` (`UC3_ERR_NOT_READY` while pending; `UC3_ERR_BUSY` on concurrent op; `UC3_ERR_OVERFLOW` with `D2=total` if `buf_cap < total`), `D1=written`, `D2=total` |
| `OpenURL` | `'G'` | `url_addr(be32), url_len(be32)` (`8..2048` printable ASCII `http://`/`https://`) | `D0=ok` |
| `InboxPut` | `'B'` | `flags` bit 0=commit, `buf_addr(be32), chunk_len(be32), total_len(be32), offset(be32), name_len(u8), name` (`<= 16 MiB` total, `<= 32 KiB` chunk) | `D0=ok` |

### 1.4 Guest Memory & Coherent VM-ON Invariants

1. `UnclassicSessions` registers no static `"WCMAGRLP"` slots; `Open` allocates a dynamic slot (`1..UC3_MAX_SESSIONS`) and opens an `O_NONBLOCK` `AF_UNIX` stream to `$NS_UNCLASSIC_DIR/uc3` (fallback `$NS_UNCLASSIC_PAIR/uc3`), verifying socket ownership and non-symlink status via `lstat()`. Setting `NS_UNCLASSIC_SOCKET` acts as a hard disable/refusal sentinel (connections fail closed cleanly). Control requests (`List`, `InstallRequest`) open `uc3` on demand as well.
2. Canonical `app_id` grammar across all admission boundaries: `^[a-z0-9][a-z0-9._-]{0,63}$` (`uc3_valid_app_id()`).
3. Wire minimum `row_bytes` alignment is 4 bytes (`(row_bytes & 3) == 0`) with `row_bytes <= 0x3FFF`; the Classic Mac client aligns `PixMap.rowBytes` to 16 bytes (`uc3_calc_rowbytes()`). `width` in `64..2048`, `height` in `64..2048`, `row_bytes >= width * (pixel_depth / 8)`, and `row_bytes * height <= buf_len <= 64 MiB`. Active sessions must register logically AND live-physically non-overlapping guest buffers.
4. Every guest buffer write (`Acquire` dirty rects, `ClipboardOp` `GET`) and read (`ClipboardOp` `PUT`) validates every 4 KiB page via `vm_guest_buffer_host_access_ex(..., VMGB_ACCESS_WRITE / VMGB_ACCESS_READ, ...)`, explicitly refusing `VMGB_SERVED_FLAT_NO_MMU` (unbacked flat pointers), unbacked physical spans, physical aliases to forbidden ranges or other sessions (computed from `RAMBaseHost` on both `host_region` and `translated` routes), and:
   - LowMem (`addr < 0x2000`)
   - `ROM` (`[ROMBase, ROMBase + ROM_AREA_SIZE)`)
   - `MMIO` (interval check via `MMIOBusSpanIntersects()` / `MMIOApertureSpanInRange()` and `vm_is_mmio()`)
   - `SheepMem` (`[ns_sheepmem_data_base, ns_sheepmem_data_base + ns_sheepmem_data_size)`)
   - `KernelDataAddr` (`[KernelDataAddr, +KERNEL_AREA_SIZE)`, `[KERNEL_DATA_BASE, +KERNEL_AREA_SIZE)`, `[KERNEL_DATA2_BASE, +KERNEL_AREA_SIZE)`)
5. Focus handoff (`UC3_OP_FOCUS` `flags=1`) revokes clipboard grants, sends `UC3H_INPUT(RELEASE_ALL)` + `UC3H_FOCUS(0)` (closing the prior stream if control queue delivery fails), and clears the previous owner grant before issuing focus to the new session. All `UC3_OP_CLIPBOARD` operations require the active focus grant, and `UC3H_CLIP_DATA` is accepted only when its `flags` matches the active one-use `UC3H_CLIP_ARM_COPY` request token under the current focus grant.
6. `EmulOpResetGuestServices()` retires all open sessions and re-arms `UnclassicSessions` cleanly across `Special -> Restart`.
7. Control transactions (`List`, `InstallRequest`) are single-flight and per-transaction: while a control request is pending, any concurrent control op with a different reply kind, payload, or destination buffer fails with `UC3_ERR_BUSY` without disturbing the active request. If `buf_cap < total`, the engine refuses the reply with `UC3_ERR_OVERFLOW` (`D1=0`, `D2=total`) without writing truncated bytes. Upon delivery or failure, the engine closes `ctrl_fd_` and resets control RX/TX state so idle clients never pin an open connection in `uc-supervisor`.

---

## 2. Host Unix Socket Wire (`$NS_UNCLASSIC_DIR/uc3`)

Each `Open` creates one `AF_UNIX` `SOCK_STREAM` connection framed as `[type: u16 BE][flags: u16 BE][len: u32 BE][payload: len bytes]`:

- **Emulator -> Host**:
  - `UC3H_OPEN (1)`: `session_id(u32), generation(u32), width(u16), height(u16), pixel_depth(u8), app_id_len(u8), app_id`
  - `UC3H_PRESENT (5)`: `revision(u32)` (`flags` bit 0 = `UC3H_PRESENT_DROPPED` when the engine dropped a stale pre-resize frame and releases credit)
  - `UC3H_FOCUS (6)`: `focused(u8)`
  - `UC3H_INPUT (7)`: `kind(u8), flags(u8), payload(...)`
  - `UC3H_RESIZE (8)`: `width(u16), height(u16), pixel_depth(u8), rsv(u8)` (`flags` = monotonic `resize_seq`)
  - `UC3H_CLIP_PUT (9)`: UTF-8 bytes
  - `UC3H_CLIP_ARM_COPY (10)`: empty
  - `UC3H_PAUSE (12)`: `paused(u8)`
  - `UC3H_CLOSE (13)`: empty
  - `UC3H_MENU (14)`: `active(u8)`
  - `UC3H_REFRESH (15)`: empty (bounded full-frame refresh request on `Acquire` `flags=1`)
  - `UC3H_LIST (16)`: empty (request installed + manifest catalog entries and Classic icon suites)
  - `UC3H_INSTALL_REQ (18)`: `op_kind(u8), flatpak_id_len(u8), flatpak_id`
  - `UC3H_OPEN_URL (20)`: `url_bytes...` (`http://` or `https://`)
  - `UC3H_INBOX_PUT (21)`: `commit(u8), offset(be32), total(be32), name_len(u8), name, chunk_bytes...`
- **Host -> Emulator**:
  - `UC3H_FRAME (2)`: `revision(u32), fb_width(u16), fb_height(u16), frame_flags(u16), rect_count(u16)`, followed by either inline rects `[x(u16), y(u16), w(u16), h(u16), pixel_bytes...]` or — when `UC3H_FRAME_SHM (1<<2)` is set in `frame_flags` — `[shm_name_len(u8)][shm_name: ^ucfb-...]` followed by `rect_count` 8-byte dirty rects `[x(u16), y(u16), w(u16), h(u16)]` referencing pixels in the POSIX SHM mapping. Pixels use `k32ARGBPixelFormat` BE (`0xFF, R, G, B`) or `RGB555` BE (`UC3H_FRAME_DEPTH16`). Header `flags` echoes the active `resize_seq`; mismatched frames are dropped and acknowledged with `UC3H_PRESENT_DROPPED` (queued in a bounded 8-entry FIFO ring buffer per session on transient `UC3_ERR_BUSY` so earlier credit releases are preserved).
  - `UC3H_RESIZED (3)`: `width(u16), height(u16), flags(u16)`
  - `UC3H_CLOSED (4)`: `reason(u32)` (`0` = graceful Linux app exit, `1` = protocol/mux error, `2` = Linux app/compositor crash or unconfirmed close, `3` = transport EOF / truncated frame)
  - `UC3H_CLIP_DATA (11)`: UTF-8 bytes (emitted ONLY after `UC3H_CLIP_ARM_COPY` + `ServerCutText`).
  - `UC3H_LIST_REPLY (17)`: `flags=count(u16)`, payload `[count(u16)][items...]` (including 1600-byte Classic icon suites).
  - `UC3H_INSTALL_REPLY (19)`: `flags=status(0=ok,1=denied,2=error)`, payload `[ok(u8)][item or err_len(u16)+err]`.

---

## 3. Framed `virtio-serial` MUX (`uc.mux`)

All graphical sessions between the host RFB relay and the Linux session supervisor share a single `virtio-serial` port (`uc.mux`) using 12-byte big-endian headers:

`[channel_id: u16 BE][epoch: u32 BE][flags: u16 BE][len: u32 BE][payload: len bytes]` (`len <= 1 MiB`)

- `channel_id == 0`: VM-level control (`UC3_MUX_HELLO` with `<euid> <pid> <boot_id>`).
- `channel_id >= 1`: Per-session channel. Every `OPEN` increments `epoch` monotonically; both sides drop any frame whose `epoch != active_epoch[channel_id]`, preventing mid-frame crash bytes from desynchronizing a reused channel's `RFB 003.008` stream.
- `UC3_MUX_OPEN (0x0002)`: Host -> Linux, payload `<app_id>\0<width>x<height>`.
- `UC3_MUX_READY (0x0004)`: Linux -> Host, payload `<pid>[ wayvnc=<wayvnc_pid>]` (after private Sway `xwayland disable` + `wayvnc --unix-socket` + approved executable `/proc/<pid>/exe` check).
- `UC3_MUX_DATA (0x0001)`: Bidirectional raw RFB byte stream chunks.
- `UC3_MUX_CLOSE (0x0008)` / `UC3_MUX_ERROR (0x0010)` / `UC3_MUX_RESET_ACK (0x0020)` / `UC3_MUX_QUARANTINED (0x0080)`: Clean process-group reap, epoch retirement barrier, and failed-reap channel quarantine until supervisor replacement. On Linux -> Host `UC3_MUX_CLOSE`, payload is a 4-byte big-endian `close_reason` (`0` = clean app exit, `2` = app/compositor crash or non-zero exit; omitted/unrecognized defaults to `2` = `UC3_CLOSE_APP_FAILED`, while `UC3_MUX_ERROR` maps to `1` = `UC3_CLOSE_ERROR`).
- `UC3_MUX_HELLO (0x0040)`: Channel 0 initial guest greeting (`<euid> <pid> <boot_id>`).
- `UC3_MUX_ACTION (0x0100)`: Host -> Linux per-session control action: subtype `1` (`OPEN_URL` for browser sessions) or subtype `2` (`INBOX_PUT` staged inside `<home>/.local/share/unclassic-inbox` via `os.OpenRoot`).
- `uc.print`: Private virtio-serial PDF bridge framing `[name_len(be32), name, pdf_len(be32), %PDF-...]` (`<= 64 MiB`) into SheepStation's host Prints folder.
