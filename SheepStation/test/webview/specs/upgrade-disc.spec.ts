import { expect } from "@wdio/globals";
import fs from "node:fs";
import path from "node:path";
import {
  freshClick,
  freshText,
  waitForFreshDisplayed,
  waitForFreshEnabled,
} from "../fresh-element.ts";

const PHASE = "upgrade-disc";
const VM_ID = "upgrade-mac.sheepvm";

describe("SheepStation OS 9.3 setup and installed packages", () => {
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

  run("cancels CD setup before writes, then verifies synthetic receipts, downgrade refusal and package removal", async () => {
    const screenshotDir = process.env.NS_UPGRADE_SCREENSHOT_DIR
      || path.join(process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY!, "..", "installer-ui-screenshots");
    fs.mkdirSync(screenshotDir, { recursive: true });

    const shoot = async (filename: string) => {
      await browser.pause(200);
      await browser.saveScreenshot(path.join(screenshotDir, filename));
    };

    await freshClick(`.vm-row[data-id="${VM_ID}"]`, { what: "synthetic 9.2.2 Mac row" });
    await waitForFreshEnabled('[data-action="begin-os93-setup"]', {
      timeout: 15_000,
      timeoutMsg: "Choose CD & Set Up never appeared for the eligible Enhanced Mac",
    });
    const picker = await browser.tauri.mock("plugin:dialog|open");
    await picker.mockResolvedValue(null);
    await freshClick('[data-action="begin-os93-setup"]', { what: "Choose CD & Set Up" });
    expect(await $("#begin-os93-confirm").isExisting()).toBe(false);
    // No Apple media is needed to test cancellation: this path must never be opened.
    await picker.mockResolvedValue("/not-opened/universal-922.iso");
    await freshClick('[data-action="begin-os93-setup"]', { what: "Choose CD & Set Up" });
    await waitForFreshDisplayed("#begin-os93-confirm", {
      timeout: 5_000, timeoutMsg: "CD setup confirmation never opened",
    });
    const plan = await freshText("#begin-os93-confirm");
    for (const text of ["Beta 1 Test Mac", "no uninstall", "backup", "skip Apple's installer", "Restart", "Eject the Apple CD in Finder"]) expect(plan).toContain(text);
    await shoot("01-cd-setup-confirm.png");
    await freshClick('#begin-os93-confirm [data-modal="cancel"]', { what: "Cancel before changes" });
    await browser.waitUntil(async () => !(await $("#begin-os93-confirm").isExisting()), {
      timeout: 5_000, timeoutMsg: "CD setup confirmation did not close",
    });
    await picker.mockRestore();
    const setup = await browser.execute(async (vmId) => {
      const api = (window as unknown as { __TAURI_INTERNALS__: { invoke: (cmd: string, args: object) => Promise<unknown> } }).__TAURI_INTERNALS__;
      const profiles = await api.invoke("list_vms", {}) as { id: string; os93_setup?: string | null }[];
      return profiles.find((vm) => vm.id === vmId)?.os93_setup ?? null;
    }, VM_ID);
    expect(setup).toBeNull();

    // Keep coverage of the available offline backend on synthetic HFS+ media. This is
    // receipt/package-management evidence, not a guest installer acceptance result.
    // The retired five-step host wizard remains covered by its focused unit tests.
    await browser.execute(async (vmId) => {
      const api = (window as unknown as { __TAURI_INTERNALS__: { invoke: (cmd: string, args: object) => Promise<unknown> } }).__TAURI_INTERNALS__;
      await api.invoke("install_bundled_os93_upgrade", {
        id: vmId, selectedPackageIds: ["org.sheepstation.os", "org.sheepstation.sheepbatchimage"], stageGuestTools: false,
      });
    }, VM_ID);
    await browser.refresh();
    await waitForFreshDisplayed(`.vm-row[data-id="${VM_ID}"]`, { timeout: 15_000, timeoutMsg: "Synthetic Mac did not reload" });
    await freshClick(`.vm-row[data-id="${VM_ID}"]`, { what: "installed synthetic Mac row" });

    // Verify OS 9.3 Beta 1 badge appears and Upgrade Wizard is no longer offered
    await waitForFreshDisplayed(`.vm-row[data-id="${VM_ID}"] .vm-row__badge--os93`, {
      timeout: 15_000,
      timeoutMsg: "OS 9.3 Beta 1 badge never appeared on upgraded Mac row",
    });
    const badgeText = await freshText(`.vm-row[data-id="${VM_ID}"] .vm-row__badge--os93`);
    expect(badgeText).toBe("OS 9.3 Beta 1");
    expect(await $('[data-action="begin-os93-setup"]').isExisting()).toBe(false);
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
