import { expect } from "@wdio/globals";
import fs from "node:fs";
import path from "node:path";
import {
  freshClick,
  freshEnabled,
  freshSelected,
  freshText,
  waitForFreshDisplayed,
  waitForFreshEnabled,
} from "../fresh-element.ts";

const PHASE = "upgrade-disc";
const VM_ID = "upgrade-mac.sheepvm";

describe("SheepStation OS 9.3 Beta 1 Upgrade Disc Wizard", () => {
  const phase = process.env.NS_SILICONSHEEP_UI_TEST_PHASE ?? "create";
  const run = phase === PHASE ? it : it.skip;

  afterEach(async function () {
    if (phase !== PHASE || this.currentTest?.state !== "failed") return;
    const artifacts = path.join(process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY!, "..", "artifacts");
    fs.mkdirSync(artifacts, { recursive: true });
    const name = this.currentTest.title.replace(/[^a-z0-9]+/gi, "-");
    for (const capture of [
      async () =>
        fs.writeFileSync(
          path.join(artifacts, `${name}.html`),
          await browser.execute(() => document.documentElement.outerHTML),
        ),
      async () => browser.saveScreenshot(path.join(artifacts, `${name}.png`)),
    ]) {
      try {
        await capture();
      } catch (err) {
        console.warn("Failure capture:", err);
      }
    }
  });

  before(async function () {
    if (phase !== PHASE) return;
    await browser.tauri.switchWindow("main");
    await browser.waitUntil(async () => (await $("#app").getHTML()).length > 200, {
      timeout: 20_000,
      timeoutMsg: "The frontend never rendered",
    });
    await $(`.vm-row[data-id="${VM_ID}"]`).waitForExist({
      timeout: 10_000,
      timeoutMsg: "Synthetic 9.2.2 Mac was not loaded into the Library",
    });
  });

  run("walks the 5-step Upgrade Wizard, verifies OS 9.3 badge, refuses downgrade, and removes SheepBatchImage", async () => {
    const screenshotDir = process.env.NS_UPGRADE_SCREENSHOT_DIR
      || path.join(process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY!, "..", "installer-ui-screenshots");
    fs.mkdirSync(screenshotDir, { recursive: true });

    const shoot = async (filename: string) => {
      await browser.pause(200);
      await browser.saveScreenshot(path.join(screenshotDir, filename));
    };

    await freshClick(`.vm-row[data-id="${VM_ID}"]`, { what: "synthetic 9.2.2 Mac row" });
    await waitForFreshEnabled('[data-action="install-os93-upgrade"]', {
      timeout: 15_000,
      timeoutMsg: "Install OS 9.3 Beta 1 Upgrade button never appeared for eligible 9.2.2 Mac",
    });
    await freshClick('[data-action="install-os93-upgrade"]', {
      what: "Install OS 9.3 Beta 1 Upgrade button",
    });

    // Step 1: Welcome
    await waitForFreshDisplayed('#install-os93-upgrade-modal [data-upgrade-step="welcome"]', {
      timeout: 10_000,
      timeoutMsg: "Upgrade Wizard Step 1 (Welcome) did not open",
    });
    const welcomeText = await freshText('#install-os93-upgrade-modal [data-upgrade-step="welcome"]');
    expect(welcomeText).toContain("SheepStation OS 9.3 Beta 1");
    expect(welcomeText).toContain("Release-pinned SHA-256 verification");
    await shoot("01-welcome.png");

    // Step 2: Read Me
    await freshClick('#install-os93-upgrade-modal [data-modal="upgrade-next"]', {
      what: "Welcome Continue button",
    });
    await waitForFreshDisplayed('#install-os93-upgrade-modal [data-upgrade-step="readme"]', {
      timeout: 10_000,
      timeoutMsg: "Upgrade Wizard Step 2 (Read Me) did not appear",
    });
    const readmeText = await freshText("#install-os93-upgrade-modal .upgrade-wizard__readme");
    expect(readmeText).toContain("SheepStation OS 9.3 Beta 1 Upgrade Disc");
    await shoot("02-readme.png");

    // Step 3: Custom Select Packages
    await freshClick('#install-os93-upgrade-modal [data-modal="upgrade-next"]', {
      what: "Read Me Continue button",
    });
    await waitForFreshDisplayed('#install-os93-upgrade-modal [data-upgrade-step="select"]', {
      timeout: 10_000,
      timeoutMsg: "Upgrade Wizard Step 3 (Custom Select Packages) did not appear",
    });
    const osCoreSelector = '#install-os93-upgrade-modal input[data-upgrade-package="org.sheepstation.os"]';
    const batchSelector = '#install-os93-upgrade-modal input[data-upgrade-package="org.sheepstation.sheepbatchimage"]';
    const guestToolsSelector = "#install-os93-upgrade-modal #upgrade-stage-guest-tools";

    expect(await freshSelected(osCoreSelector)).toBe(true);
    expect(await freshEnabled(osCoreSelector)).toBe(false);
    expect(await freshSelected(batchSelector)).toBe(true);
    expect(await freshEnabled(batchSelector)).toBe(true);
    expect(await freshSelected(guestToolsSelector)).toBe(false);
    const selectText = await freshText('#install-os93-upgrade-modal [data-upgrade-step="select"]');
    expect(selectText).toContain("Hosted OpenGL Preview, SheepStation Agent, MCP automation, Hybrid, and WebView remain off by default.");
    await waitForFreshEnabled('#install-os93-upgrade-modal [data-modal="upgrade-install"]', {
      timeout: 30_000,
      timeoutMsg: "Install stayed disabled after the check of the Mac's disk",
    });
    // The package list is taller than the dialog, so the buttons must stay put while it scrolls.
    const installPastDialog = await browser.execute(() => {
      const dialog = document.querySelector("#install-os93-upgrade-modal .modal-panel")!;
      const install = dialog.querySelector('[data-modal="upgrade-install"]')!;
      return Math.round(install.getBoundingClientRect().bottom - dialog.getBoundingClientRect().bottom);
    });
    expect(installPastDialog).toBeLessThan(0);
    await shoot("03-custom-select.png");

    // Step 4 -> Step 5: Install -> Done
    await freshClick('#install-os93-upgrade-modal [data-modal="upgrade-install"]', {
      what: "Upgrade Install button",
    });
    await waitForFreshDisplayed('#install-os93-upgrade-modal [data-upgrade-step="done"]', {
      timeout: 30_000,
      timeoutMsg: "Upgrade Wizard Step 5 (Done) did not appear after installation",
    });
    const doneText = await freshText('#install-os93-upgrade-modal [data-upgrade-step="done"]');
    expect(doneText).toContain("OS 9.3 Core");
    expect(doneText).toContain("SheepBatchImage");
    await shoot("04-progress-done.png");

    await freshClick('#install-os93-upgrade-modal [data-modal="upgrade-done"]', {
      what: "Upgrade Done button",
    });
    await browser.waitUntil(async () => !(await $("#install-os93-upgrade-modal").isExisting()), {
      timeout: 10_000,
      timeoutMsg: "Upgrade Wizard modal did not close after Done",
    });

    // Verify OS 9.3 Beta 1 badge appears and Upgrade Wizard is no longer offered
    await waitForFreshDisplayed(`.vm-row[data-id="${VM_ID}"] .vm-row__badge--os93`, {
      timeout: 15_000,
      timeoutMsg: "OS 9.3 Beta 1 badge never appeared on upgraded Mac row",
    });
    const badgeText = await freshText(`.vm-row[data-id="${VM_ID}"] .vm-row__badge--os93`);
    expect(badgeText).toBe("OS 9.3 Beta 1");
    expect(await $('[data-action="install-os93-upgrade"]').isExisting()).toBe(false);
    await waitForFreshDisplayed("[data-os93-downgrade-note]", {
      timeout: 10_000,
      timeoutMsg: "OS 9.3 downgrade disabled notice never appeared",
    });
    await shoot("05-library-os93-badge.png");

    // Verify backend refuses second install / downgrade on the upgraded Mac
    const reinstallError = await browser.execute(async (vmId) => {
      const api = (window as unknown as {
        __TAURI_INTERNALS__: { invoke: (cmd: string, args: object) => Promise<unknown> };
      }).__TAURI_INTERNALS__;
      try {
        await api.invoke("install_bundled_os93_upgrade", {
          id: vmId,
          selectedPackageIds: ["org.sheepstation.os"],
          stageGuestTools: false,
        });
        return null;
      } catch (err) {
        return typeof err === "string" ? err : JSON.stringify(err);
      }
    }, VM_ID);
    expect(reinstallError).not.toBeNull();
    expect(reinstallError).toContain("9.3");

    // Verify optional SheepBatchImage removal works while OS 9.3 badge remains
    const removeSelector = '[data-action="remove-upgrade-package"][data-package-id="org.sheepstation.sheepbatchimage"]';
    await waitForFreshEnabled(removeSelector, {
      timeout: 10_000,
      timeoutMsg: "Remove SheepBatchImage button was not rendered",
    });
    await freshClick(removeSelector, { what: "Remove SheepBatchImage button" });
    await waitForFreshDisplayed("#remove-upgrade-package-confirm", {
      timeout: 5_000,
      timeoutMsg: "Package removal confirmation modal did not open",
    });
    await freshClick('#remove-upgrade-package-confirm [data-modal="confirm"]', {
      what: "Confirm package removal button",
    });
    await browser.waitUntil(async () => !(await $("#remove-upgrade-package-confirm").isExisting()), {
      timeout: 10_000,
      timeoutMsg: "Package removal confirmation modal did not close",
    });
    await browser.waitUntil(async () => !(await $(removeSelector).isExisting()), {
      timeout: 15_000,
      timeoutMsg: "SheepBatchImage removal button did not clear after removal",
    });
    expect(await $(`.vm-row[data-id="${VM_ID}"] .vm-row__badge--os93`).isExisting()).toBe(true);
  });
});
