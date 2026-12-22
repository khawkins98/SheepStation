/**
 * The Runs window (#2207): every emulator running on this host, and the slot runs that just
 * ended, named the way their windows are named. Developer tools only.
 *
 * It renders `sheep runs --json` (schema sheep-runs/1) and nothing else. The rows, the
 * stale-sampler rule and the $AF0 wording all come from SheepShaver/tools/sheeplib/runs.py,
 * the same code behind the terminal board, so the app and `sheep runs` cannot disagree about
 * what is running or whether a boot raised a system error. This file only lays them out.
 *
 * Observe-only, like the board it shows: no buttons here signal, stop or reap anything.
 */
import { invoke } from "@tauri-apps/api/core";
import { listen } from "@tauri-apps/api/event";

// escapeAttr, not escapeHtml: it is pure string replacement (& < > "), so renderRunsBoard
// stays testable without a DOM, and it is equally safe for text content.
import { errorMessage } from "../shared/command-error.ts";
import { escapeAttr } from "../shared/escape.ts";

/** Null-safe: a drifted schema must cost one empty field, not the whole board. */
function esc(value: unknown): string {
  return escapeAttr(String(value ?? ""));
}

/** One running emulator, as sheeplib/runs.py's Run dataclass serialises it. */
export interface RunRow {
  kind: string;            // "slot" | "unleased" (an e2e run or a hand launch)
  where: string;           // "slot0" | "pid 1234"
  emu_pid: number;
  title: string;
  elapsed_s: number | null;
  timeout_s: number | null;
  launcher: string;
  launcher_cwd: string;
  boot_log: string | null;
  last_line: string;
  af0: string;
}

/** One slot run that ended inside the window, as runs.py's Ended dataclass serialises it. */
export interface EndedRow {
  where: string;
  ended_ago_s: number;
  title: string;
  outcome: string;
  af0: string;
}

export interface RunsBoard {
  schema: string;
  generated_at: number;
  ended_window_s: number;
  running: RunRow[];
  ended: EndedRow[];
}

// 5 s, and only while the window has focus: each poll runs `sheep runs --json` (a Python start,
// several ps forks and an lsof per emulator, log tails), and a forgotten Runs window behind other
// windows must not add steady background load to a host where others take timing measurements.
const POLL_MS = 5000;

export function formatAge(s: number | null): string {
  if (s === null || s === undefined) return "?";
  if (s >= 3600) return `${Math.floor(s / 3600)}h${String(Math.floor((s % 3600) / 60)).padStart(2, "0")}m`;
  if (s >= 60) return `${Math.floor(s / 60)}m${String(s % 60).padStart(2, "0")}s`;
  return `${s}s`;
}

/**
 * How serious an $AF0 reading is, for colour only. The text itself is shown verbatim: the
 * wording ("no error sampled yet", "unmeasured (…)", "NO SAMPLE … stale") already says what
 * a reading does NOT establish, and restating it here would be a second interpretation.
 */
export function af0Tone(af0: string): "bomb" | "warn" | "plain" {
  if (/^BOMB\b/.test(af0)) return "bomb";
  if (/NO SAMPLE|unmeasured|not sampled|capped/.test(af0)) return "warn";
  return "plain";
}

function af0Cell(af0: string): string {
  if (!af0) return "";
  return `<div class="runs-row__af0 runs-af0--${af0Tone(af0)}"><span class="runs-row__key">$AF0</span> ${esc(af0)}</div>`;
}

function runningRow(r: RunRow): string {
  let clock = formatAge(r.elapsed_s);
  // A timeout of 0 (or none) means no timeout: neither "of 0s" nor OVER.
  const hasTimeout = typeof r.timeout_s === "number" && r.timeout_s > 0;
  const over = hasTimeout && r.elapsed_s !== null && r.elapsed_s > (r.timeout_s as number);
  if (hasTimeout) clock += ` of ${formatAge(r.timeout_s)}`;
  return `
    <li class="runs-row ${over ? "runs-row--over" : ""}" data-pid="${r.emu_pid}">
      <div class="runs-row__head">
        <span class="runs-row__where">${esc(r.where)}</span>
        <span class="runs-row__clock">${esc(clock)}${over ? ' <span class="runs-badge runs-badge--over">OVER</span>' : ""}</span>
        <span class="runs-row__title">${esc(r.title)}</span>
      </div>
      ${af0Cell(r.af0)}
      ${r.launcher ? `<div class="runs-row__detail"><span class="runs-row__key">by</span> ${esc(r.launcher)}</div>` : ""}
      ${r.launcher_cwd ? `<div class="runs-row__detail"><span class="runs-row__key">in</span> ${esc(r.launcher_cwd)}</div>` : ""}
      ${r.last_line ? `<div class="runs-row__log"><span class="runs-row__key">log</span> ${esc(r.last_line)}</div>`
        : r.kind === "unleased" ? `<div class="runs-row__log ss-text-muted">not a slot run: its log is not on disk until it exits</div>` : ""}
      ${r.boot_log ? `<div class="runs-row__path ss-text-muted">${esc(r.boot_log)}</div>` : ""}
    </li>`;
}

function endedRow(e: EndedRow): string {
  return `
    <li class="runs-row runs-row--ended">
      <div class="runs-row__head">
        <span class="runs-row__where">${esc(e.where)}</span>
        <span class="runs-row__clock">${esc(formatAge(e.ended_ago_s))} ago</span>
        <span class="runs-row__title">${esc(e.title)}</span>
      </div>
      <div class="runs-row__detail">${esc(e.outcome)}</div>
      ${af0Cell(e.af0)}
    </li>`;
}

/** The board's HTML. Pure, so it is unit-tested without a webview. */
export function renderRunsBoard(board: RunsBoard): string {
  const minutes = Math.round(board.ended_window_s / 60);
  return `
    <section class="runs-section" aria-label="Running emulators">
      <h2 class="runs-heading">Running <span class="runs-count">${board.running.length}</span></h2>
      ${board.running.length
        ? `<ul class="runs-list">${board.running.map(runningRow).join("")}</ul>`
        : `<p class="ss-text-muted">No emulators are running on this host.</p>`}
    </section>
    <section class="runs-section" aria-label="Recently ended slot runs">
      <h2 class="runs-heading">Ended in the last ${minutes} min <span class="runs-count">${board.ended.length}</span></h2>
      <p class="runs-note ss-text-muted">$AF0 here is DSErrCode from each run's samples; it is not a screen verdict.</p>
      ${board.ended.length ? `<ul class="runs-list">${board.ended.map(endedRow).join("")}</ul>` : `<p class="ss-text-muted">None.</p>`}
    </section>`;
}

export function renderRunsWindow(): void {
  const app = document.getElementById("app")!;
  app.innerHTML = `
    <div class="runs-window">
      <header class="runs-toolbar">
        <span class="runs-toolbar__title">Runs on this host</span>
        <span class="runs-toolbar__status ss-text-muted" id="runs-status">Loading…</span>
      </header>
      <main class="runs-board" id="runs-board" aria-live="polite"></main>
      <footer class="runs-footer ss-text-muted">Read-only. Same data as <code>sheep runs</code>; older and stuck slots: <code>ss-reap.sh --list</code>.</footer>
    </div>`;

  const boardEl = document.getElementById("runs-board")!;
  const statusEl = document.getElementById("runs-status")!;
  let inFlight = false;
  let disabled = false;

  // Expert mode turned off while this window is open: stop asking (the backend would refuse
  // anyway) and say so, rather than leave a board that silently stopped updating.
  void listen("developer-tools-changed", (event) => {
    const enabled = (event.payload as { enabled?: boolean })?.enabled;
    if (typeof enabled !== "boolean") return;
    disabled = !enabled;
    if (disabled) statusEl.textContent = "Expert mode is off; this window no longer updates.";
    else void refresh();
  });

  // `force` is for the first load: a window that opens behind another (or under a test
  // driver) must still show the board once; only the periodic refresh waits for focus.
  async function refresh(force = false): Promise<void> {
    if (inFlight || disabled) return;
    // A WebDriver-driven or freshly opened window can report hidden; the FIRST load ignores
    // that (a product-smoke run sat on "Loading…" for 30 s otherwise). Polling still pauses.
    if (!force && document.hidden) return;
    if (!force && !document.hasFocus()) {
      statusEl.textContent = statusEl.textContent?.replace(/^(Updated [^ ]+).*$/, "$1 · paused while in the background") ?? "";
      return;
    }
    inFlight = true;
    if (force) statusEl.textContent = "Asking sheep runs…";
    try {
      const board = (await invoke("list_host_runs")) as RunsBoard;
      boardEl.innerHTML = renderRunsBoard(board);
      statusEl.textContent = `Updated ${new Date(board.generated_at * 1000).toLocaleTimeString()}`;
    } catch (err) {
      // Keep the last good board on screen; say plainly that it is no longer current.
      statusEl.textContent = `Not updating: ${errorMessage(err)}`;
    } finally {
      inFlight = false;
    }
  }

  void refresh(true);
  setInterval(() => void refresh(), POLL_MS);
  document.addEventListener("visibilitychange", () => { if (!document.hidden) void refresh(); });
  window.addEventListener("focus", () => void refresh());
}
