/** Explicit window transitions for the Mac List / assistant / settings architecture. */
import { freshClick, type FreshOptions } from "./fresh-element.ts";

export async function focusMacList(): Promise<void> {
  await browser.tauri.switchWindow("main");
  await browser.waitUntil(async () => await $(".cc-master-detail, .empty-state[role=alert]").isExisting(), {
    timeout: 20_000, timeoutMsg: "The Mac List did not remain available",
  });
}

export async function openAssistant(options: FreshOptions = {}): Promise<void> {
  await freshClick('button[data-action="wizard"]', options);
  await browser.waitUntil(async () => {
    try { await browser.tauri.switchWindow("setup-assistant"); return await $(".wizard-section").isExisting(); }
    catch { return false; }
  }, { timeout: 20_000, timeoutMsg: "New Mac did not open the separate Setup Assistant" });
}

export async function waitForAssistantClosed(): Promise<void> {
  // The closed assistant cannot answer the service's preliminary IPC label query.
  // Our embedded driver accepts native labels directly; bind to main before that query.
  await browser.switchToWindow("main");
  await focusMacList();
  await browser.waitUntil(async () => !(await browser.execute(async () => {
    const api = (window as unknown as { __TAURI_INTERNALS__: { invoke: (command: string) => Promise<string[]> } }).__TAURI_INTERNALS__;
    return (await api.invoke("plugin:window|get_all_windows")).includes("setup-assistant");
  })), { timeout: 10_000, timeoutMsg: "Setup Assistant remained open after cancellation or creation" });
}

export async function focusMacSettings(id: string): Promise<void> {
  const label = `configuration-${id.replace(/[^a-zA-Z0-9_-]/g, "-")}`;
  await browser.waitUntil(async () => {
    try { await browser.tauri.switchWindow(label); return await $(".configuration-window").isExisting(); }
    catch { return false; }
  }, { timeout: 20_000, timeoutMsg: "The independent per-Mac Settings window did not render" });
}

export async function focusLibraryRunningPanel(id: string): Promise<void> {
  await focusMacList();
  await browser.waitUntil(async () => await $(`.sdl3-running-panel [data-id="${id}"]`).isExisting(), {
    timeout: 20_000, timeoutMsg: "The Library running Mac controls panel did not render",
  });
}

// selectByAttribute in the Tauri WebKit driver omits the change event that
// commits a native menu choice. Exercise the real control and its listener.
export async function selectAssistantTarget(target: string): Promise<void> {
  await browser.execute((value: string) => {
    const select = document.querySelector<HTMLSelectElement>("#vm-os-target");
    if (!select) throw new Error("Target Mac OS Version is absent");
    select.value = value;
    if (select.value !== value) throw new Error(`Missing Mac OS preset: ${value}`);
    select.dispatchEvent(new Event("change", { bubbles: true }));
  }, target);
}
