import { openAssistant, waitForAssistantClosed } from "../workspace.ts";
import { expect } from "@wdio/globals";
import fs from "node:fs";
import path from "node:path";
import { freshAttr, freshClick, freshText, waitForFreshEnabled } from "../fresh-element.ts";

/**
 * The two confirmations that guarded actions nobody could reach, driven through the real webview.
 *
 * WHY THIS CANNOT BE A UNIT TEST -- the same reason as dialogs.spec.ts, and it is worth repeating
 * because the bug class is invisible everywhere else. `window.confirm` returns `false`
 * immediately in this app: wry's `WKUIDelegate` implements no JavaScript panel method, and
 * WebKit's contract for an unimplemented one is that the panel is never drawn. jsdom stubs
 * `confirm` to return false too, so a jsdom suite is green against exactly the bug (#1015). Only
 * the real WKWebView tells "a dialog opened" from "a dialog silently did not".
 *
 * The two cases here are the ones where the always-"no" answer did not merely make an action
 * awkward, it made it UNREACHABLE:
 *
 *   - Deleting a Mac. The guard was the only path to `delete_vm`, so the menu item did nothing,
 *     for months, with nothing on screen to say why.
 *   - Cancelling the wizard once it had progress. The Cancel button and Escape both ran through
 *     the same guard, so the one flow a new user is most likely to want out of was the one that
 *     trapped them.
 *
 * Neither case needs a ROM, a disc or an emulator. Advancing to the OS choices already
 * counts as progress, even if the New World support check fails on this host.
 */

const PHASE = "confirms";
const VM_ID = "confirm-mac.sheepvm";

/** `document.activeElement`, described well enough to assert on and to read in a failure. */
function describeFocus(): Promise<string> {
  return browser.execute(() => {
    const el = document.activeElement as HTMLElement | null;
    if (!el) return "(nothing)";
    const modal = el.getAttribute?.("data-modal");
    return [el.tagName.toLowerCase(), el.id ? `#${el.id}` : "", modal ? `[data-modal=${modal}]` : ""]
      .filter(Boolean).join("");
  });
}

/**
 * Assert that clicking a control actually produced a dialog.
 *
 * This single assertion is the whole point of the phase: it is what distinguishes the fix from
 * the bug. On failure it reports why the dialog might be absent, because "element not found"
 * says nothing about whether the control was disabled, already covered, or simply inert.
 */
async function expectDialogOpened(dialogId: string, control: string): Promise<void> {
  const appeared = await browser.waitUntil(
    async () => await $(`#${dialogId}`).isExisting(),
    { timeout: 5_000, interval: 100 },
  ).then(() => true, () => false);
  if (appeared) return;

  const diagnosis = await browser.execute(() => ({
    overlays: Array.from(document.querySelectorAll(".modal-overlay")).map((el) => el.id || "(unnamed)"),
    toasts: Array.from(document.querySelectorAll("#toast-container .toast__message"))
      .map((el) => el.textContent?.trim() ?? ""),
  }));
  throw new Error(
    `Clicking ${control} produced no #${dialogId}.\n` +
    "This is the failure this phase exists to catch: a guarded action that silently does " +
    "nothing, which is exactly what a native confirm() does in this webview.\n" +
    `  other overlays open: ${diagnosis.overlays.join(", ") || "(none)"}\n` +
    `  toasts: ${diagnosis.toasts.join(" | ") || "(none)"}`,
  );
}

/**
 * Back in the Library, identified by New Mac rather than by a Mac in the list.
 *
 * The list is not a marker here: the delete case above removes the fixture Mac, so asserting on
 * `.vm-row` made this depend on which tests had already run. New Mac exists in the Library in
 * both its populated and empty states, and never in the wizard.
 */
async function expectBackInLibrary(after: string): Promise<void> {
  await waitForAssistantClosed();
  const back = await browser.waitUntil(
    async () => !(await $(".assistant-methods").isExisting())
      && await $('[data-action="wizard"]').isExisting(),
    { timeout: 10_000, interval: 100 },
  ).then(() => true, () => false);
  if (!back) throw new Error(`the Library did not come back after ${after}`);
}

async function expectDialogClosed(dialogId: string, how: string): Promise<void> {
  const gone = await browser.waitUntil(
    async () => !(await $(`#${dialogId}`).isExisting()),
    { timeout: 5_000, interval: 100 },
  ).then(() => true, () => false);
  if (!gone) throw new Error(`#${dialogId} was still open after ${how}`);
}

describe("SheepStation confirmations", () => {
  const phase = process.env.NS_SILICONSHEEP_UI_TEST_PHASE ?? "create";
  const run = phase === PHASE ? it : it.skip;

  afterEach(async function () {
    if (phase !== PHASE || this.currentTest?.state !== "failed") return;
    const artifacts = path.join(process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY!, "..", "artifacts");
    fs.mkdirSync(artifacts, { recursive: true });
    const name = this.currentTest.title.replace(/[^a-z0-9]+/gi, "-");
    // Capture the realized screen before WDIO closes this session: a missing selector can
    // mean a different Library state, not a slow render. Neither artifact substitutes for
    // the failing assertion, and capture errors must not hide that original failure.
    for (const capture of [
      async () => fs.writeFileSync(path.join(artifacts, `${name}.html`),
        await browser.execute(() => document.documentElement.outerHTML)),
      async () => browser.saveScreenshot(path.join(artifacts, `${name}.png`)),
    ]) {
      try { await capture(); } catch (err) { console.warn("Failure capture:", err); }
    }
  });

  before(async function () {
    if (phase !== PHASE) return;
    await browser.tauri.switchWindow("main");
    // An empty #app means the frontend threw before its first paint, and every assertion below
    // would fail for a reason with nothing to do with confirmations.
    await browser.waitUntil(async () => (await $("#app").getHTML()).length > 200, {
      timeout: 20_000,
      timeoutMsg: "The frontend never rendered",
    });
    await $(".vm-row").waitForExist({
      timeout: 10_000,
      timeoutMsg: "The fixture library produced no Mac -- check run-confirms.sh's vms.json",
    });
  });

  // Host-only synthetic binding: this case cancels before invoking reset and
  // makes no Store or guest claim. The actual owner/guest route has separate tests.
  run("Reset PRAM explains consequences and Cancel preserves the Mac", async () => {
    const library = process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY!;
    const before = fs.readFileSync(path.join(library, "vms.json"));
    await freshClick(`.vm-row[data-id="${VM_ID}"]`);
    await freshClick('[data-action="settings"]');
    await browser.waitUntil(async () => {
      for (const handle of await browser.getWindowHandles()) {
        await browser.switchToWindow(handle);
        if (await $('.console-settings__tab[data-section="pram"]').isExisting()) return true;
      }
      return false;
    }, { timeout: 20_000, interval: 200, timeoutMsg: "Settings did not offer the PRAM page" });
    await freshClick('.console-settings__tab[data-section="pram"]');
    await freshClick('[data-action="reset-native-nvram"]');
    await expectDialogOpened("native-nvram-reset-confirm", "Reset PRAM");
    const dialog = await $('#native-nvram-reset-confirm').getText();
    expect(dialog).toContain("archived, not deleted");
    expect(dialog).toContain("colour may not change");
    expect(await describeFocus()).toBe('button[data-modal=cancel]');
    await browser.keys(["Enter"]);
    await expectDialogClosed("native-nvram-reset-confirm", "Enter on Cancel");
    expect(fs.readFileSync(path.join(library, "vms.json"))).toEqual(before);
    expect(fs.existsSync(path.join(library, VM_ID, ".nvram-resets"))).toBe(false);
    const artifacts = path.join(library, "..", "artifacts");
    fs.mkdirSync(artifacts, { recursive: true });
    await browser.saveScreenshot(path.join(artifacts, "reset-pram-cancelled.png"));
    await browser.tauri.switchWindow("main");
  });

  // ------------------------------------------------------------------ Deleting a Mac

  run("Delete asks first, keeps the Mac on cancel, and then really deletes it", async () => {
    await freshClick(`.vm-row[data-id="${VM_ID}"]`);
    // Selecting the row re-renders the Library, so click the Actions button through a fresh query.
    await freshClick('[data-action="vm-actions"]', { timeout: 10_000, timeoutMsg: "No Actions button for the Mac" });

    const control = '.context-menu [data-action="delete"]';
    await freshClick(control, { timeout: 5_000, timeoutMsg: "The Actions menu has no Delete" });

    // THE assertion. Before the fix this click reached a `confirm()` that answered false, so
    // nothing opened and nothing happened -- deleting a Mac was unreachable from the interface.
    await expectDialogOpened("delete-mac-confirm", control);

    // Irreversible, so the dialog must not be primed to carry it out: focus belongs on the safe
    // choice. Enter therefore presses the focused Cancel button and DISMISSES, which is the safe
    // outcome -- so what this asserts is that the Mac survives, not that the dialog stays up.
    // (Asserting the latter is what this test did first, and it failed against correct
    // behaviour: a dialog that ignored Enter entirely would trap keyboard users instead.)
    expect(await describeFocus()).toBe('button[data-modal=cancel]');
    await browser.keys(["Enter"]);
    await expectDialogClosed("delete-mac-confirm", "pressing Enter on the focused Cancel button");
    expect(await $(`.vm-row[data-id="${VM_ID}"]`).isExisting()).toBe(true);

    // Backing out explicitly keeps the Mac too. A confirmation that deletes anyway is worse
    // than none at all.
    await freshClick('[data-action="vm-actions"]');
    await (await $(control)).waitForExist({ timeout: 5_000 });
    await freshClick(control);
    await expectDialogOpened("delete-mac-confirm", control);
    await freshClick('#delete-mac-confirm [data-modal="cancel"]');
    await expectDialogClosed("delete-mac-confirm", "pressing Cancel");
    expect(await $(`.vm-row[data-id="${VM_ID}"]`).isExisting()).toBe(true);

    // Now really do it, and require the Mac to leave the list.
    await freshClick('[data-action="vm-actions"]');
    await (await $(control)).waitForExist({ timeout: 5_000 });
    await freshClick(control);
    await expectDialogOpened("delete-mac-confirm", control);
    await freshClick('#delete-mac-confirm [data-modal="confirm"]');
    await expectDialogClosed("delete-mac-confirm", "confirming the delete");

    const gone = await browser.waitUntil(
      async () => !(await $(`.vm-row[data-id="${VM_ID}"]`).isExisting()),
      { timeout: 10_000, interval: 100 },
    ).then(() => true, () => false);
    if (!gone) throw new Error("The Mac was still in the library after confirming the delete");
  });

  // --------------------------------------------------------------- Cancelling the wizard

  run("The wizard leaves at once with nothing chosen, and asks once it has progress", async () => {
    // The preceding test deletes the last Mac. Require the empty Library's real entry point,
    // not the no-engine setup screen (the runner supplies a nonbooting engine, #2667).
    await waitForFreshEnabled('[data-action="wizard"]', {
      timeout: 10_000,
      timeoutMsg: "The empty Library has no enabled New Mac button; check the runner's engine fixture",
    });
    await openAssistant();
    expect(await freshText("#wizard-step-title")).toBe("How would you like to create your Mac?");
    expect(await freshText(".wizard-page-count")).toBe("1 / 5");
    expect(await freshAttr('[data-action="target-disk-mode"][data-mode="create"]', "aria-checked")).toBe("true");
    // The preselected setup method and any automatic support check are not user progress.
    await browser.keys(["Escape"]);
    await expectBackInLibrary("pressing Escape in an untouched wizard");

    // Stop on the OS page. Requiring a ROM or media choice here would miss a regression
    // where Cancel silently discarded the setup method on this new intermediate page.
    await openAssistant();
    await freshClick('[data-action="target-disk-mode"][data-mode="existing"]');
    await waitForFreshEnabled('[data-action="wizard-next"]');
    await freshClick('[data-action="wizard-next"]', { what: "continue to OS choices" });
    expect(await freshText("#wizard-step-title")).toBe("How would you like to use your disk?");
    expect(await freshText(".wizard-page-count")).toBe("2 / 5");
    const legacy = '[data-action="experience-tier"][data-tier="legacy"]';
    await freshClick(legacy);
    expect(await freshAttr(legacy, "aria-checked")).toBe("true");
    expect(await freshText(".wizard-page-count")).toBe("2 / 6");

    const control = '[data-action="wizard-cancel"]';
    await freshClick(control);
    // Before the fix this guard answered "no" forever, so a wizard with any progress could not
    // be cancelled at all -- not by this button and not by Escape.
    await expectDialogOpened("cancel-wizard-confirm", control);

    // Return must choose Keep Setting Up and preserve the OS choice.
    expect(await describeFocus()).toBe("button[data-modal=cancel]");
    await browser.keys(["Enter"]);
    await expectDialogClosed("cancel-wizard-confirm", "pressing Return on Keep Setting Up");
    expect(await freshText("#wizard-step-title")).toBe("How would you like to use your disk?");
    expect(await freshText(".wizard-page-count")).toBe("2 / 6");
    expect(await freshAttr(legacy, "aria-checked")).toBe("true");

    // Escape reaches the same confirmation, which is the half that had no workaround.
    await browser.keys(["Escape"]);
    await expectDialogOpened("cancel-wizard-confirm", "Escape");
    await freshClick('#cancel-wizard-confirm [data-modal="confirm"]');
    await expectBackInLibrary("confirming the discard");
  });
});
