/**
 * The Inspector window: JIT stats, timeline, log, registers, memory, hot blocks.
 *
 * Its own Tauri window, and therefore its own copy of module state — `init()` in main.ts has
 * always branched on `?inspector=` and returned, so this was already a separate app sharing a
 * file. Moved out unchanged (#814); the filesystem now says what the runtime already did.
 *
 * Dependencies measured before the move rather than assumed: across ~970 lines it reaches outside
 * itself for `escapeHtml`, `invoke`, `showToast`, `pickFile`, and exactly one read of `vms` (a name
 * lookup, passed in here as an argument). It never calls render(), bindEvents() or handleAction(),
 * and never reads selectedVmId, runningVmIds, currentView, wizardState or settingsSection.
 */
import { invoke } from "@tauri-apps/api/core";
import { emit, listen, type UnlistenFn } from "@tauri-apps/api/event";

import {
  VM_DEBUG_ENV_UPDATED_EVENT,
  filterDebugEnvVars,
  readDebugEnvVars,
  updateDebugEnvVar,
  type DebugEnvUpdatedPayload,
} from "../shared/debug-env.ts";
import { errorCode, errorMessage } from "../shared/command-error.ts";
import { invokeIpc, type VmInspectorState } from "../shared/ipc-types.ts";
import { escapeAttr, escapeHtml } from "../shared/escape.ts";
import { extractSnapshotFrontApp, formatFrontAppDisplay } from "../shared/front-app.ts";
import { showToast } from "../shared/toast.ts";
import { pickFile } from "../shared/pick-file.ts";

// Whether a profiling session is currently recording in this window.
let inspectorRecording = false;

interface ProfileEvent {
  ts: number;
  kind: string;
  payload: string;
}
interface ProfileSession {
  vmId: string;
  vmName: string;
  startTime: number;
  endTime: number;
  events: ProfileEvent[];
  statsSnapshots: { ts: number; stats: any }[];
  guestSnapshots: { ts: number; state: any }[];
}
let inspectorRecordedEvents: ProfileEvent[] = [];
let inspectorStatsSnapshots: { ts: number; stats: any }[] = [];
let inspectorGuestSnapshots: { ts: number; state: any }[] = [];
let inspectorRecordStartTime = 0;

const INSPECTOR_TABS: readonly { id: string; label: string }[] = [
  { id: "overview", label: "Overview" },
  { id: "timeline", label: "Timeline" },
  { id: "log", label: "Log" },
  { id: "registers", label: "Registers" },
  { id: "memory", label: "Memory" },
  { id: "hotblocks", label: "Hot Blocks" },
  { id: "analysis", label: "Analysis" },
  { id: "compare", label: "Compare" },
  { id: "debug", label: "Debug" },
];

const fmtCount = (n: unknown): string =>
  escapeHtml(typeof n === "number" && Number.isFinite(n) ? n.toLocaleString() : n == null ? "0" : String(n));

export function renderInspectorWindow(vmId: string, vmName: string): () => void {
  const app = document.getElementById("app")!;
  const initialJitProfile = readDebugEnvVars(vmId).NS_JIT_PROFILE === "1";

  // Keep section navigation in a WAI-ARIA tablist with roving tabindex so keyboard and
  // VoiceOver users can move directly between inspector sections.
  // Design reference: utmapp/UTM (VMWizardView.swift, Apache-2.0) and
  // insidegui/VirtualBuddy (VirtualBuddyGuest/GuestAppDelegate.swift, BSD-2-Clause),
  // with original TypeScript implementation in SheepStation.
  app.innerHTML = `
    <div class="inspector-window">
      <div class="inspector-toolbar">
        <span class="inspector-toolbar__title">Inspector</span>
        <div style="flex:1"></div>
        <span id="inspector-rpc-status" class="ss-text-muted" style="font-size: 10px;"></span>
        <button class="btn btn-secondary btn-sm" id="inspector-load-session">Load…</button>
        <button class="btn btn-secondary btn-sm" id="inspector-record-btn">Record</button>
      </div>
        <div class="inspector-toolbar__tabs" role="tablist" aria-label="Inspector sections" aria-orientation="vertical">
          ${INSPECTOR_TABS.map((t, index) => `
          <button
            type="button"
            class="inspector-toolbar__tab${index === 0 ? " inspector-toolbar__tab--active" : ""}"
            id="inspector-tab-${t.id}"
            role="tab"
            aria-selected="${index === 0 ? "true" : "false"}"
            aria-controls="panel-${t.id}"
            tabindex="${index === 0 ? "0" : "-1"}"
            data-panel="${t.id}"
          >${t.label}</button>`).join("")}
        </div>
      <div class="inspector-panels">
        <div class="inspector-panel" id="panel-overview" role="tabpanel" aria-labelledby="inspector-tab-overview" tabindex="0">
          <div class="inspector-section">
            <h3 class="inspector-heading">Guest State</h3>
            <div id="insp-guest-state" class="inspector-guest-state">
              <p class="ss-text-muted">Waiting for data...</p>
            </div>
          </div>
          <div class="inspector-section">
            <h3 class="inspector-heading">JIT Stats</h3>
            <div id="insp-stats" class="inspector-stats"><p class="ss-text-muted">Waiting for data...</p></div>
          </div>
        </div>
        <div class="inspector-panel" id="panel-timeline" role="tabpanel" aria-labelledby="inspector-tab-timeline" tabindex="0" style="display:none">
          <div class="inspector-section">
            <h3 class="inspector-heading">Session Timeline</h3>
            <div id="insp-session-info" class="ss-text-muted" style="margin-bottom: 8px;"></div>
            <div id="insp-sparkline" class="inspector-sparkline"></div>
          </div>
          <div class="inspector-section">
            <h3 class="inspector-heading">Events</h3>
            <div id="insp-signals" class="inspector-signals"><p class="ss-text-muted">No events yet.</p></div>
          </div>
          <div class="inspector-section" id="insp-session-detail" style="display:none;">
            <h3 class="inspector-heading">Session Stats Over Time</h3>
            <div id="insp-session-stats" class="inspector-log"></div>
          </div>
        </div>
        <div class="inspector-panel" id="panel-log" role="tabpanel" aria-labelledby="inspector-tab-log" tabindex="0" style="display:none">
          <div class="inspector-section">
            <h3 class="inspector-heading">Emulator Log</h3>
            <div id="insp-log" class="inspector-log"><p class="ss-text-muted">No log output yet.</p></div>
          </div>
        </div>
        <div class="inspector-panel" id="panel-registers" role="tabpanel" aria-labelledby="inspector-tab-registers" tabindex="0" style="display:none">
          <div class="inspector-section">
            <h3 class="inspector-heading">PowerPC Registers</h3>
            <button class="btn btn-secondary btn-sm" id="insp-refresh-regs">↻ Snapshot</button>
            <div id="insp-registers" style="margin-top: 8px;">
              <p class="ss-text-muted">Click "Snapshot" to capture register state (requires a running Mac and its connection).</p>
            </div>
          </div>
        </div>
        <div class="inspector-panel" id="panel-memory" role="tabpanel" aria-labelledby="inspector-tab-memory" tabindex="0" style="display:none">
          <div class="inspector-section">
            <h3 class="inspector-heading">Guest Memory</h3>
            <div style="display: flex; gap: 8px; align-items: center; margin-bottom: 8px;">
              <label style="font-size: 11px; font-weight: 600;">Address:</label>
              <input type="text" class="input" id="insp-mem-addr" value="0x00000000" style="width: 120px; font-family: 'SF Mono', Menlo, monospace; font-size: 11px;" />
              <label style="font-size: 11px; font-weight: 600;">Bytes:</label>
              <select class="input" id="insp-mem-len" style="width: 80px; font-size: 11px;">
                <option value="64">64</option>
                <option value="128">128</option>
                <option value="256" selected>256</option>
                <option value="512">512</option>
                <option value="1024">1024</option>
              </select>
              <button class="btn btn-secondary btn-sm" id="insp-mem-read">Read</button>
            </div>
            <div class="inspector-section" style="margin-bottom: 8px;">
              <div style="display: flex; gap: 8px; flex-wrap: wrap;">
                <button class="btn btn-secondary btn-sm" data-memaddr="0x00000000">Low Memory</button>
                <button class="btn btn-secondary btn-sm" data-memaddr="0x00000910">CurApName</button>
                <button class="btn btn-secondary btn-sm" data-memaddr="0x000009D6">WindowList</button>
                <button class="btn btn-secondary btn-sm" data-memaddr="0x50000000">ROM Base</button>
                <button class="btn btn-secondary btn-sm" data-memaddr="0x10000000">RAM Base</button>
              </div>
            </div>
            <div id="insp-mem-dump" class="inspector-log">
              <pre class="inspector-log-pre" id="insp-mem-content">Click "Read" or a preset to view guest memory.</pre>
            </div>
          </div>
        </div>
        <div class="inspector-panel" id="panel-hotblocks" role="tabpanel" aria-labelledby="inspector-tab-hotblocks" tabindex="0" style="display:none">
          <div class="inspector-section">
            <h3 class="inspector-heading">Hot Blocks (B1 Profiler)</h3>
            <p class="ss-text-muted" style="margin-bottom: 8px;">Requires <code>NS_JIT_PROFILE=1</code> — enable Execution Profiler in the Debug tab or Settings → Diagnostics before starting this Mac.</p>
            <button class="btn btn-secondary btn-sm" id="insp-refresh-profile">↻ Refresh</button>
            <div id="insp-hotblocks" style="margin-top: 8px;">
              <p class="ss-text-muted">Click "Refresh" to load profiler data.</p>
            </div>
          </div>
          <div class="inspector-section">
            <h3 class="inspector-heading">Block Timing (P3)</h3>
            <p class="ss-text-muted" style="margin-bottom: 8px;">Wall-clock time per block — which blocks consume the most CPU time.</p>
            <button class="btn btn-secondary btn-sm" id="insp-refresh-timing">↻ Refresh</button>
            <div id="insp-timing" style="margin-top: 8px;">
              <p class="ss-text-muted">Click "Refresh" after a profiled run.</p>
            </div>
            <div id="insp-flame" style="margin-top: 16px;"></div>
          </div>
          <div class="inspector-section">
            <h3 class="inspector-heading">Interpreter Fallbacks</h3>
            <p class="ss-text-muted" style="margin-bottom: 8px;">PCs where the JIT fell through to the interpreter — potential optimization targets.</p>
            <button class="btn btn-secondary btn-sm" id="insp-refresh-fallbacks">↻ Refresh</button>
            <div id="insp-fallbacks" style="margin-top: 8px;">
              <p class="ss-text-muted">Click "Refresh" after a profiled run.</p>
            </div>
          </div>
        </div>
        <div class="inspector-panel" id="panel-analysis" role="tabpanel" aria-labelledby="inspector-tab-analysis" tabindex="0" style="display:none">
          <div class="inspector-section">
            <h3 class="inspector-heading">Instruction Mix</h3>
            <p class="ss-text-muted" style="margin-bottom: 8px;">Which PPC opcodes execute most — identifies optimization targets.</p>
            <button class="btn btn-secondary btn-sm" id="insp-refresh-opcmix">↻ Refresh</button>
            <div id="insp-opcmix" style="margin-top: 8px;"><p class="ss-text-muted">Click "Refresh" after a profiled run.</p></div>
          </div>
          <div class="inspector-section">
            <h3 class="inspector-heading">Region Heat Map</h3>
            <p class="ss-text-muted" style="margin-bottom: 8px;">Execution density by 64K address region — ROM vs RAM vs DR emulator.</p>
            <button class="btn btn-secondary btn-sm" id="insp-refresh-heatmap">↻ Refresh</button>
            <div id="insp-heatmap" style="margin-top: 8px;"><p class="ss-text-muted">Click "Refresh" after a profiled run.</p></div>
          </div>
        </div>
        <div class="inspector-panel" id="panel-compare" role="tabpanel" aria-labelledby="inspector-tab-compare" tabindex="0" style="display:none">
          <div class="inspector-section">
            <h3 class="inspector-heading">Session Comparison</h3>
            <p class="ss-text-muted" style="margin-bottom: 8px;">Load two .sheepshaver-profile files to compare before/after a change.</p>
            <div style="display: flex; gap: 8px; margin-bottom: 12px;">
              <button class="btn btn-secondary btn-sm" id="insp-compare-a">Load Baseline (A)</button>
              <span id="insp-compare-a-label" class="ss-text-muted" style="line-height: 28px;">—</span>
            </div>
            <div style="display: flex; gap: 8px; margin-bottom: 12px;">
              <button class="btn btn-secondary btn-sm" id="insp-compare-b">Load Changed (B)</button>
              <span id="insp-compare-b-label" class="ss-text-muted" style="line-height: 28px;">—</span>
            </div>
            <div id="insp-compare-result"></div>
          </div>
        </div>
        <div class="inspector-panel" id="panel-debug" role="tabpanel" aria-labelledby="inspector-tab-debug" tabindex="0" style="display:none">
          <div class="inspector-section">
            <h3 class="inspector-heading">Runtime Controls</h3>
            <div class="form-group">
              <label>Input Lockout</label>
              <select class="input" id="insp-input-lockout">
                <option value="0">Off — host input active</option>
                <option value="1">On — automation (RPC) only</option>
              </select>
            </div>
            <div class="form-group">
              <label>Frameskip</label>
              <select class="input" id="insp-frameskip">
                ${[0,1,2,4,8,12].map(v => `<option value="${v}">${v === 0 ? "Max (60fps)" : `Every ${v}${v === 1 ? "st" : v === 2 ? "nd" : "th"} (${Math.round(60/v)}fps)`}</option>`).join("")}
              </select>
            </div>
            <div class="form-group">
              <label for="debug-NS_JIT_PROFILE">Execution Profiler (B1)</label>
              <select class="input" id="debug-NS_JIT_PROFILE">
                <option value="" ${initialJitProfile ? "" : "selected"}>Off</option>
                <option value="1" ${initialJitProfile ? "selected" : ""}>On — count per-block executions (minimal overhead)</option>
              </select>
              <p class="ss-text-muted">Counts how many times each JIT block is dispatched. View results in the Hot Blocks tab. Syncs with Diagnostics; takes effect on the next Start.</p>
            </div>
            <div class="form-group">
              <label>RPC Stats Query</label>
              <button class="btn btn-secondary btn-sm" id="insp-rpc-query">Query via RPC</button>
              <pre id="insp-rpc-result" class="inspector-log-pre" style="margin-top: 8px; min-height: 40px;"></pre>
            </div>
          </div>
        </div>
      </div>
    </div>
  `;

  // Synchronize active class, aria-selected, roving tabindex, and visible panel in one place
  // so clicks, arrow-key navigation, and programmatic tab jumps never drift apart.
  const activateInspectorTab = (panelName: string, moveFocus = false): void => {
    const tabButtons = [...app.querySelectorAll(".inspector-toolbar__tab")] as HTMLElement[];
    for (const tab of tabButtons) {
      const isSelected = tab.dataset.panel === panelName;
      tab.classList.toggle("inspector-toolbar__tab--active", isSelected);
      tab.setAttribute("aria-selected", isSelected ? "true" : "false");
      tab.setAttribute("tabindex", isSelected ? "0" : "-1");
      if (isSelected && moveFocus) tab.focus();
    }
    app.querySelectorAll(".inspector-panel").forEach((p) => {
      (p as HTMLElement).style.display = p.id === `panel-${panelName}` ? "" : "none";
    });
  };

  // Tab switching (click + WAI-ARIA arrow/Home/End keyboard navigation)
  const tabButtons = [...app.querySelectorAll(".inspector-toolbar__tab")] as HTMLElement[];
  tabButtons.forEach((tab, index) => {
    tab.addEventListener("click", () => {
      const panelName = tab.dataset.panel;
      if (panelName) activateInspectorTab(panelName);
    });
    tab.addEventListener("keydown", (event) => {
      const key = (event as KeyboardEvent).key;
      let nextIndex: number | null = null;
      if (key === "ArrowRight" || key === "ArrowDown") {
        nextIndex = (index + 1) % tabButtons.length;
      } else if (key === "ArrowLeft" || key === "ArrowUp") {
        nextIndex = (index - 1 + tabButtons.length) % tabButtons.length;
      } else if (key === "Home") {
        nextIndex = 0;
      } else if (key === "End") {
        nextIndex = tabButtons.length - 1;
      }
      if (nextIndex === null) return;
      event.preventDefault();
      const nextPanel = tabButtons[nextIndex]?.dataset.panel;
      if (nextPanel) activateInspectorTab(nextPanel, true);
    });
  });

  // Record button
  document.getElementById("inspector-record-btn")?.addEventListener("click", async () => {
    inspectorRecording = !inspectorRecording;
    const btn = document.getElementById("inspector-record-btn")!;
    if (inspectorRecording) {
      inspectorRecordedEvents = [];
      inspectorStatsSnapshots = [];
      inspectorGuestSnapshots = [];
      inspectorRecordStartTime = Date.now();
      btn.textContent = "Stop recording";
      btn.classList.add("btn-danger-hover");
      showToast("Recording session — events, stats, and guest state will be captured...", "info", 3000);
    } else {
      btn.textContent = "Record";
      btn.classList.remove("btn-danger-hover");

      const session: ProfileSession = {
        vmId,
        vmName,
        startTime: inspectorRecordStartTime,
        endTime: Date.now(),
        events: inspectorRecordedEvents,
        statsSnapshots: inspectorStatsSnapshots,
        guestSnapshots: inspectorGuestSnapshots,
      };

      // Save to file via Tauri
      try {
        const path = await invoke("save_profile_session", { session: JSON.stringify(session) }) as string;
        showToast(`Session saved: ${path.split("/").pop()} (${inspectorRecordedEvents.length} events, ${inspectorStatsSnapshots.length} snapshots)`, "success", 8000);
      } catch (err) {
        showToast(`Failed to save session: ${errorMessage(err)}`, "error");
      }
    }
  });

  // RPC controls
  const updateRpcStatus = (connected: boolean) => {
    const el = document.getElementById("inspector-rpc-status");
    if (el) el.innerHTML = connected
      ? '<span style="color: var(--ss-success);">● RPC connected</span>'
      : '<span style="color: var(--ss-text-dim);">○ RPC disconnected — start a Mac first</span>';
  };

  const rpcCall = async <T>(fn: () => Promise<T>, label: string): Promise<T | null> => {
    try {
      const result = await fn();
      updateRpcStatus(true);
      return result;
    } catch (err) {
      const code = errorCode(err);
      const msg = errorMessage(err);
      if (
        code === "rpc_error"
        || code === "not_found"
        || code === "not_running"
        || msg.includes("not available")
        || msg.includes("No such file")
        || msg.includes("not running")
      ) {
        updateRpcStatus(false);
      } else {
        showToast(`${label}: ${msg}`, "error");
      }
      return null;
    }
  };

  updateRpcStatus(false); // initial state

  document.getElementById("insp-input-lockout")?.addEventListener("change", async (e) => {
    const val = (e.target as HTMLSelectElement).value;
    await rpcCall(
      () => invoke("rpc_set_input_lockout", { id: vmId, enabled: val === "1" }),
      "Input lockout"
    );
  });

  document.getElementById("insp-frameskip")?.addEventListener("change", async (e) => {
    const val = parseInt((e.target as HTMLSelectElement).value);
    await rpcCall(
      () => invoke("rpc_set_frameskip", { id: vmId, value: val }),
      "Frameskip"
    );
  });

  const jitProfileSelect = document.getElementById("debug-NS_JIT_PROFILE") as HTMLSelectElement | null;
  jitProfileSelect?.addEventListener("change", () => {
    const saved = updateDebugEnvVar(vmId, "NS_JIT_PROFILE", jitProfileSelect.value);
    void emit(VM_DEBUG_ENV_UPDATED_EVENT, { id: vmId, values: saved }).catch(() => {});
  });

  let disposed = false;
  let unlistenDebugEnv: UnlistenFn | null = null;
  void listen<DebugEnvUpdatedPayload>(VM_DEBUG_ENV_UPDATED_EVENT, (event) => {
    const payload = event.payload;
    if (payload?.id !== vmId || !payload.values) return;
    const select = document.getElementById("debug-NS_JIT_PROFILE") as HTMLSelectElement | null;
    if (!select) return;
    const nextValue = filterDebugEnvVars(payload.values).NS_JIT_PROFILE === "1" ? "1" : "";
    if (select.value !== nextValue) select.value = nextValue;
  }).then((unlisten) => {
    if (disposed) unlisten();
    else unlistenDebugEnv = unlisten;
  }).catch(() => {});

  document.getElementById("insp-rpc-query")?.addEventListener("click", async () => {
    const result = await rpcCall(
      () => invoke("rpc_get_stats", { id: vmId }) as Promise<string>,
      "Stats query"
    );
    const el = document.getElementById("insp-rpc-result");
    if (el) el.textContent = result || "(This Mac is not running, or its connection is down)";
  });

  // Register snapshot
  let prevRegs: Record<string, string> = {};
  document.getElementById("insp-refresh-regs")?.addEventListener("click", async () => {
    const result = await rpcCall(
      () => invoke("rpc_dump_registers", { id: vmId }) as Promise<string>,
      "Register dump"
    );
    const el = document.getElementById("insp-registers");
    if (!el || !result) {
      if (el) el.innerHTML = '<p class="ss-text-muted">Failed — this Mac is not running, or its connection is down.</p>';
      return;
    }
    try {
      const regs = JSON.parse(result);
      const gprs = regs.gpr as string[];
      let html = '<div class="register-grid">';
      // SPRs
      for (const [name, val] of [["PC", regs.pc], ["LR", regs.lr], ["CTR", regs.ctr], ["CR", regs.cr], ["XER", regs.xer]]) {
        const changed = prevRegs[name] && prevRegs[name] !== val;
        html += `<div class="register-cell ${changed ? "register-cell--changed" : ""}"><span class="register-cell__name">${name}</span><span class="register-cell__value">${escapeHtml(val)}</span></div>`;
        prevRegs[name] = val;
      }
      html += '</div><div class="register-grid" style="margin-top: 8px;">';
      // GPRs
      for (let i = 0; i < 32; i++) {
        const name = `r${i}`;
        const val = gprs[i];
        const changed = prevRegs[name] && prevRegs[name] !== val;
        html += `<div class="register-cell ${changed ? "register-cell--changed" : ""}"><span class="register-cell__name">${name}</span><span class="register-cell__value">${escapeHtml(val)}</span></div>`;
        prevRegs[name] = val;
      }
      html += '</div>';
      el.innerHTML = html;
    } catch {
      el.innerHTML = `<pre class="inspector-log-pre">${escapeHtml(result)}</pre>`;
    }
  });

  // Load session file
  document.getElementById("inspector-load-session")?.addEventListener("click", async () => {
    const path = await pickFile("Select .sheepshaver-profile", [
      { name: "Profile Sessions", extensions: ["sheepshaver-profile", "json"] }
    ]);
    if (!path) return;
    try {
      const content = await invoke("read_file_contents", { path }) as string;
      const session = JSON.parse(content) as ProfileSession;
      renderLoadedSession(session);
    } catch (err) {
      showToast(`Failed to load session: ${errorMessage(err)}`, "error");
    }
  });

  function renderLoadedSession(session: ProfileSession) {
    const events = Array.isArray(session.events) ? session.events : [];
    const statsSnapshots = Array.isArray(session.statsSnapshots) ? session.statsSnapshots : [];
    const startTs = Number(session.startTime) || 0;
    const endTs = Number(session.endTime) || startTs;
    // Session info
    const infoEl = document.getElementById("insp-session-info");
    if (infoEl) {
      const duration = ((endTs - startTs) / 1000).toFixed(1);
      infoEl.innerHTML = `<strong>${escapeHtml(session.vmName)}</strong> · ${escapeHtml(duration)}s · ${fmtCount(events.length)} events · ${fmtCount(statsSnapshots.length)} stats snapshots`;
    }

    // Sparkline — simple text-based chart of block execution rate over time
    const sparkEl = document.getElementById("insp-sparkline");
    if (sparkEl && statsSnapshots.length > 1) {
      const rates = statsSnapshots.map(s => {
        const r = s?.stats?.rate || "0";
        return parseFloat(r) || 0;
      });
      const max = Math.max(...rates, 0.1);
      const barHeight = 40;
      const barWidth = Math.max(2, Math.floor(400 / rates.length));
      const bars = rates.map(r => {
        const h = Math.max(1, Math.round((r / max) * barHeight));
        return `<div class="sparkline-bar" style="height:${h}px;width:${barWidth}px;" title="${r.toFixed(1)}M/s"></div>`;
      }).join("");
      sparkEl.innerHTML = `
        <div class="sparkline-chart" style="height:${barHeight}px;">${bars}</div>
        <div class="ss-text-muted" style="font-size: 9px;">Block execution rate over time (peak: ${max.toFixed(1)}M/s)</div>
      `;
    }

    // Events timeline
    const signalsEl = document.getElementById("insp-signals");
    if (signalsEl && events.length > 0) {
      signalsEl.innerHTML = events.map(e => {
        const elapsed = (((Number(e?.ts) || startTs) - startTs) / 1000).toFixed(1);
        return `<div class="inspector-signal">
          <span class="inspector-signal__time">${escapeHtml(elapsed)}s</span>
          <span class="inspector-signal__tag">${escapeHtml(e?.kind)}</span>
          <span class="ss-text-muted">${escapeHtml(String(e?.payload ?? "").substring(0, 100))}</span>
        </div>`;
      }).join("");
    }

    // Stats table
    const detailEl = document.getElementById("insp-session-detail");
    const statsEl = document.getElementById("insp-session-stats");
    if (detailEl && statsEl && statsSnapshots.length > 0) {
      detailEl.style.display = "";
      statsEl.innerHTML = `<table style="width:100%; font-size: 10px; font-family: 'SF Mono', Menlo, monospace; border-collapse: collapse;">
        <tr style="color: var(--ss-text-muted);"><th style="text-align:left; padding: 2px 4px;">Time</th><th>Blocks</th><th>Rate</th><th>Compiled</th><th>j2i</th><th>CPU</th><th>RSS</th></tr>
        ${statsSnapshots.map(s => {
          const elapsed = (((Number(s?.ts) || startTs) - startTs) / 1000).toFixed(1);
          const st = s?.stats ?? {};
          return `<tr style="border-top: 1px solid var(--ss-border);">
            <td style="padding: 2px 4px;">${escapeHtml(elapsed)}s</td>
            <td style="text-align:center;">${escapeHtml(st.blocks || "—")}</td>
            <td style="text-align:center;">${escapeHtml(st.rate || "—")}</td>
            <td style="text-align:center;">${escapeHtml(st.compiled || "—")}</td>
            <td style="text-align:center;">${escapeHtml(st.j2i || "—")}</td>
            <td style="text-align:center;">${escapeHtml(st.cpu || "—")}</td>
            <td style="text-align:center;">${escapeHtml(st.rss || "—")}</td>
          </tr>`;
        }).join("")}
      </table>`;
    }

    // Switch to Timeline tab
    activateInspectorTab("timeline");
  }

  // Hot Blocks profiler (B1)
  document.getElementById("insp-refresh-profile")?.addEventListener("click", async () => {
    const result = await rpcCall(
      () => invoke("rpc_get_profile", { id: vmId }) as Promise<string>,
      "Profile data"
    );
    const el = document.getElementById("insp-hotblocks");
    if (!el || !result) {
      if (el) el.innerHTML = '<p class="ss-text-muted">Not available — enable NS_JIT_PROFILE=1 in Diagnostics or the Debug tab and restart this Mac.</p>';
      return;
    }
    try {
      const profile = JSON.parse(result);
      if (!profile.enabled) {
        el.innerHTML = '<p class="ss-text-muted">Profiler not enabled. Set NS_JIT_PROFILE=1 in Diagnostics or the Debug tab and restart this Mac.</p>';
        return;
      }
      const blocks = profile.blocks || [];
      el.innerHTML = `
        <div class="ss-text-muted" style="margin-bottom: 8px;">
          Total dispatches: <strong>${fmtCount(profile.total)}</strong> · Unique blocks: <strong>${fmtCount(profile.uniqueBlocks)}</strong>
        </div>
        <table style="width:100%; font-size: 10px; font-family: 'SF Mono', Menlo, monospace; border-collapse: collapse;">
          <tr style="color: var(--ss-text-muted);">
            <th style="text-align:left; padding: 2px 4px;">#</th>
            <th style="text-align:left;">PC</th>
            <th style="text-align:right;">Count</th>
            <th style="text-align:right;">%</th>
            <th style="text-align:left; padding-left: 8px;">Bar</th>
          </tr>
          ${blocks.map((b: any, i: number) => {
            const barWidth = Math.max(1, Math.round(b.pct * 2));
            return `<tr style="border-top: 1px solid var(--ss-border);">
              <td style="padding: 2px 4px; color: var(--ss-text-dim);">${i + 1}</td>
              <td style="padding: 2px 4px;"><a href="#" data-action="mem-jump" data-memaddr="${escapeAttr(String(b.pc ?? ""))}" style="color: var(--ss-accent);">${escapeHtml(b.pc)}</a></td>
              <td style="text-align:right; padding: 2px 4px;">${fmtCount(b.count)}</td>
              <td style="text-align:right; padding: 2px 4px;">${b.pct?.toFixed(1)}%</td>
              <td style="padding: 2px 4px 2px 8px;"><div style="background: var(--ss-accent); height: 10px; width: ${barWidth}px; border-radius: 2px;"></div></td>
            </tr>`;
          }).join("")}
        </table>
      `;

      // Wire up PC links to jump to memory viewer
      el.querySelectorAll("[data-action='mem-jump']").forEach(link => {
        link.addEventListener("click", (e) => {
          e.preventDefault();
          const addr = (link as HTMLElement).dataset.memaddr;
          if (addr) {
            const addrInput = document.getElementById("insp-mem-addr") as HTMLInputElement;
            if (addrInput) addrInput.value = addr;
            // Switch to memory tab
            activateInspectorTab("memory");
            readMemory();
          }
        });
      });
    } catch {
      el.innerHTML = `<pre class="inspector-log-pre">${escapeHtml(result)}</pre>`;
    }
  });

  // Session comparison
  let compareA: ProfileSession | null = null;
  let compareB: ProfileSession | null = null;

  const loadSessionFile = async (label: string): Promise<ProfileSession | null> => {
    const path = await pickFile(`Select ${label} .sheepshaver-profile`, [
      { name: "Profile Sessions", extensions: ["sheepshaver-profile", "json"] }
    ]);
    if (!path) return null;
    try {
      const content = await invoke("read_file_contents", { path }) as string;
      return JSON.parse(content) as ProfileSession;
    } catch (err) {
      showToast(`Failed to load: ${errorMessage(err)}`, "error");
      return null;
    }
  };

  const renderComparison = () => {
    const el = document.getElementById("insp-compare-result");
    if (!el || !compareA || !compareB) return;

    const eventsA = Array.isArray(compareA.events) ? compareA.events : [];
    const eventsB = Array.isArray(compareB.events) ? compareB.events : [];
    const snapsA = Array.isArray(compareA.statsSnapshots) ? compareA.statsSnapshots : [];
    const snapsB = Array.isArray(compareB.statsSnapshots) ? compareB.statsSnapshots : [];

    const startA = Number(compareA.startTime) || 0;
    const endA = Number(compareA.endTime) || startA;
    const startB = Number(compareB.startTime) || 0;
    const endB = Number(compareB.endTime) || startB;
    const durA = ((endA - startA) / 1000).toFixed(1);
    const durB = ((endB - startB) / 1000).toFixed(1);

    // Compare average stats
    const avgStat = (snaps: ProfileSession["statsSnapshots"], key: string): string => {
      const vals = snaps.map(s => (s?.stats as any)?.[key] || "").filter(Boolean);
      return vals.length > 0 ? vals[vals.length - 1] : "—";
    };

    const statKeys = ["blocks", "rate", "compiled", "j2i", "cpu", "rss"];
    const rows = statKeys.map(key => {
      const a = avgStat(snapsA, key);
      const b = avgStat(snapsB, key);
      return `<tr style="border-top: 1px solid var(--ss-border);">
        <td style="padding: 2px 8px; font-weight: 600;">${key}</td>
        <td style="padding: 2px 8px; text-align: center;">${escapeHtml(a)}</td>
        <td style="padding: 2px 8px; text-align: center;">${escapeHtml(b)}</td>
      </tr>`;
    }).join("");

    el.innerHTML = `
      <table style="width:100%; font-size: 11px; border-collapse: collapse; margin-bottom: 16px;">
        <tr style="color: var(--ss-text-muted);">
          <th style="text-align:left; padding: 2px 8px;">Metric</th>
          <th style="text-align:center;">A (baseline)</th>
          <th style="text-align:center;">B (changed)</th>
        </tr>
        <tr style="border-top: 1px solid var(--ss-border);">
          <td style="padding: 2px 8px; font-weight: 600;">Duration</td>
          <td style="padding: 2px 8px; text-align: center;">${escapeHtml(durA)}s</td>
          <td style="padding: 2px 8px; text-align: center;">${escapeHtml(durB)}s</td>
        </tr>
        <tr style="border-top: 1px solid var(--ss-border);">
          <td style="padding: 2px 8px; font-weight: 600;">Events</td>
          <td style="padding: 2px 8px; text-align: center;">${fmtCount(eventsA.length)}</td>
          <td style="padding: 2px 8px; text-align: center;">${fmtCount(eventsB.length)}</td>
        </tr>
        <tr style="border-top: 1px solid var(--ss-border);">
          <td style="padding: 2px 8px; font-weight: 600;">Snapshots</td>
          <td style="padding: 2px 8px; text-align: center;">${fmtCount(snapsA.length)}</td>
          <td style="padding: 2px 8px; text-align: center;">${fmtCount(snapsB.length)}</td>
        </tr>
        ${rows}
      </table>
      <h4 style="font-size: 12px; margin-bottom: 8px;">Rate Over Time</h4>
      <div style="display: flex; gap: 16px;">
        <div style="flex:1;">
          <div class="ss-text-muted" style="font-size: 10px; margin-bottom: 4px;">A (baseline)</div>
          <div class="sparkline-chart" style="height: 30px;">
            ${snapsA.map(s => {
              const r = parseFloat(s?.stats?.rate) || 0;
              const h = Math.max(1, Math.round((r / 2) * 30));
              return `<div class="sparkline-bar" style="height:${h}px;width:4px;" title="${r.toFixed(1)}M/s"></div>`;
            }).join("")}
          </div>
        </div>
        <div style="flex:1;">
          <div class="ss-text-muted" style="font-size: 10px; margin-bottom: 4px;">B (changed)</div>
          <div class="sparkline-chart" style="height: 30px;">
            ${snapsB.map(s => {
              const r = parseFloat(s?.stats?.rate) || 0;
              const h = Math.max(1, Math.round((r / 2) * 30));
              return `<div class="sparkline-bar" style="height:${h}px;width:4px;background:var(--ss-success);" title="${r.toFixed(1)}M/s"></div>`;
            }).join("")}
          </div>
        </div>
      </div>
    `;
  };

  document.getElementById("insp-compare-a")?.addEventListener("click", async () => {
    compareA = await loadSessionFile("Baseline (A)");
    const label = document.getElementById("insp-compare-a-label");
    if (label) {
      const startA = Number(compareA?.startTime) || 0;
      const endA = Number(compareA?.endTime) || startA;
      label.textContent = compareA ? `${compareA.vmName} (${((endA - startA) / 1000).toFixed(0)}s)` : "—";
    }
    if (compareA && compareB) renderComparison();
  });

  document.getElementById("insp-compare-b")?.addEventListener("click", async () => {
    compareB = await loadSessionFile("Changed (B)");
    const label = document.getElementById("insp-compare-b-label");
    if (label) {
      const startB = Number(compareB?.startTime) || 0;
      const endB = Number(compareB?.endTime) || startB;
      label.textContent = compareB ? `${compareB.vmName} (${((endB - startB) / 1000).toFixed(0)}s)` : "—";
    }
    if (compareA && compareB) renderComparison();
  });

  // Instruction mix
  document.getElementById("insp-refresh-opcmix")?.addEventListener("click", async () => {
    const result = await rpcCall(() => invoke("rpc_get_opcode_mix", { id: vmId }) as Promise<string>, "Opcode mix");
    const el = document.getElementById("insp-opcmix");
    if (!el || !result) { if (el) el.innerHTML = '<p class="ss-text-muted">Not available — start this Mac with NS_JIT_PROFILE=1 in Diagnostics or the Debug tab, then Refresh.</p>'; return; }
    try {
      const data = JSON.parse(result);
      if (!data.enabled) { el.innerHTML = '<p class="ss-text-muted">Profiler not enabled.</p>'; return; }
      const opcodes = data.opcodes || [];
      el.innerHTML = `
        <table style="width:100%; font-size: 10px; font-family: 'SF Mono', Menlo, monospace; border-collapse: collapse;">
          <tr style="color: var(--ss-text-muted);"><th style="text-align:left; padding: 2px 4px;">Opcode</th><th>Name</th><th style="text-align:right;">Count</th><th style="text-align:right;">%</th><th style="padding-left: 8px;">Bar</th></tr>
          ${opcodes.map((o: any) => {
            const barW = Math.max(1, Math.round(o.pct * 3));
            return `<tr style="border-top: 1px solid var(--ss-border);">
              <td style="padding: 2px 4px;">${escapeHtml(o.opc)}</td>
              <td style="padding: 2px 4px;">${escapeHtml(o.name)}</td>
              <td style="text-align:right; padding: 2px 4px;">${fmtCount(o.count)}</td>
              <td style="text-align:right; padding: 2px 4px;">${o.pct?.toFixed(1)}%</td>
              <td style="padding: 2px 4px 2px 8px;"><div style="background: var(--ss-accent); height: 10px; width: ${barW}px; border-radius: 2px;"></div></td>
            </tr>`;
          }).join("")}
        </table>`;
    } catch { el.innerHTML = `<pre class="inspector-log-pre">${escapeHtml(result)}</pre>`; }
  });

  // Heat map
  document.getElementById("insp-refresh-heatmap")?.addEventListener("click", async () => {
    const result = await rpcCall(() => invoke("rpc_get_heatmap", { id: vmId }) as Promise<string>, "Heat map");
    const el = document.getElementById("insp-heatmap");
    if (!el || !result) { if (el) el.innerHTML = '<p class="ss-text-muted">Not available — start this Mac with NS_JIT_PROFILE=1 in Diagnostics or the Debug tab, then Refresh.</p>'; return; }
    try {
      const data = JSON.parse(result);
      if (!data.enabled) { el.innerHTML = '<p class="ss-text-muted">Profiler not enabled.</p>'; return; }
      const regions = data.regions || [];
      const maxPct = Math.max(...regions.map((r: any) => r.pct), 1);
      el.innerHTML = `
        <div style="display: flex; flex-wrap: wrap; gap: 4px; margin-bottom: 12px;">
          ${regions.slice(0, 30).map((r: any) => {
            const intensity = Math.min(255, Math.round((r.pct / maxPct) * 255));
            const color = r.label === "ROM" ? `rgb(${intensity}, ${Math.round(intensity*0.4)}, 0)`
                        : r.label === "DR" ? `rgb(${intensity}, ${intensity}, 0)`
                        : `rgb(0, ${Math.round(intensity*0.6)}, ${intensity})`;
            return `<div title="${escapeAttr(String(r.base ?? ""))} (${escapeAttr(String(r.label ?? ""))}) — ${r.pct.toFixed(1)}%" style="width: 24px; height: 24px; background: ${color}; border-radius: 3px; border: 1px solid var(--ss-border);"></div>`;
          }).join("")}
        </div>
        <div style="font-size: 10px; margin-bottom: 8px;">
          <span style="color: rgb(200,80,0);">■</span> ROM
          <span style="color: rgb(200,200,0); margin-left: 8px;">■</span> DR
          <span style="color: rgb(0,100,200); margin-left: 8px;">■</span> RAM
        </div>
        <table style="width:100%; font-size: 10px; font-family: 'SF Mono', Menlo, monospace; border-collapse: collapse;">
          <tr style="color: var(--ss-text-muted);"><th style="text-align:left; padding: 2px 4px;">Region</th><th>Type</th><th style="text-align:right;">Count</th><th style="text-align:right;">%</th></tr>
          ${regions.map((r: any) => `
          <tr style="border-top: 1px solid var(--ss-border);">
            <td style="padding: 2px 4px;"><a href="#" data-action="mem-jump" data-memaddr="${escapeAttr(String(r.base ?? ""))}" style="color: var(--ss-accent);">${escapeHtml(r.base)}</a></td>
            <td style="padding: 2px 4px;">${escapeHtml(r.label)}</td>
            <td style="text-align:right; padding: 2px 4px;">${fmtCount(r.count)}</td>
            <td style="text-align:right; padding: 2px 4px;">${r.pct?.toFixed(1)}%</td>
          </tr>`).join("")}
        </table>`;
      // Wire PC links
      el.querySelectorAll("[data-action='mem-jump']").forEach(link => {
        link.addEventListener("click", (e) => {
          e.preventDefault();
          const addr = (link as HTMLElement).dataset.memaddr;
          if (addr) {
            const addrInput = document.getElementById("insp-mem-addr") as HTMLInputElement;
            if (addrInput) addrInput.value = addr;
            activateInspectorTab("memory");
            readMemory();
          }
        });
      });
    } catch { el.innerHTML = `<pre class="inspector-log-pre">${escapeHtml(result)}</pre>`; }
  });

  // Block timing (P3)
  document.getElementById("insp-refresh-timing")?.addEventListener("click", async () => {
    const result = await rpcCall(
      () => invoke("rpc_get_timing", { id: vmId }) as Promise<string>,
      "Timing data"
    );
    const el = document.getElementById("insp-timing");
    if (!el || !result) {
      if (el) el.innerHTML = '<p class="ss-text-muted">Not available — start this Mac with NS_JIT_PROFILE=1 in Diagnostics or the Debug tab, then Refresh.</p>';
      return;
    }
    try {
      const data = JSON.parse(result);
      if (!data.enabled) {
        el.innerHTML = '<p class="ss-text-muted">Profiler not enabled.</p>';
        return;
      }
      const blocks = data.blocks || [];
      const totalMs = (data.totalTimeNs || 0) / 1e6;
      el.innerHTML = `
        <div class="ss-text-muted" style="margin-bottom: 8px;">
          Total measured time: <strong>${totalMs.toFixed(1)} ms</strong>
        </div>
        <table style="width:100%; font-size: 10px; font-family: 'SF Mono', Menlo, monospace; border-collapse: collapse;">
          <tr style="color: var(--ss-text-muted);">
            <th style="text-align:left; padding: 2px 4px;">#</th>
            <th style="text-align:left;">PC</th>
            <th style="text-align:right;">Time</th>
            <th style="text-align:right;">%</th>
            <th style="text-align:right;">Count</th>
            <th style="text-align:right;">Avg</th>
            <th style="text-align:left; padding-left: 8px;">Bar</th>
          </tr>
          ${blocks.map((b: any, i: number) => {
            const timeMs = (b.timeNs || 0) / 1e6;
            const barWidth = Math.max(1, Math.round(b.pct * 2));
            return `<tr style="border-top: 1px solid var(--ss-border);">
              <td style="padding: 2px 4px; color: var(--ss-text-dim);">${i + 1}</td>
              <td style="padding: 2px 4px;"><a href="#" data-action="mem-jump" data-memaddr="${escapeAttr(String(b.pc ?? ""))}" style="color: var(--ss-accent);">${escapeHtml(b.pc)}</a></td>
              <td style="text-align:right; padding: 2px 4px;">${timeMs.toFixed(1)}ms</td>
              <td style="text-align:right; padding: 2px 4px;">${b.pct?.toFixed(1)}%</td>
              <td style="text-align:right; padding: 2px 4px;">${fmtCount(b.count)}</td>
              <td style="text-align:right; padding: 2px 4px;">${b.avgNs?.toFixed(0)}ns</td>
              <td style="padding: 2px 4px 2px 8px;"><div style="background: var(--ss-danger); height: 10px; width: ${barWidth}px; border-radius: 2px;"></div></td>
            </tr>`;
          }).join("")}
        </table>
      `;

      // Wire up PC links
      el.querySelectorAll("[data-action='mem-jump']").forEach(link => {
        link.addEventListener("click", (e) => {
          e.preventDefault();
          const addr = (link as HTMLElement).dataset.memaddr;
          if (addr) {
            const addrInput = document.getElementById("insp-mem-addr") as HTMLInputElement;
            if (addrInput) addrInput.value = addr;
            activateInspectorTab("memory");
            readMemory();
          }
        });
      });

      // Flame chart visualization
      const flameEl = document.getElementById("insp-flame");
      if (flameEl && blocks.length > 0) {
        const chartW = 600;
        const rowH = 18;
        const labelW = 80;
        const barArea = chartW - labelW - 4;
        const maxPct = Math.max(...blocks.map((b: any) => b.pct || 0));
        const rows = blocks.slice(0, 40); // top 40 hottest blocks
        const chartH = rows.length * rowH + 30;

        const bars = rows.map((b: any, i: number) => {
          const w = Math.max(2, Math.round((b.pct / maxPct) * barArea));
          const y = i * rowH;
          const timeMs = ((b.timeNs || 0) / 1e6).toFixed(1);
          const hue = Math.max(0, 60 - (b.pct / maxPct) * 60); // red=hot, yellow=warm
          return `<g>
            <text x="0" y="${y + 13}" fill="var(--ss-text-muted)" font-size="9" font-family="'SF Mono',Menlo,monospace">${escapeHtml(b.pc)}</text>
            <rect x="${labelW}" y="${y + 2}" width="${w}" height="${rowH - 4}" rx="2"
                  fill="hsl(${hue}, 85%, 50%)" opacity="0.85">
              <title>${escapeHtml(b.pc)}: ${timeMs}ms (${b.pct?.toFixed(1)}%), ${fmtCount(b.count)} calls, avg ${b.avgNs?.toFixed(0)}ns</title>
            </rect>
            ${w > 50 ? `<text x="${labelW + 4}" y="${y + 13}" fill="#fff" font-size="8" font-family="'SF Mono',Menlo,monospace">${timeMs}ms</text>` : ""}
          </g>`;
        }).join("");

        flameEl.innerHTML = `
          <h4 style="font-size: 12px; margin-bottom: 8px;">Flame Chart — Top ${rows.length} Blocks by Time</h4>
          <div style="overflow-x: auto;">
            <svg width="${chartW}" height="${chartH}" xmlns="http://www.w3.org/2000/svg">
              ${bars}
            </svg>
          </div>
        `;
      }
    } catch {
      el.innerHTML = `<pre class="inspector-log-pre">${escapeHtml(result)}</pre>`;
    }
  });

  // Fallback trace
  document.getElementById("insp-refresh-fallbacks")?.addEventListener("click", async () => {
    const result = await rpcCall(
      () => invoke("rpc_get_fallbacks", { id: vmId }) as Promise<string>,
      "Fallback data"
    );
    const el = document.getElementById("insp-fallbacks");
    if (!el || !result) {
      if (el) el.innerHTML = '<p class="ss-text-muted">Not available — enable NS_JIT_PROFILE=1 in Diagnostics or the Debug tab and restart.</p>';
      return;
    }
    try {
      const data = JSON.parse(result);
      if (!data.enabled) {
        el.innerHTML = '<p class="ss-text-muted">Profiler not enabled.</p>';
        return;
      }
      const blocks = data.blocks || [];
      el.innerHTML = `
        <div class="ss-text-muted" style="margin-bottom: 8px;">
          Total fallbacks: <strong>${fmtCount(data.total)}</strong> · Unique PCs: <strong>${fmtCount(data.uniqueBlocks)}</strong>
        </div>
        <table style="width:100%; font-size: 10px; font-family: 'SF Mono', Menlo, monospace; border-collapse: collapse;">
          <tr style="color: var(--ss-text-muted);">
            <th style="text-align:left; padding: 2px 4px;">#</th>
            <th style="text-align:left;">PC</th>
            <th style="text-align:right;">Count</th>
            <th style="text-align:left;">Opcode</th>
            <th style="text-align:left;">Primary</th>
          </tr>
          ${blocks.map((b: any, i: number) => `
          <tr style="border-top: 1px solid var(--ss-border);">
            <td style="padding: 2px 4px; color: var(--ss-text-dim);">${i + 1}</td>
            <td style="padding: 2px 4px;"><a href="#" data-action="mem-jump" data-memaddr="${escapeAttr(String(b.pc ?? ""))}" style="color: var(--ss-accent);">${escapeHtml(b.pc)}</a></td>
            <td style="text-align:right; padding: 2px 4px;">${fmtCount(b.count)}</td>
            <td style="padding: 2px 4px;">${escapeHtml(b.opcode)}</td>
            <td style="padding: 2px 4px;">op${escapeHtml(b.primary)}${b.xo ? `/xo${escapeHtml(b.xo)}` : ""}</td>
          </tr>`).join("")}
        </table>
      `;

      // Wire up PC links
      el.querySelectorAll("[data-action='mem-jump']").forEach(link => {
        link.addEventListener("click", (e) => {
          e.preventDefault();
          const addr = (link as HTMLElement).dataset.memaddr;
          if (addr) {
            const addrInput = document.getElementById("insp-mem-addr") as HTMLInputElement;
            if (addrInput) addrInput.value = addr;
            activateInspectorTab("memory");
            readMemory();
          }
        });
      });
    } catch {
      el.innerHTML = `<pre class="inspector-log-pre">${escapeHtml(result)}</pre>`;
    }
  });

  // Memory viewer
  const readMemory = async () => {
    const addrInput = document.getElementById("insp-mem-addr") as HTMLInputElement;
    const lenSelect = document.getElementById("insp-mem-len") as HTMLSelectElement;
    const contentEl = document.getElementById("insp-mem-content");
    if (!addrInput || !lenSelect || !contentEl) return;

    const addr = parseInt(addrInput.value, 16) || 0;
    const len = parseInt(lenSelect.value) || 256;

    const result = await rpcCall(
      () => invokeIpc("rpc_read_memory", { id: vmId, addr, len }),
      "Memory read"
    );
    contentEl.textContent = result || "(Failed — this Mac is not running, or its connection is down)";
  };

  document.getElementById("insp-mem-read")?.addEventListener("click", readMemory);

  // Preset address buttons
  document.querySelectorAll("[data-memaddr]").forEach(btn => {
    btn.addEventListener("click", () => {
      const addr = (btn as HTMLElement).dataset.memaddr || "0x00000000";
      const addrInput = document.getElementById("insp-mem-addr") as HTMLInputElement;
      if (addrInput) {
        addrInput.value = addr;
        readMemory();
      }
    });
  });

  // Poll for updates + try RPC connection. Returning a cleanup hook lets unit tests tear
  // down the interval and event listener deterministically; closing the Inspector window also
  // tears down this WebView.
  let pollInFlight = false;
  const pollInterval = setInterval(async () => {
    if (disposed || pollInFlight) return;
    pollInFlight = true;
    try {
      // Try to establish/verify RPC connection
      try {
        await invoke("rpc_get_stats", { id: vmId });
        if (disposed) return;
        updateRpcStatus(true);
      } catch {
        if (disposed) return;
        updateRpcStatus(false);
      }

      try {
        // Fetch guest UI state via RPC
        try {
          const uiJson = await invoke("rpc_ui_snapshot", { id: vmId }) as string;
          if (disposed) return;
          if (uiJson) {
            const ui = JSON.parse(uiJson);
            // Record guest state snapshot
            if (inspectorRecording) {
              inspectorGuestSnapshots.push({ ts: Date.now(), state: ui });
            }
            const guestEl = document.getElementById("insp-guest-state");
            if (guestEl) {
              const windows = Array.isArray(ui.windows) ? ui.windows : [];
              const frontApp = formatFrontAppDisplay(extractSnapshotFrontApp(ui));
              guestEl.innerHTML = `
                <div class="inspector-gauge-grid">
                  <div class="inspector-gauge"><span class="inspector-gauge__label">OS</span><span class="inspector-gauge__value">${escapeHtml(ui.sysVersion || "—")}</span></div>
                  <div class="inspector-gauge"><span class="inspector-gauge__label">Ticks</span><span class="inspector-gauge__value">${escapeHtml(ui.ticks ?? "-")}</span></div>
                  <div class="inspector-gauge"><span class="inspector-gauge__label">Screen</span><span class="inspector-gauge__value">${ui.screen ? `${escapeHtml(ui.screen.width)}×${escapeHtml(ui.screen.height)}` : "—"}</span></div>
                  <div class="inspector-gauge"><span class="inspector-gauge__label">Windows</span><span class="inspector-gauge__value">${fmtCount(windows.length)}</span></div>
                  <div class="inspector-gauge"><span class="inspector-gauge__label">Modal</span><span class="inspector-gauge__value">${ui.modalActive ? "Yes" : "No"}</span></div>
                  <div class="inspector-gauge"><span class="inspector-gauge__label">Front</span><span class="inspector-gauge__value">${escapeHtml(frontApp)}</span></div>
                </div>
                ${windows.length > 0 ? `
                <div style="margin-top: 8px;">
                  <table style="width: 100%; font-size: 10px; font-family: 'SF Mono', Menlo, monospace; border-collapse: collapse;">
                    <tr style="color: var(--ss-text-muted);"><th style="text-align:left; padding: 2px 4px;">Title</th><th>Kind</th><th>Bounds</th><th>Visible</th></tr>
                    ${windows.slice(0, 10).map((w: any) => `
                    <tr style="border-top: 1px solid var(--ss-border);">
                      <td style="padding: 2px 4px;">${escapeHtml(w?.title || "(untitled)")}</td>
                      <td style="text-align:center;">${escapeHtml(w?.role || w?.kind || "?")}</td>
                      <td style="text-align:center; font-size: 9px;">${w?.bounds ? `${escapeHtml(w.bounds.x)},${escapeHtml(w.bounds.y)} ${escapeHtml(w.bounds.w)}×${escapeHtml(w.bounds.h)}` : "—"}</td>
                      <td style="text-align:center;">${w?.visible ? "✓" : "·"}</td>
                    </tr>`).join("")}
                  </table>
                </div>` : ""}
              `;
            }
          }
        } catch { /* UI snapshot not available */ }

        const data: VmInspectorState = await invokeIpc("get_vm_inspector", { id: vmId });
        if (disposed) return;

        // Overview panel
        const statsEl = document.getElementById("insp-stats");
        if (statsEl && data.stats.blocks) {
          statsEl.innerHTML = `
            <div class="inspector-gauge-grid">
              <div class="inspector-gauge"><span class="inspector-gauge__label">Blocks</span><span class="inspector-gauge__value">${escapeHtml(data.stats.blocks)}</span></div>
              <div class="inspector-gauge"><span class="inspector-gauge__label">Rate</span><span class="inspector-gauge__value">${escapeHtml(data.stats.rate)}</span></div>
              <div class="inspector-gauge"><span class="inspector-gauge__label">Compiled</span><span class="inspector-gauge__value">${escapeHtml(data.stats.compiled)}</span></div>
              <div class="inspector-gauge"><span class="inspector-gauge__label">CPU</span><span class="inspector-gauge__value">${escapeHtml(data.stats.cpu || "—")}</span></div>
              <div class="inspector-gauge"><span class="inspector-gauge__label">RSS</span><span class="inspector-gauge__value">${escapeHtml(data.stats.rss || "—")}</span></div>
              <div class="inspector-gauge"><span class="inspector-gauge__label">j2i</span><span class="inspector-gauge__value">${escapeHtml(data.stats.j2i || "0")}</span></div>
            </div>
            <div class="inspector-region-bar">Regions: NK=${escapeHtml(data.stats.jnk || "0")} DR=${escapeHtml(data.stats.jdr || "0")} RAM=${escapeHtml(data.stats.jram || "0")}</div>
            ${data.stats.warnings ? `<div class="inspector-warning">${escapeHtml(data.stats.warnings)}</div>` : ""}
            <p class="ss-text-muted" style="margin-top: 4px;">Updated: ${escapeHtml(data.stats.timestamp)}</p>
          `;
        }

        // Timeline panel
        const signalsEl = document.getElementById("insp-signals");
        if (signalsEl && data.signals.length > 0) {
          signalsEl.innerHTML = data.signals.slice(-30).reverse().map(s =>
            `<div class="inspector-signal"><span class="inspector-signal__tag">${escapeHtml(s.kind)}</span> <span class="ss-text-muted">${escapeHtml(s.payload.substring(0, 120))}</span></div>`
          ).join("");
        }

        // Log panel
        const logEl = document.getElementById("insp-log");
        if (logEl && data.log_tail.length > 0) {
          logEl.innerHTML = `<pre class="inspector-log-pre">${data.log_tail.slice(-100).map(escapeHtml).join("\n")}</pre>`;
          logEl.scrollTop = logEl.scrollHeight;
        }

        // Recording — capture events, stats snapshots, and guest state
        if (inspectorRecording) {
          // Capture new signal events
          if (data.signals.length > 0) {
            const latest = data.signals[data.signals.length - 1];
            if (!inspectorRecordedEvents.length || inspectorRecordedEvents[inspectorRecordedEvents.length - 1].payload !== latest.payload) {
              inspectorRecordedEvents.push({ ts: Date.now(), kind: latest.kind, payload: latest.payload });
            }
          }
          // Capture stats snapshot
          if (data.stats.blocks) {
            inspectorStatsSnapshots.push({ ts: Date.now(), stats: { ...data.stats } });
          }
        }
      } catch { /* the Mac may not be running */ }
    } finally {
      pollInFlight = false;
    }
  }, 2000);

  return () => {
    disposed = true;
    clearInterval(pollInterval);
    unlistenDebugEnv?.();
    unlistenDebugEnv = null;
  };
}
