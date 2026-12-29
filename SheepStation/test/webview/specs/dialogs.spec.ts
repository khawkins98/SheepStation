import { expect } from "@wdio/globals";
import fs from "node:fs";
import path from "node:path";
import { createHash } from "node:crypto";

/**
 * The writable-volume dialogs, driven through the real packaged WKWebView.
 *
 * WHY THIS PHASE EXISTS, AND WHY IT CANNOT BE A UNIT TEST. Three dialogs on this branch could
 * never open: `window.prompt` returns `null` and `window.confirm` returns `false` immediately in
 * this app, because wry's `WKUIDelegate` implements no JS-panel method and WebKit's contract for
 * an unimplemented one is that the panel is never drawn. That is a property of the HOST. jsdom
 * stubs those same functions the same way, so a jsdom suite would have been green against all
 * three broken dialogs -- it shares the very absence that caused them. The real webview is the
 * only environment that can discriminate this bug class, which is why these assertions live here
 * and not in `pnpm test:unit`.
 *
 * The load-bearing assertion is the cheapest one: CLICKING THE CONTROL PRODUCES A DIALOG. That
 * single check would have caught every one of the three bugs found by hand. Everything after it
 * covers the wiring that a refactor breaks silently -- Escape, Enter, focus, validation -- and
 * one assertion that guards permanent data loss: the destructive choice in "Remove This Disk"
 * must not be reachable by Enter or by default.
 *
 * No emulator is started. Every backend call made here is host-side file work.
 */

const PHASE = "dialogs";
const VM_ID = "dialogs-mac.sheepvm";
// Mac Settings lives in its own per-Mac window (`configuration-<id>`).
const SETTINGS_WINDOW = "configuration-dialogs-mac-sheepvm";

/** Where the backend puts a Work Disk, so the filesystem can be asked what really happened. */
function workDiskPath(): string {
  return path.join(path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY!), VM_ID, "volumes", "work.dsk");
}

function fileSha256(file: string): Promise<string> {
  return new Promise((resolve, reject) => {
    const hash = createHash("sha256");
    fs.createReadStream(file).on("error", reject).on("data", (chunk) => hash.update(chunk))
      .on("end", () => resolve(hash.digest("hex")));
  });
}

/** `document.activeElement`, described well enough to assert on and to read in a failure. */
function describeFocus(): Promise<string> {
  return browser.execute(() => {
    const el = document.activeElement as HTMLElement | null;
    if (!el) return "(nothing)";
    const modal = el.getAttribute?.("data-modal");
    return [el.tagName.toLowerCase(), el.id ? `#${el.id}` : "", modal ? `[data-modal=${modal}]` : "",
      el.getAttribute?.("data-action") ? `[data-action=${el.getAttribute("data-action")}]` : ""]
      .filter(Boolean).join("");
  });
}

/**
 * Wait, briefly, for focus to arrive somewhere and assert it got there.
 *
 * Bounded rather than instant because the initial focus is deliberately deferred by one turn:
 * WebKit applies the clicked button's own focus after the click handler returns, so a dialog that
 * focuses itself synchronously has that focus silently undone. This waits for the contract
 * ("focus lands inside the dialog") without asserting the mechanism, and reports what focus
 * actually was on failure rather than just timing out.
 */
async function expectFocusToBecome(expected: string, what: string): Promise<void> {
  const arrived = await browser.waitUntil(
    async () => (await describeFocus()) === expected,
    { timeout: 3_000, interval: 50 },
  ).then(() => true, () => false);
  if (!arrived) {
    throw new Error(
      `focus never reached ${expected} ${what}; it was on ${await describeFocus()}.\n` +
      "A dialog that leaves focus outside itself drops keyboard users into the window it claims " +
      "to be blocking.",
    );
  }
}

/** The text of every toast currently up. Cancels are supposed to say so. */
function toastMessages(): Promise<string[]> {
  return browser.execute(() =>
    Array.from(document.querySelectorAll("#toast-container .toast__message"))
      .map((el) => el.textContent?.trim() ?? ""));
}

/** Clear toasts between steps so an assertion cannot pass on a message left by an earlier one. */
async function clearToasts(): Promise<void> {
  await browser.execute(() => {
    const container = document.getElementById("toast-container");
    if (container) container.innerHTML = "";
  });
}

/**
 * Assert that a click just produced a dialog, and fail LOUDLY if it did not.
 *
 * A bare `waitForExist` on absence reports only "element never existed after 5000ms", which is
 * the same message a slow render gives and tells a reader nothing about which failure they have.
 * The whole bug class this gate guards is "the control did nothing", so on absence this collects
 * what the page can still say -- whether the button was there and enabled, whether any other
 * overlay opened, what the app said in a toast -- and puts it in the assertion message.
 */
async function expectDialogOpened(dialogId: string, control: string): Promise<void> {
  const appeared = await browser.waitUntil(
    async () => await $(`#${dialogId}`).isExisting(),
    { timeout: 5_000, interval: 100 },
  ).then(() => true, () => false);

  if (!appeared) {
    const diagnosis = await browser.execute((selector: string) => {
      const button = document.querySelector(selector) as HTMLButtonElement | null;
      return {
        controlPresent: Boolean(button),
        controlDisabled: button?.disabled ?? null,
        otherOverlays: Array.from(document.querySelectorAll(".modal-overlay")).map((el) => el.id || "(unnamed)"),
        busyOverlay: Boolean(document.getElementById("storage-busy")),
        toasts: Array.from(document.querySelectorAll("#toast-container .toast__message"))
          .map((el) => el.textContent?.trim() ?? ""),
      };
    }, control);
    throw new Error(
      `Clicking ${control} produced no #${dialogId}.\n` +
      "This is the failure this phase exists to catch: a control that silently does nothing, " +
      "which is what a native window.prompt/confirm does in this webview.\n" +
      `  control present: ${diagnosis.controlPresent}\n` +
      `  control disabled: ${diagnosis.controlDisabled}\n` +
      `  other overlays open: ${diagnosis.otherOverlays.join(", ") || "(none)"}\n` +
      `  busy overlay up: ${diagnosis.busyOverlay}\n` +
      `  toasts: ${diagnosis.toasts.join(" | ") || "(none)"}`,
    );
  }
}

/** A dialog must actually go away; a "closed" dialog still in the DOM is its own bug. */
async function expectDialogClosed(dialogId: string, how: string): Promise<void> {
  const gone = await browser.waitUntil(
    async () => !(await $(`#${dialogId}`).isExisting()),
    { timeout: 5_000, interval: 100 },
  ).then(() => true, () => false);
  if (!gone) throw new Error(`#${dialogId} was still open after ${how}`);
}

/** No storage overlay may be left up. A stranded one swallows every later click in the window. */
async function expectNoBusyOverlay(after: string): Promise<void> {
  const busy = await $("#storage-busy").isExisting();
  if (busy) throw new Error(`the storage busy overlay was left up after ${after}`);
}

async function expectWholeMacDeleteDisabled(reason: string): Promise<void> {
  await browser.tauri.switchWindow("main");
  const synchronized = await browser.waitUntil(async () => {
    await (await $('[data-action="vm-actions"]')).click();
    const candidate = await $('.context-menu [data-action="delete"]');
    const disabled = await candidate.isExisting() && !(await candidate.isEnabled());
    await browser.keys("Escape");
    return disabled;
  }, { timeout: 5_000, interval: 100 }).then(() => true, () => false);
  if (!synchronized) throw new Error(`The library window did not mirror ${reason} ownership`);
  await (await $('[data-action="vm-actions"]')).click();
  const deletion = await $('.context-menu [data-action="delete"]');
  await deletion.waitForExist({ timeout: 5_000, timeoutMsg: `No whole-Mac Delete action during ${reason}` });
  expect(await deletion.isEnabled()).toBe(false);
  expect(await deletion.getAttribute("title")).toContain("Put back every handed-over volume");
  await browser.keys("Escape");
  await browser.tauri.switchWindow(SETTINGS_WINDOW);
}

describe("SheepStation writable-volume dialogs", () => {
  const phase = process.env.NS_SILICONSHEEP_UI_TEST_PHASE ?? "create";
  const run = phase === PHASE ? it : it.skip;

  before(async function () {
    if (phase !== PHASE) return;
    await browser.tauri.switchWindow("main");

    // `#app` is populated by render(); an empty body means the frontend threw before its first
    // paint, and every assertion below would fail for a reason that has nothing to do with them.
    await browser.waitUntil(async () => (await $("#app").getHTML()).length > 200, {
      timeout: 20_000,
      timeoutMsg: "The frontend never rendered",
    });
    await $(".vm-row").waitForExist({
      timeout: 10_000,
      timeoutMsg: "The fixture library produced no Mac -- check run-dialogs.sh's vms.json",
    });

    await (await $('button[data-action="settings"]')).click();
    await browser.waitUntil(async () => (await browser.getWindowHandles()).length >= 2, {
      timeout: 20_000,
      timeoutMsg: "Mac Settings did not open this Mac's window",
    });
    await browser.tauri.switchWindow(SETTINGS_WINDOW);
    // Tauri publishes the native window handle before WebKit commits its index.html URL.
    // Acting on the transient about:blank document drops the click into no application at all.
    await browser.waitUntil(async () => (await browser.getUrl()) !== "about:blank", {
      timeout: 20_000,
      timeoutMsg: "The Mac Settings window stayed on its transient blank document",
    });
    await browser.waitUntil(async () => (await $("#app").getHTML()).length > 200, {
      timeout: 20_000,
      timeoutMsg: "The Mac Settings window URL loaded but its frontend never rendered",
    });
    await $(".configuration-window").waitForExist({ timeout: 20_000 });

    await (await $('.console-settings__nav [data-action="switch-section"][data-section="work-disk"]')).click();
    await browser.waitUntil(
      async () => (await $(".configuration-content").getHTML()).length > 200,
      { timeout: 10_000, timeoutMsg: "The Drive 2 · Work Disk section never rendered" },
    );
  });

  // ---------------------------------------------------------------- Create Work Disk

  run("Create Work Disk opens a dialog, validates in place, and creates the disk", async () => {
    const control = '[data-action="create-work-disk"]';
    const button = await $(control);
    await button.waitForExist({ timeout: 10_000, timeoutMsg: "No Create Work Disk button" });

    // A disabled button would make the dialog unreachable for a reason unrelated to the dialog,
    // so say which failure it is rather than letting the click below look like the bug.
    expect(await button.isEnabled()).toBe(true);

    await button.click();
    await expectDialogOpened("work-disk-modal", control);

    // Focus lands in the name field, so the dialog can be answered without reaching for a mouse.
    await expectFocusToBecome("input#work-disk-name", "on opening the Work Disk dialog");

    // The limits on screen must be the ones the backend enforces (vm.rs: 32/8000, 27 chars).
    // A dialog that offers a size create_work_disk then refuses is the prompt flow's bug again.
    const bodyText = await $("#work-disk-modal .modal-panel__body").getText();
    expect(bodyText).toContain("27 characters");
    expect(bodyText).toContain("32 MB");
    // Written the way the dialog writes it: work-disk-form.ts groups thousands, so a bare
    // "8000" here was stale from the moment that landed and failed the whole phase with it.
    expect(bodyText).toContain("8,000 MB");

    // ---- validation keeps the dialog up and keeps what was typed --------------------
    await $("#work-disk-name").setValue("Scratch Disk");
    await $("#work-disk-size").setValue("5"); // below the backend's 32 MB floor
    await $('#work-disk-modal [data-modal="create"]').click();

    expect(await $("#work-disk-modal").isExisting()).toBe(true);
    const error = await $("#work-disk-modal .modal-panel__error");
    expect(await error.isDisplayed()).toBe(true);
    expect(await error.getText()).toContain("32 MB");
    // The name survives a rejected size. Making someone retype an answer the dialog already had
    // is what the two-prompt flow did, and is the reason this is one dialog.
    expect(await $("#work-disk-name").getValue()).toBe("Scratch Disk");
    // The rejected field is where the caret goes, so the fix needs no aiming.
    await expectFocusToBecome("input#work-disk-size", "after a rejected size");

    // ---- Escape cancels, and says so -----------------------------------------------
    await clearToasts();
    await browser.keys("Escape");
    await expectDialogClosed("work-disk-modal", "Escape");
    await expectNoBusyOverlay("cancelling with Escape");
    // A cancel that produced no message would be indistinguishable from the silent no-op this
    // whole branch of work exists to remove (design spec 4.4).
    expect((await toastMessages()).join(" | ")).toContain("No Work Disk was created");
    expect(fs.existsSync(workDiskPath())).toBe(false);

    // ---- a real create ---------------------------------------------------------------
    await clearToasts();
    await (await $(control)).click();
    await expectDialogOpened("work-disk-modal", control);
    await $("#work-disk-name").setValue("Scratch Disk");
    await $("#work-disk-size").setValue("32"); // the floor: a real HFS format, kept small
    await $('#work-disk-modal [data-modal="create"]').click();

    await expectDialogClosed("work-disk-modal", "confirming the create");
    await browser.waitUntil(async () => fs.existsSync(workDiskPath()), {
      timeout: 30_000,
      timeoutMsg: "Confirming the dialog never produced a work.dsk on disk",
    });
    await browser.waitUntil(async () => (await $$(".writable-volume")).length > 0, {
      timeout: 20_000,
      timeoutMsg: "The created Work Disk never appeared as a row in Drive 2 · Work Disk",
    });
    await browser.waitUntil(async () => !(await $("#storage-busy").isExisting()), {
      timeout: 30_000,
      timeoutMsg: "The busy overlay never cleared after the create",
    });
    expect(await $(".writable-volume").getText()).toContain("Scratch Disk");
  });

  // ---------------------------------------------------------------- Open on This Computer

  run("Open on This Computer opens a dialog, and neither Enter on Cancel nor Escape hands the disk over", async () => {
    const control = '[data-action="hand-over-volume"]';
    const button = await $(control);
    await button.waitForExist({
      timeout: 10_000,
      timeoutMsg: "No hand-over control -- the Work Disk row from the previous test is missing",
    });
    expect(await button.isEnabled()).toBe(true);

    await button.click();
    await expectDialogOpened("hand-over-modal", control);

    // The confirm()'s wording was kept, because it was good copy. If someone rewrites it, this
    // says so rather than letting the meaning drift silently.
    const bodyText = await $("#hand-over-modal .modal-panel__body").getText();
    expect(bodyText).toContain("like carrying a disk between two machines");
    expect(bodyText).toContain("Scratch Disk");

    // The confirming action takes focus; it is the reason the dialog is up.
    await expectFocusToBecome("button[data-modal=hand-over]", "on opening the hand-over dialog");

    // ---- Enter on Cancel cancels, and does NOT confirm --------------------------------
    // The shell lets a focused button handle Enter natively rather than intercepting it. Get
    // that wrong and Enter on "Cancel" performs the action the user was declining.
    await clearToasts();
    await browser.execute(() => {
      (document.querySelector('#hand-over-modal [data-modal="cancel"]') as HTMLElement).focus();
    });
    await browser.keys("Enter");
    await expectDialogClosed("hand-over-modal", "Enter on Cancel");
    await expectNoBusyOverlay("cancelling with Enter on Cancel");
    expect((await toastMessages()).join(" | ")).toContain("still on the Mac");
    // The disk is still on the Mac: the row still offers to hand it over, rather than to put it
    // back. This is the assertion that a cancel really did decline the action.
    expect(await $(control).isExisting()).toBe(true);

    // ---- Escape does the same, and returns focus to the opener ------------------------
    await clearToasts();
    await (await $(control)).click();
    await expectDialogOpened("hand-over-modal", control);
    await browser.keys("Escape");
    await expectDialogClosed("hand-over-modal", "Escape");
    await expectNoBusyOverlay("cancelling with Escape");
    expect((await toastMessages()).join(" | ")).toContain("still on the Mac");
    expect(await $(control).isExisting()).toBe(true);
    // Focus goes back where it came from, rather than being dropped on <body>.
    await expectFocusToBecome("button[data-action=hand-over-volume]", "after closing with Escape");
  });

  run("A valid long HFS+ name completes put-back and reads back unchanged", async () => {
    const handOver = '[data-action="hand-over-volume"]';
    const putBack = '[data-action="put-volume-back"]';
    const library = path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY!);
    const handoverRoot = path.join(library, VM_ID, "handover");
    const openOnHost = async () => {
      await $(handOver).waitForExist({ timeout: 10_000 });
      await $(handOver).click();
      await expectDialogOpened("hand-over-modal", handOver);
      await $('#hand-over-modal [data-modal="hand-over"]').click();
      await expectDialogClosed("hand-over-modal", "confirming the hand-over");
      await $(putBack).waitForExist({ timeout: 60_000 });
      await expectNoBusyOverlay("hand-over for long-name roundtrip");
      const folders = fs.readdirSync(handoverRoot).filter(name => !name.startsWith("."));
      expect(folders).toHaveLength(1);
      return path.join(handoverRoot, folders[0]);
    };
    const returnToMac = async () => {
      await $(putBack).click();
      await $(handOver).waitForExist({ timeout: 120_000 });
      await expectNoBusyOverlay("long-name put-back");
      expect(await $("#shorten-names-modal").isExisting()).toBe(false);
      expect(await $("#error-modal").isExisting()).toBe(false);
    };
    const folder = await openOnHost();
    const longName = "screen_shot_ 2026-06-10 at 14.08.06.jpg";
    const payload = Buffer.from([0x00, 0x39, 0x92, 0xff, 0x17, 0x4a]);
    fs.writeFileSync(path.join(folder, longName), payload);
    await returnToMac();
    expect(fs.existsSync(folder)).toBe(false);
    const readBack = await openOnHost();
    expect(fs.readFileSync(path.join(readBack, longName))).toEqual(payload);
    await returnToMac();
    expect(fs.existsSync(readBack)).toBe(false);
  });

  // ------------------------------------------------- Shorten These Names? (put-back)

  run("A name the Mac will not take is offered a shorter one instead of a dead end", async () => {
    // HFS+ retains valid long names. A reserved colon still requires an explicit
    // rename offer, with the same cancel, race refusal and recovery contracts.
    const handOver = '[data-action="hand-over-volume"]';
    await $(handOver).waitForExist({ timeout: 10_000, timeoutMsg: "No hand-over control" });
    await (await $(handOver)).click();
    await expectDialogOpened("hand-over-modal", handOver);
    await $('#hand-over-modal [data-modal="hand-over"]').click();
    await expectDialogClosed("hand-over-modal", "confirming the hand-over");

    const putBack = '[data-action="put-volume-back"]';
    await $(putBack).waitForExist({
      timeout: 60_000,
      timeoutMsg: "The disk never came off the Mac -- the row still does not offer to put it back",
    });
    await browser.waitUntil(async () => !(await $("#storage-busy").isExisting()), {
      timeout: 60_000,
      timeoutMsg: "The busy overlay never cleared after the hand-over",
    });
    await expectWholeMacDeleteDisabled("active handover");

    // The user's own file, in the folder the hand-over opened. Written from Node because that
    // is what the user does in the Finder: this is a HOST file the Mac has never seen.
    const handoverRoot = path.join(path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY!), VM_ID, "handover");
    const folders = fs.readdirSync(handoverRoot).filter((name) => !name.startsWith("."));
    expect(folders).toHaveLength(1);
    const folder = path.join(handoverRoot, folders[0]);
    const tooLong = "screen_shot: 2026-06-10 at 14.08.06.jpg";
    fs.writeFileSync(path.join(folder, tooLong), "not really a screenshot");

    await clearToasts();
    await (await $(putBack)).click();
    await expectDialogOpened("shorten-names-modal", putBack);

    // What it OFFERS has to be legible: the name that fails, and the name it would get.
    const offer = await $("#shorten-names-modal .modal-panel__body").getText();
    expect(offer).toContain(tooLong);
    expect(offer).toContain("characters Mac OS reserves");
    const proposed = await browser.execute(() =>
      (document.querySelector("#shorten-names-modal .name-change-list li")?.textContent ?? "")
        .split("→")[1]?.trim() ?? "");
    expect(proposed).toBeTruthy();
    expect(proposed).toBe(tooLong.replace(":", "-"));
    expect(proposed.endsWith(".jpg")).toBe(true);

    // The way OUT of the offer is the assertion that matters: one click, and nothing changes.
    await expectFocusToBecome("button[data-modal=shorten]", "on opening the rename offer");
    await browser.keys("Escape");
    await expectDialogClosed("shorten-names-modal", "Escape");
    await expectNoBusyOverlay("cancelling the rename offer");
    expect((await toastMessages()).join(" | ")).toContain("still open on this computer");
    // Cancelling renames NOTHING. The file keeps the name the user gave it, and the disk is
    // still here -- which is exactly where they were before they clicked.
    expect(fs.existsSync(path.join(folder, tooLong))).toBe(true);
    expect(await $(putBack).isExisting()).toBe(true);

    // ---- and now the way through ----------------------------------------------------
    await clearToasts();
    await (await $(putBack)).click();
    await expectDialogOpened("shorten-names-modal", putBack);
    const beforeRefusal = await fileSha256(workDiskPath());
    const racedName = "資料🚀.txt";
    // Manufacture the real preview/write race after the preview is already on screen. The
    // locked command preflight, not the earlier preview, must catch this Finder-equivalent host
    // change before accepting its first image mutation.
    fs.writeFileSync(path.join(folder, racedName), "raced host change");
    await $('#shorten-names-modal [data-modal="shorten"]').click();
    await expectDialogClosed("shorten-names-modal", "accepting the shorter names");

    const retry = '[data-action="retry-retained-put-back"]';
    await $(retry).waitForExist({
      timeout: 120_000,
      timeoutMsg: "The refused changes were not retained for retry",
    });
    await browser.waitUntil(async () => !(await $("#storage-busy").isExisting()), {
      timeout: 60_000,
      timeoutMsg: "The busy overlay never cleared after the put-back",
    });
    const refusal = await $("#error-modal .modal-panel__body").getText();
    expect(refusal).toContain(racedName);
    expect(refusal).toContain("資");
    expect(refusal).toContain("🚀");
    expect(refusal).toContain("Shortening cannot fix");
    expect(await fileSha256(workDiskPath())).toBe(beforeRefusal);
    expect(fs.existsSync(path.join(folder, racedName))).toBe(true);
    await browser.keys("Escape");
    await expectWholeMacDeleteDisabled("retained refusal recovery");

    // Retained recovery is a backend state, reflected as a deliberately narrow UI: direct Add
    // Files and Remove cannot bypass it, while explicit discard accurately warns about loss.
    expect(await $('[data-action="drop-files-on-volume"]').isEnabled()).toBe(false);
    expect(await $('[data-action="forget-writable-volume"]').isEnabled()).toBe(false);
    const discard = '[data-action="discard-retained-handover"]';
    expect(await $(discard).isExisting()).toBe(true);
    await (await $(discard)).click();
    await expectDialogOpened("discard-retained-handover-confirm", discard);
    expect(await $("#discard-retained-handover-confirm .modal-panel__body").getText()).toContain(
      "cannot be recovered",
    );
    await $('#discard-retained-handover-confirm [data-modal="cancel"]').click();

    // The late unsupported file refused the whole rename pass before any host
    // rename. Repair both names manually, as recovery asks: the original colon
    // file must still exist unchanged, rather than having been partly renamed.
    expect(fs.readFileSync(path.join(folder, tooLong), "utf8")).toBe("not really a screenshot");
    expect(fs.existsSync(path.join(folder, proposed))).toBe(false);
    const accented = "Café Résumé.txt";
    fs.renameSync(path.join(folder, racedName), path.join(folder, accented));
    fs.renameSync(path.join(folder, tooLong), path.join(folder, proposed));

    // A guest-equivalent raw image change after re-presentation invalidates the exported
    // baseline. Retry must detect it inside the new coherence window and make zero mutations.
    const image = workDiskPath();
    const fd = fs.openSync(image, "r+");
    const originalByte = Buffer.alloc(1);
    fs.readSync(fd, originalByte, 0, 1, 2048);
    const changedByte = Buffer.from([originalByte[0] ^ 0xff]);
    fs.writeSync(fd, changedByte, 0, 1, 2048);
    fs.fsyncSync(fd);
    fs.closeSync(fd);
    const driftedHash = await fileSha256(image);
    await (await $(retry)).click();
    await browser.waitUntil(async () => await $(retry).isExisting(), {
      timeout: 60_000,
      timeoutMsg: "A stale-baseline retry incorrectly cleared the retained recovery",
    });
    const driftRefusal = await $("#error-modal .modal-panel__body").getText();
    expect(driftRefusal).toContain("disk changed");
    expect(driftRefusal).toContain("before any disk mutation");
    expect(await fileSha256(image)).toBe(driftedHash);
    expect(fs.existsSync(path.join(folder, accented))).toBe(true);
    await browser.keys("Escape");

    const restoreFd = fs.openSync(image, "r+");
    fs.writeSync(restoreFd, originalByte, 0, 1, 2048);
    fs.fsyncSync(restoreFd);
    fs.closeSync(restoreFd);
    expect(await fileSha256(image)).toBe(beforeRefusal);

    // The disk is guest-owned now, while the repaired folder is a separate saved artifact.
    // With the exact baseline restored, retry may enter its mutation phase and clean up.
    await (await $(retry)).click();
    await browser.waitUntil(async () => !(await $(retry).isExisting()), {
      timeout: 120_000,
      timeoutMsg: "Saved changes did not complete after the unsupported name was repaired",
    });
    expect(fs.existsSync(folder)).toBe(false);
    expect((await toastMessages()).join(" | ")).toContain("saved changes are on the disk");
  });

  // ------------------------------------------------------------------- Error dialog

  run("An error opens a readable dialog rather than a red-on-pink toast", async () => {
    // Errors used to be a small toast: the whole message in the danger colour on a pink tint,
    // at 13px, with a faint glyph to dismiss. Now they are a dialog (shared/error-modal.ts).
    //
    // Reaching a real backend refusal deliberately: the app DISABLES "Create Work Disk..."
    // once a Mac has one, so the fixture re-enables the control to get past the guard in the
    // markup. Everything after the click is the real path -- invoke, catch, showToast(error).
    await clearToasts();
    await browser.execute(() => {
      document.querySelector<HTMLButtonElement>('[data-action="create-work-disk"]')?.removeAttribute("disabled");
    });
    await $('[data-action="create-work-disk"]').click();
    await expectDialogOpened("work-disk-modal", '[data-action="create-work-disk"]');
    await $("#work-disk-name").setValue("Second Disk");
    await $("#work-disk-size").setValue("32");
    await $('#work-disk-modal [data-modal="create"]').click();

    const error = await $("#error-modal");
    await error.waitForExist({
      timeout: 30_000,
      timeoutMsg: "A backend refusal produced no error dialog -- errors must never be silent",
    });
    // The whole message, readable, not truncated into a corner strip.
    await expect(error).toHaveText(expect.stringContaining("already has a Work Disk"));
    // #2573: the message is the dialog's description, so it is read with the title rather than
    // only the OK button. Resolve the reference in the page: a dangling id would pass a
    // string comparison on the attribute alone.
    const described = await browser.execute(() => {
      const dialog = document.getElementById("error-modal");
      const ids = (dialog?.getAttribute("aria-describedby") ?? "").split(/\s+/).filter(Boolean);
      return {
        role: dialog?.getAttribute("role") ?? "",
        text: ids.map((id) => document.getElementById(id)?.textContent ?? "<missing>").join(" "),
      };
    });
    expect(described.role).toBe("alertdialog");
    expect(described.text).toContain("already has a Work Disk");
    expect(described.text).not.toContain("<missing>");
    // A real button, not a glyph: it is what focus lands on and what Enter activates.
    expect(await $('#error-modal [data-modal="cancel"]').getText()).toBe("OK");
    await expectFocusToBecome("button[data-modal=cancel]", "on opening the error dialog");
    await browser.keys("Enter");
    await expectDialogClosed("error-modal", "Enter on OK");
    await expectNoBusyOverlay("dismissing an error");
  });

  // ---------------------------------------------------------------- Remove This Disk

  run("Remove This Disk cannot delete by default, by Enter, or by cancelling", async () => {
    const control = '[data-action="forget-writable-volume"]';
    const button = await $(control);
    await button.waitForExist({ timeout: 10_000, timeoutMsg: "No Remove control on the Work Disk row" });
    expect(await button.isEnabled()).toBe(true);

    await button.click();
    await expectDialogOpened("forget-volume-modal", control);

    // Three buttons, because there are three outcomes. The confirm() this replaced could express
    // only two, and spent its cancel on "do not delete" -- so there was no way to mean "do not do
    // this" and the disk was disconnected whatever you clicked.
    const choices = await browser.execute(() =>
      Array.from(document.querySelectorAll("#forget-volume-modal [data-modal]"))
        .map((el) => `${el.getAttribute("data-modal")}:${el.textContent?.trim()}`));
    expect(choices).toEqual([
      "close:✕",
      "cancel:Cancel",
      "keep:Keep the Disk File",
      "delete:Delete Permanently",
    ]);

    // THE HIGHEST-VALUE ASSERTION IN THIS FILE. The destructive choice must never be what the
    // dialog does by default. If this regresses, pressing Enter out of habit destroys a disk.
    await expectFocusToBecome("button[data-modal=keep]", "on opening the Remove dialog");
    expect(await describeFocus()).not.toContain("delete");

    // ---- Escape leaves everything exactly as it was ----------------------------------
    await clearToasts();
    await browser.keys("Escape");
    await expectDialogClosed("forget-volume-modal", "Escape");
    await expectNoBusyOverlay("cancelling with Escape");
    expect((await toastMessages()).join(" | ")).toContain("left as it is");
    // Cancel means the disk is still connected AND still on disk. The old code could not express
    // this outcome at all.
    expect(await $(control).isExisting()).toBe(true);
    expect(fs.existsSync(workDiskPath())).toBe(true);

    // ---- Enter takes the safe choice, and does not delete -----------------------------
    await clearToasts();
    await (await $(control)).click();
    await expectDialogOpened("forget-volume-modal", control);
    await browser.keys("Enter");
    await expectDialogClosed("forget-volume-modal", "Enter");

    // Disconnected from the Mac...
    await browser.waitUntil(async () => (await $$(".writable-volume")).length === 0, {
      timeout: 20_000,
      timeoutMsg: "The disk was never disconnected after choosing to keep its file",
    });
    // ...but the file is still on this computer. Asserted against the filesystem rather than the
    // UI, because this is the claim that matters: Enter did not destroy anything.
    expect(fs.existsSync(workDiskPath())).toBe(true);
    await expectNoBusyOverlay("keeping the disk file");
  });
});
