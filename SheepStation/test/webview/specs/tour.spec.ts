import { openAssistant, selectAssistantTarget, waitForAssistantClosed, focusMacSettings } from "../workspace.ts";
import { expect } from "@wdio/globals";
import fs from "node:fs";
import path from "node:path";
import { freshAttr, freshClick, freshEnabled, freshSetValue, freshText } from "../fresh-element.ts";
import { hiddenConsoleMessage, hostDesktopLock, recordHostRefusal } from "../host-desktop.ts";

/**
 * The screenshot tour: a capture pass over every surface a new user meets,
 * driven through the real packaged WKWebView.
 *
 * WHY this is a test and not a script. Reviewing a UI needs the UI, and the
 * only honest way to see this one is to render it — reading `main.ts` tells you
 * what the markup says, not what the user faces. This phase exists so that
 * design review has evidence instead of recollection, and so a later change can
 * be compared against a captured baseline rather than a memory of one.
 *
 * It asserts rather than merely clicking. A tour that captured a blank window
 * would be worse than no tour: it would look like evidence. Every surface is
 * waited for and checked before it is photographed, so a missing screenshot is
 * a failed run, never a quiet gap in the contact sheet.
 *
 * Run it through `run-tour.sh`, which owns the isolated library. The tour adapts
 * to what that library holds: an empty one yields the first-run surfaces, a
 * seeded one yields the populated ones. Neither creates or deletes a Mac — the
 * tour is read-only against seeded libraries so it can be pointed at a copy of
 * a real one without risk.
 */

const TOUR_PHASE = "tour";

interface Shot {
  name: string;
  note: string;
}

function contactSheet(hasVms: boolean, captured: Shot[]): string {
  const fixtureState = process.env.NS_TOUR_LIBRARY_STATE;
  const libraryLabel = fixtureState === "populated"
    ? "generated populated"
    : fixtureState ?? (hasVms ? "seeded" : "empty");
  return [
    "# SheepStation surface tour",
    "",
    `library: ${libraryLabel}`,
    "",
    ...captured.map((shot) => `- **${shot.name}.png** — ${shot.note}`),
    "",
  ].join("\n");
}

describe("SheepStation surface tour", () => {
  const phase = process.env.NS_SILICONSHEEP_UI_TEST_PHASE ?? "create";
  const captured: Shot[] = [];

  (phase === TOUR_PHASE ? it : it.skip)("captures every first-run and library surface", async () => {
    const library = path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY!);
    const artifacts = path.join(path.dirname(library), "artifacts", "tour");
    fs.mkdirSync(artifacts, { recursive: true });

    const shoot = async (name: string, note: string) => {
      await browser.pause(250); // let transitions settle before the shutter
      await browser.saveScreenshot(path.join(artifacts, `${name}.png`));
      captured.push({ name, note });
    };

    // Use logical Tauri dimensions: WebDriver's window size crosses Retina inconsistently.
    // Assert the realized viewport so a capture at the wrong size cannot pass as responsive QA.
    const resize = async (width: number, height: number) => {
      await browser.execute(async (size) => {
        const tauri = (window as unknown as {
          __TAURI_INTERNALS__: {
            invoke: (command: string, args: object) => Promise<unknown>;
            metadata: { currentWindow: { label: string } };
          };
        }).__TAURI_INTERNALS__;
        await tauri.invoke("plugin:window|set_size", {
          label: tauri.metadata.currentWindow.label,
          value: { Logical: size },
        });
      }, { width, height });
      await browser.waitUntil(async () => await browser.execute((expected) =>
        Math.abs(innerWidth - expected) <= 2, width), {
        timeout: 5_000, timeoutMsg: `Viewport did not reach ${width} CSS pixels`,
      });
    };

    const assertContained = async (selector: string) => {
      const bounds = await browser.execute((query) => {
        const el = document.querySelector<HTMLElement>(query)!;
        const rect = el.getBoundingClientRect();
        return { left: rect.left, right: rect.right, top: rect.top, bottom: rect.bottom,
          width: innerWidth, height: innerHeight, overflow: el.scrollWidth - el.clientWidth };
      }, selector);
      expect(bounds.left).toBeGreaterThanOrEqual(-1);
      expect(bounds.right).toBeLessThanOrEqual(bounds.width + 1);
      expect(bounds.top).toBeGreaterThanOrEqual(-1);
      expect(bounds.bottom).toBeLessThanOrEqual(bounds.height + 1);
      expect(bounds.overflow).toBeLessThanOrEqual(1);
    };

    // Wait with a FRESH query on every poll. WebKit's WebDriver resolves a stale element
    // reference to null instead of raising "stale element reference", so WDIO never refetches
    // and `$(sel).waitForDisplayed()` keeps polling a node that a re-render already replaced
    // until it times out -- the element is on screen the whole time. The Library re-renders
    // after the wizard closes and Mac Settings re-renders after its prefs load, which
    // made the populated tour fail about one run in four (#2087). A fresh `$()` per poll
    // cannot go stale; this does not relax what counts as displayed.
    const waitShown = async (selector: string, timeout = 10_000, timeoutMsg?: string) => {
      await browser.waitUntil(async () => {
        try {
          return await $(selector).isDisplayed();
        } catch {
          return false;
        }
      }, {
        timeout,
        timeoutMsg: timeoutMsg ?? `element ("${selector}") still not displayed after ${timeout}ms`,
      });
    };

    const switchToSurface = async (selector: string, description: string) => {
      await browser.waitUntil(async () => {
        for (const handle of await browser.getWindowHandles()) {
          try {
            await browser.switchToWindow(handle);
            if (await $(selector).isExisting()) return true;
          } catch {
            // A window may close while its handles are enumerated; retry the live set.
          }
        }
        return false;
      }, { timeout: 20_000, interval: 100, timeoutMsg: `${description} never became reachable` });
    };

    const closeHelpWindow = async () => {
      await browser.switchToWindow("main");
      await browser.execute(async () => {
        const api = (window as unknown as { __TAURI_INTERNALS__: { invoke: (command: string, args: object) => Promise<void> } }).__TAURI_INTERNALS__;
        await api.invoke("plugin:window|close", { label: "help" });
      });
      // Native close is queued. Do not open the next window while Help's
      // destruction can still change native focus underneath a screenshot.
      await browser.waitUntil(async () => !(await browser.execute(async () => {
        const api = (window as unknown as { __TAURI_INTERNALS__: { invoke: (command: string) => Promise<string[]> } }).__TAURI_INTERNALS__;
        return (await api.invoke("plugin:window|get_all_windows")).includes("help");
      })), { timeout: 10_000, timeoutMsg: "Help did not close independently" });
      await browser.execute(async () => {
        const api = (window as unknown as { __TAURI_INTERNALS__: { invoke: (command: string, args: object) => Promise<void> } }).__TAURI_INTERNALS__;
        await api.invoke("plugin:window|set_focus", { label: "main" });
      });
    };

    const throwIfDesktopLocked = (boundary: string): void => {
      const lock = hostDesktopLock();
      if (lock.state === "locked") {
        recordHostRefusal(lock, boundary);
        throw new Error(hiddenConsoleMessage(lock));
      }
    };

    throwIfDesktopLocked("tour:before");

    try {
      await browser.tauri.switchWindow("main");

    // Wait for the first paint. `#app` is populated by render(); an empty body
    // means the frontend threw before its first render and every screenshot
    // after this point would be a picture of nothing.
    await browser.waitUntil(async () => (await $("#app").getHTML()).length > 200, {
      timeout: 20_000,
      timeoutMsg: "The frontend never rendered — the tour would have captured a blank window",
    });

    const fixtureState = process.env.NS_TOUR_LIBRARY_STATE;
    // The first paint can precede the backend's asynchronous library response. Wait for the
    // fixture's positive surface first; otherwise the previous paint can be misread as this run.
    if (fixtureState === "empty") {
      await waitShown(".empty-state:not([role='alert'])", 10_000);
    } else if (fixtureState === "populated") {
      await waitShown('.vm-row[data-id="tour-mac.sheepvm"]', 10_000);
    } else if (fixtureState === "unreadable") {
      await waitShown(".empty-state[role='alert']", 10_000);
    }
    const rows = await $$(".vm-row");
    const hasVms = rows.length > 0;
    // The wizard rebuilds the Library DOM; retain the identity, not an element handle.
    const firstVmId = hasVms ? await rows[0].getAttribute("data-id") : null;
    // Three states, not two. A library that could not be read also shows zero Macs, and it
    // deliberately offers repair actions instead of the invitation to create one -- so the wizard
    // walk below does not apply to it.
    const loadFailed = !hasVms && (await $(".empty-state[role='alert']").isExisting());

    // Identify the generated fixture before navigating. Branching only on whatever happened to
    // render let a leaked session turn empty into populated (or unreadable into empty) and then
    // exercise the wrong half of the tour while still producing plausible screenshots.
    if (fixtureState === "empty") {
      expect(rows).toHaveLength(0);
      expect(loadFailed).toBe(false);
      expect(await $(".empty-state:not([role='alert'])").isDisplayed()).toBe(true);
    } else if (fixtureState === "populated") {
      expect(rows).toHaveLength(3);
      // Nobody has selected this Mac yet, so its row cannot depend on the detail pane reading it.
      await browser.waitUntil(async () =>
        await freshText('.vm-row[data-id="asleep.sheepvm"] .vm-row__state') === "Suspended", {
        timeout: 10_000, timeoutMsg: "A suspended Mac that was never selected is not listed as Suspended",
      });
      expect(await $('.vm-row[data-id="tour-mac.sheepvm"]').isDisplayed()).toBe(true);
      expect(loadFailed).toBe(false);
    } else if (fixtureState === "unreadable") {
      expect(rows).toHaveLength(0);
      expect(loadFailed).toBe(true);
      expect(await $('button[data-action="wizard"]').isExisting()).toBe(false);
    }

    if (loadFailed) {
      await shoot("01-library-load-error", "A library whose manifest could not be read");
      const actions = await $$(".empty-state__actions .btn").map((button) => button.getText());
      fs.writeFileSync(
        path.join(artifacts, "library-load-error.txt"),
        `offered actions: ${actions.join(", ")}\n` +
          `offers to create a Mac: ${await $('button[data-action="wizard"]').isExisting()}\n`,
      );
      expect(actions).toContain("Try Again");
      // Creating a Mac here is what used to overwrite the damaged manifest. Its absence is the
      // product behaviour under test, so assert it rather than merely photographing it.
      expect(await $('button[data-action="wizard"]').isExisting()).toBe(false);
      fs.writeFileSync(
        path.join(artifacts, "INDEX.md"),
        `# SheepStation surface tour\n\nlibrary: unreadable\n\n- **01-library-load-error.png** — ${
          "A library whose manifest could not be read"}\n`,
      );
      return;
    }

    if (!hasVms) {
      // ---- First-run surfaces -------------------------------------------
      await waitShown(".empty-state");
      await shoot("01-first-run-empty-library", "What a user with no Macs sees on launch");

      // The recovery banner shares the screen already captured above, so a
      // second screenshot of it is byte-identical and proves nothing. Record
      // its text instead — that is the part a reviewer needs to judge.
      const banner = await $(".error-banner");
      const bannerText = (await banner.isExisting()) && (await banner.isDisplayed())
        ? await banner.getText()
        : "(no recovery banner on this host)";
      fs.writeFileSync(path.join(artifacts, "first-run-banner.txt"), `${bannerText}\n`);

      // #816 asked that the banner not co-exist with an enabled invitation to create a Mac.
      // The answer used to be a DISABLED New Mac plus a banner plus a sentence explaining the
      // disablement -- one problem described in three places, with the unblocking action in
      // the one furthest from the eye. First run now offers the engine step instead, so the
      // assertion is stronger: exactly ONE enabled primary, and it is the one that unblocks
      // the app. See the IA spec, section 3.5.
      const newMac = await $('button[data-action="wizard"]');
      const chooseEmulator = await $('button[data-action="choose-emulator"]');
      const engineMissing = !(await newMac.isEnabled());
      const enabledPrimaries = await browser.execute(() =>
        Array.from(document.querySelectorAll<HTMLButtonElement>(".empty-state .btn-primary"))
          .filter((b) => !b.disabled)
          .map((b) => b.dataset.action || ""),
      );
      fs.writeFileSync(
        path.join(artifacts, "engine-gating.txt"),
        `engine reported missing: ${engineMissing}\n` +
          `enabled primary actions: ${JSON.stringify(enabledPrimaries)}\n` +
          `New Mac offered at all: ${await newMac.isExisting()}\n`,
      );
      if (engineMissing) {
        // No disabled primary to explain, because there is no primary that cannot be used.
        expect(await chooseEmulator.isExisting()).toBe(true);
        expect(await chooseEmulator.isEnabled()).toBe(true);
        expect(await newMac.isEnabled()).toBe(false);
        // Import belongs to the native File menu, rather than this button stack.
        expect(await $('button[data-action="import-prefs"]').isExisting()).toBe(false);
      } else {
        expect(await newMac.isEnabled()).toBe(true);
      }
    } else {
      // ---- Library surfaces ---------------------------------------------
      // `$(".vm-row")` resolves the first row, the same element rows[0] named; query it fresh.
      await freshClick(".vm-row", { what: "first Library row" });
      await waitShown(".detail-header");
      expect(await $(".detail-preview").isExisting()).toBe(false);
      expect(await $$(".detail-header__actions img")).toHaveLength(0);
      await assertContained('[data-action="show-help"]');
      expect(await $('[data-action="import-prefs"]').isExisting()).toBe(false);
      await expect($('[data-action="settings"]')).toHaveText("Mac Settings…");
      await shoot("01-library-detail", "Compact Mac Library with a Mac selected");
      // The populated fixture is a stopped NewWorld Mac. The pre-start graphics
      // chooser modal is retired: launching starts directly (here showing the
      // synthetic disk-less launch refusal modal without mutating vms.json).
      if (fixtureState === "populated") {
        // Let the detail pane repaint before Enter. That used to move focus back
        // to the first row while leaving the second Mac visibly selected.
        await browser.execute(() => document.querySelector<HTMLElement>(".vm-row")!.focus());
        await browser.keys("ArrowDown");
        await waitShown('.vm-row[aria-selected="true"][data-id="backup.sheepvm"]');
        expect(await browser.execute(() => (document.activeElement as HTMLElement)?.dataset.id)).toBe("backup.sheepvm");
        await browser.keys("Enter");
        await waitShown("#error-modal");
        expect(await $("#graphics-start-modal").isExisting()).toBe(false);
        await freshClick('#error-modal [data-modal="cancel"]');
        await browser.waitUntil(async () => !await $("#error-modal").isExisting());

        const search = (query: string) => browser.execute((value: string) => {
          const field = document.querySelector<HTMLInputElement>("#library-search")!;
          field.value = value;
          field.dispatchEvent(new Event("input", { bubbles: true }));
        }, query);
        await search("Tour");
        await waitShown('.detail-header [data-action="launch"][data-id="tour-mac.sheepvm"]');
        // A dropped Mac pointer explicitly requests a different, currently hidden Mac.
        const pointer = path.join(artifacts, "backup.sheepstation");
        fs.writeFileSync(pointer, JSON.stringify({ schema: "sheepstation-mac-pointer/1", id: "backup.sheepvm" }));
        await browser.execute(async (filename: string) => {
          const api = (window as any).__TAURI_INTERNALS__;
          await api.invoke("plugin:event|emit_to", {
            target: { kind: "Webview", label: api.metadata.currentWebview.label },
            event: "tauri://drag-drop", payload: { paths: [filename], position: { x: 10, y: 10 } },
          });
        }, pointer);
        await waitShown('.vm-row[aria-selected="true"][data-id="backup.sheepvm"]');
        await expect($("#library-search")).toHaveValue("");
        await search("no matching name");
        await waitShown(".library-filter-empty");
        expect(await $(".cc-detail [data-id]").isExisting()).toBe(false);
        await freshClick('[data-action="clear-library-filter"]');
        await waitShown('.vm-row[aria-selected="true"][data-id="tour-mac.sheepvm"]');
        await resize(560, 440);
        await freshClick('.detail-header button[data-action="launch"]');
        await waitShown("#error-modal");
        expect(await $("#graphics-start-modal").isExisting()).toBe(false);
        await browser.keys("Escape");
        await browser.waitUntil(async () => !await $("#error-modal").isExisting());
      }

      // Setup has its own window; the compact chooser no longer has to fit its forms.
      await resize(520, 360);
      await assertContained(".cc-master-detail");
      await expect($('.detail-header [data-action="settings"]')).toBeDisplayed();
      await shoot("01b-library-minimum", "Compact Mac List at 520 × 360");

      const actions = await $('button[data-action="vm-actions"]');
      if (await actions.isDisplayed()) {
        await freshClick('button[data-action="vm-actions"]', { what: "per-Mac Actions button" });
        await browser.pause(300);
        await shoot("02-library-actions-menu", "Per-Mac actions overflow menu");
        await browser.keys("Escape");
        await browser.pause(200);
      }
    }

    // Import's File-menu route must reach the picker with zero Macs as well as
    // with a selection. A missing fixture path proves the backend was reached
    // without creating or changing a Mac. This checks routing, not AppKit clicks.
    const importPicker = await browser.tauri.mock("plugin:dialog|open");
    await importPicker.mockResolvedValue(path.join(artifacts, "missing-import-prefs"));
    try {
      await browser.execute(async () => {
        const api = (window as unknown as { __TAURI_INTERNALS__: {
          invoke: (command: string, args: object) => Promise<unknown>;
          metadata: { currentWindow: { label: string } };
        } }).__TAURI_INTERNALS__;
        await api.invoke("plugin:event|emit_to", {
          target: { kind: "WebviewWindow", label: api.metadata.currentWindow.label },
          event: "menu-command", payload: "file.import",
        });
      });
      await waitShown("#error-modal");
      expect(await freshText("#error-modal-message")).toContain("Import failed");
      await freshClick('#error-modal [data-modal="cancel"]');
    } finally {
      await importPicker.mockRestore();
    }

    // ---- Help / FAQ ------------------------------------------------------
    // Reachability is itself the finding: at zero VMs the sidebar footer that
    // holds Help is not rendered, so this records whether the control exists on
    // the surface under test rather than assuming it does.
    const help = await $('button[data-action="show-help"]');
    const helpReachable = await help.isExisting();
    if (helpReachable) {
      // Menu Help must work with no selected Mac. Burst requests must converge
      // on one window without a duplicate-label error dialog.
      await browser.execute(async () => {
        const api = (window as unknown as { __TAURI_INTERNALS__: {
          invoke: (command: string, args: object) => Promise<unknown>;
          metadata: { currentWindow: { label: string } };
        } }).__TAURI_INTERNALS__;
        await Promise.all(Array.from({ length: 3 }, () => api.invoke("plugin:event|emit_to", {
          target: { kind: "WebviewWindow", label: api.metadata.currentWindow.label },
          event: "menu-command", payload: "help.faq",
        })));
      });
      await switchToSurface(".help-window", "the dedicated Help window");
      expect(await browser.execute(() => document.querySelector('[aria-modal="true"]') !== null)).toBe(false);
      await browser.waitUntil(
        async () => (await $(".faq-panel__body").getHTML()).length > 400,
        { timeout: 10_000, timeoutMsg: "The Help panel never loaded its content" },
      );
      await shoot("03-help-faq", "Independent Help/FAQ window");
      // #819: the FAQ is a repository file, and its contributor preamble used to reach users.
      const faqBody = await freshText(".faq-panel__body");
      expect(faqBody).not.toContain("lives here in the repo");
      expect(faqBody).not.toContain("Frequently Asked Questions");
      await freshSetValue("#help-search", "translated cache");
      expect(await freshText(".help-reading")).toContain("translated-code cache");
      await freshSetValue("#help-search", "no-such-help-answer");
      expect(await freshText(".help-reading")).toContain("No results");
      await freshClick(".help-search__clear");
      expect(await freshText("#help-topic-heading")).toBe("Installing and setting up a Mac");
      await freshClick('.help-answer:has(a[href="#initializing-a-blank-system-disk"]) > summary');
      await freshClick('a[href="#initializing-a-blank-system-disk"]');
      // The fresh-disk answers now live in the first topic, so this in-topic link must open the
      // target answer without switching topics.
      expect(await freshText("#help-topic-heading")).toBe("Installing and setting up a Mac");
      expect(await browser.execute(() => document.querySelector<HTMLDetailsElement>("#initializing-a-blank-system-disk")?.open)).toBe(true);
      expect(await $$(".help-topic")).toHaveLength(4);
      await freshClick('[data-help-topic="2"]');
      expect(await freshText("#help-topic-heading")).toBe("Networking and secure websites");
      await freshClick('[data-help-topic="1"]');
      expect(await freshText("#help-topic-heading")).toBe("Running and managing Macs");
      await freshClick(".help-answer > summary");
      expect(await $(".help-answer").getAttribute("open")).toBeNull();
      await freshClick('[data-help-topic="3"]');
      expect(await freshText(".help-reading")).toContain("E-Maculation");
      await freshClick('[data-help-topic="0"]');
      await resize(640, 520);
      await assertContained(".help-reading");
      await shoot("03b-help-compact", "Topic sidebar and expandable answers at the minimum Help width");
      if (hasVms) {
        await freshSetValue("#help-search", "CueSheet");
        await freshClick('.help-reading a[href="#sheep-apps"]');
        await browser.switchToWindow("main");
        await waitShown("#catalog-sheep-apps-heading");
        expect(await freshText("#catalog-sheep-apps-heading")).toBe("Sheep Apps");
        expect(await $("#catalog-tab-apps").getAttribute("aria-selected")).toBe("true");
        expect(await freshText("#catalog-tabpanel")).toContain("Start this Mac");
        await freshClick('#catalog-modal [aria-label="Close"]');
      }
      // Help remains independent while the Library is usable, and a second
      // click reuses the existing native window instead of opening a duplicate.
      await browser.switchToWindow("main");
      expect(await $("#error-modal").isExisting()).toBe(false);
      const handlesWithHelp = (await browser.getWindowHandles()).length;
      expect(await $(".cc-master-detail").isExisting()).toBe(true);
      await freshClick('button[data-action="show-help"]');
      await switchToSurface(".help-window", "the existing Help window");
      expect((await browser.getWindowHandles()).length).toBe(handlesWithHelp);
      await closeHelpWindow();
      // The backend uses this URL when a menu command recreates the Library.
      // Verify the new WebView consumes it after initialization, then removes
      // it so a later reload cannot replay a picker/assistant action.
      await browser.execute(() => { window.location.href = "index.html?library-menu=help.faq"; });
      await switchToSurface(".help-window", "Help from a cold Library handoff");
      await browser.switchToWindow("main");
      expect(await browser.execute(() => new URLSearchParams(location.search).has("library-menu"))).toBe(false);
      await closeHelpWindow();
    }
    fs.writeFileSync(
      path.join(artifacts, "help-reachability.txt"),
      `help control present on ${hasVms ? "populated" : "empty"} library: ${helpReachable}\n`,
    );

    // ---- Setup Assistant: independent window, one decision per page --------
    if (await freshEnabled('button[data-action="wizard"]')) {
      const methodHeading = "How would you like to create your Mac?";
      const installHeading = "What would you like to install?";
      const importHeading = "How would you like to use your disk?";
      const create = '[data-action="target-disk-mode"][data-mode="create"]';
      const existing = '[data-action="target-disk-mode"][data-mode="existing"]';
      const enhanced = '[data-action="experience-tier"][data-tier="os93"]';
      const faithful = '[data-action="experience-tier"][data-tier="faithful922"]';
      const legacy = '[data-action="experience-tier"][data-tier="legacy"]';
      const expectPage = async (heading: string, count: string) => {
        expect(await freshText("#wizard-step-title")).toBe(heading);
        expect(await freshText(".wizard-page-count")).toBe(count);
      };
      // Each decision must fit at the assistant's own size, including the last card
      // above the fixed navigation row. A hidden or zero-sized option is a failure too.
      const expectCards = async (action: string, count: number) => {
        const layout = await browser.execute(() => {
          const content = document.querySelector(".wizard-content")!;
          const top = Math.max(0, content.getBoundingClientRect().top);
          const bottom = Math.min(innerHeight, document.querySelector(".wizard-nav")!.getBoundingClientRect().top);
          const cards = [...content.querySelectorAll<HTMLButtonElement>('button[role="radio"]')].map((card) => {
            const rect = card.getBoundingClientRect();
            const fits = getComputedStyle(card).visibility === "visible" && rect.width > 0 && rect.height > 0
              && rect.top >= top - 1 && rect.bottom <= bottom + 1 && rect.left >= -1 && rect.right <= innerWidth + 1;
            return { action: card.dataset.action, fits };
          });
          return { cards, overflow: content.scrollWidth - content.clientWidth };
        });
        expect(layout.overflow).toBeLessThanOrEqual(1);
        expect(layout.cards).toHaveLength(count);
        for (const card of layout.cards) expect(card).toEqual({ action, fits: true });
      };

      await openAssistant({ what: "New Mac" });
      await waitShown(existing);
      await expectPage(methodHeading, "1 / 5");
      await expectCards("target-disk-mode", 2);
      expect(await freshAttr(create, "aria-checked")).toBe("true");
      expect(await freshText(create)).toContain("Install Mac OS on a new Mac");
      expect(await freshText(existing)).toContain("Use an existing Mac OS system disk");
      expect(await freshAttr(existing, "aria-checked")).toBe("false");
      await shoot("04-assistant-method", "Choose a new Mac or an existing system disk");
      await browser.execute(() => document.dispatchEvent(new KeyboardEvent("keydown", { key: "Escape", bubbles: true })));
      await waitForAssistantClosed();
      await waitShown(".cc-master-detail");
      await openAssistant();
      await freshClick('[data-action="wizard-next"]');
      await waitShown(enhanced);
      await expectPage(installHeading, "2 / 5");
      await expectCards("experience-tier", 3);
      expect(await freshAttr(enhanced, "aria-checked")).toBe("true");
      expect(await freshAttr(faithful, "aria-checked")).toBe("false");
      expect(await freshAttr(legacy, "aria-checked")).toBe("false");
      expect(await freshText(enhanced)).toContain("SheepStation OS 9.3 (Recommended)");
      expect(await freshText(faithful)).toContain("Classic Mac OS 9.2.2 (Faithful)");
      expect(await freshText(legacy)).toContain("Older Mac OS versions (Legacy)");
      await shoot("04a-assistant-experience", "Choose an OS for a new Mac");
      const ready = await browser.waitUntil(async () => await freshEnabled('[data-action="wizard-next"]'), { timeout: 20_000 }).then(() => true, () => false);
      if (process.env.NS_TOUR_INSTALLER && !ready) {
        throw new Error("Supported setup did not become ready; the requested installer tour was not run");
      }
      if (ready) {
        await freshClick('[data-action="wizard-next"]');
        await waitShown("[data-installer-help]");
        await expectPage("Choose Your Mac OS Installer", "3 / 5");
        expect(await freshText("[data-os93-installer-note]")).toContain("Install SheepStation OS 9.3");
        await shoot("04b-assistant-media", "Installer selection has a route-specific heading");
        // An optional real installer extends the read-only tour through the supported path.
        // The library remains untouched: stop at review and return to the media page.
        const installer = process.env.NS_TOUR_INSTALLER;
        if (installer) {
          const realPicker = await browser.tauri.mock("plugin:dialog|open");
          await realPicker.mockResolvedValue(installer);
          await freshClick('[data-action="pick-disk"]');
          await browser.waitUntil(async () => await freshEnabled('[data-action="wizard-next"]'), { timeout: 60_000 });
          await shoot("04d-supported-media", "Recognised 9.2.2 installer");
          await freshClick('[data-action="wizard-next"]');
          await expectPage("Select a Mac Name", "4 / 5");
          expect(await freshText(".wizard-section")).toContain("256 MB (default)");
          expect(await $("#ram-select").isExisting()).toBe(false);
          await shoot("04e-supported-name", "Supported Mac naming and options");
          await freshClick('[data-action="wizard-next"]');
          await expectPage("Review Your Mac", "5 / 5");
          expect(await freshText(".review-card")).toContain("SheepStation OS 9.3 (Enhanced)");
          await shoot("04f-supported-review", "Supported Mac before creation");
          await resize(560, 540);
          // set_size measures the window including its title bar; the WebView is shorter.
          const outer = await browser.execute(async () => {
            const t = (window as any).__TAURI_INTERNALS__;
            const label = t.metadata.currentWindow.label;
            const size = await t.invoke("plugin:window|outer_size", { label });
            const scale = await t.invoke("plugin:window|scale_factor", { label });
            return { width: size.width / scale, height: size.height / scale };
          });
          expect(Math.abs(outer.width - 560)).toBeLessThanOrEqual(2);
          expect(Math.abs(outer.height - 540)).toBeLessThanOrEqual(2);
          await assertContained(".wizard-nav");
          await shoot("04g-supported-review-minimum", "Review at the minimum assistant size");
          await freshClick('[data-action="wizard-back"]');
          await expectPage("Select a Mac Name", "4 / 5");
          await freshClick('[data-action="wizard-back"]');
          await expectPage("Choose Your Mac OS Installer", "3 / 5");
          await realPicker.mockRestore();
        }
        const invalidIso = path.join(artifacts, "not-an-installer.iso");
        fs.writeFileSync(invalidIso, Buffer.alloc(2 * 1024 * 1024));
        const picker = await browser.tauri.mock("plugin:dialog|open");
        await picker.mockResolvedValue(invalidIso);
        await freshClick('[data-action="pick-disk"]');
        await waitShown(".setup-callout.error", 30_000);
        expect(await freshText(".setup-callout.error")).toContain("couldn't read this file as a Mac OS install disc");
        expect(await freshEnabled('[data-action="wizard-next"]')).toBe(false);
        await shoot("04c-assistant-refusal", "Invalid media remains refused in the new layout");
        await freshClick(".wizard-section details > summary");
        await freshClick('[data-action="pick-rom-override"]');
        await waitShown('[data-action="clear-rom-override"]');
        await picker.mockRestore();
        await freshClick('[data-action="wizard-back"]');
        await expectPage(installHeading, "2 / 5");
      }
      await freshClick('[data-action="wizard-back"]');
      await expectPage(methodHeading, "1 / 5");
      await freshClick(existing);
      expect(await freshAttr(existing, "aria-checked")).toBe("true");
      await freshClick('[data-action="wizard-next"]');
      await expectPage(importHeading, "2 / 5");
      expect(await freshAttr(enhanced, "aria-checked")).toBe("true");
      expect(await freshText(enhanced)).toContain("Upgrade a copy to SheepStation OS 9.3");
      expect(await freshText(faithful)).toContain("No CD is needed");
      expect(await freshText(legacy)).toContain("disk in place");
      await shoot("04h-assistant-import", "Choose how to use the existing disk");
      if (ready) {
        // Both New World tiers must keep the original disk choice. Only the companion
        // route needs a second picker for the Apple CD that runs the upgrade.
        for (const tier of [enhanced, faithful]) {
          if (tier === faithful) await freshClick(faithful);
          expect(await freshAttr(tier, "aria-checked")).toBe("true");
          await browser.waitUntil(async () => freshEnabled('[data-action="wizard-next"]'));
          await freshClick('[data-action="wizard-next"]');
          await waitShown('[data-action="pick-target-disk"]');
          await expectPage("Choose an Existing System Disk", "3 / 5");
          expect(await $('[data-action="pick-cd"]').isExisting()).toBe(tier === enhanced);
          expect(await $("[data-installer-help]").isExisting()).toBe(false);
          await freshClick('[data-action="wizard-back"]');
          await expectPage(importHeading, "2 / 5");
        }
      }
      // Nonbootable files exercise only the advanced UI's explicit proceed-anyway path.
      // No profile is created and no guest is launched or accepted by this fixture.
      await freshClick(legacy);
      await expectPage(importHeading, "2 / 6");
      await freshClick('[data-action="wizard-back"]');
      await expectPage(methodHeading, "1 / 6");
      expect(await freshAttr(existing, "aria-checked")).toBe("true");
      await freshClick('[data-action="wizard-next"]');
      await expectPage(importHeading, "2 / 6");
      expect(await freshAttr(legacy, "aria-checked")).toBe("true");
      await freshClick('[data-action="wizard-next"]');
      await expectPage("Macintosh ROM File", "3 / 6");
      if (ready) {
        await freshClick('[data-action="wizard-back"]');
        await expectPage(importHeading, "2 / 6");
        await freshClick(enhanced);
        await browser.waitUntil(async () => freshEnabled('[data-action="wizard-next"]'));
        await expectPage(importHeading, "2 / 5");
        await freshClick('[data-action="wizard-next"]');
        await waitShown('[data-action="pick-target-disk"]');
        expect(await $('[data-action="clear-rom-override"]').isExisting()).toBe(false);
        await freshClick('[data-action="wizard-back"]');
        await freshClick(legacy);
        await freshClick('[data-action="wizard-next"]');
        await expectPage("Macintosh ROM File", "3 / 6");
      }
      const rom = path.join(artifacts, "ui-only-invalid.rom");
      const disk = path.join(artifacts, "ui-only-nonbootable.dsk");
      fs.writeFileSync(rom, Buffer.alloc(4 * 1024 * 1024)); fs.writeFileSync(disk, Buffer.alloc(4096));
      const picker = await browser.tauri.mock("plugin:dialog|open");
      await picker.mockResolvedValue(rom);
      await freshClick('[data-action="pick-rom"]');
      await browser.waitUntil(async () => await freshEnabled('[data-action="wizard-next"]'), { timeout: 20_000 });
      await shoot("05-assistant-rom", "Old World retains its explicit ROM page and warning");
      await freshClick('[data-action="wizard-next"]');
      await expectPage("Choose a Disk Image", "4 / 6");
      expect(await $(".wizard-section button[data-mode]").isExisting()).toBe(false);
      await waitShown('[data-action="pick-disk"]');
      await picker.mockResolvedValue(disk);
      await freshClick('[data-action="pick-disk"]');
      await browser.waitUntil(async () => freshEnabled('[data-action="wizard-next"]'));
      await freshClick('[data-action="wizard-next"]');
      await expectPage("Select a Mac Name", "5 / 6");
      await (await $("#vm-name")).setValue("");
      expect(await freshEnabled('[data-action="wizard-next"]')).toBe(false);
      await (await $("#vm-name")).setValue("UI Tour Mac");
      await selectAssistantTarget("macos86");
      await browser.execute(() => {
        const ram = document.querySelector<HTMLSelectElement>("#ram-select")!;
        ram.value = "512";
        ram.dispatchEvent(new Event("change", { bubbles: true }));
      });
      await freshClick('[data-action="wizard-back"]');
      await expectPage("Choose a Disk Image", "4 / 6");
      await freshClick('[data-action="wizard-next"]');
      await expectPage("Select a Mac Name", "5 / 6");
      await expect($("#ram-select")).toHaveValue("512");
      await shoot("06-assistant-name", "Name and memory are chosen before the conclusion");
      await freshClick('[data-action="wizard-next"]');
      await expectPage("Review Your Mac", "6 / 6");
      expect(await freshText(".review-card")).toContain("UI Tour Mac");
      expect(await freshText(".review-card")).toContain("Mac OS 8.6");
      expect(await freshText(".review-card")).toContain(path.basename(disk));
      expect(await $("#vm-name").isExisting()).toBe(false);
      expect(await browser.execute(() => { const el = document.querySelector(".review-card")!; return el.scrollWidth - el.clientWidth; })).toBeLessThanOrEqual(1);
      expect(await $(".review-card input, .review-card select").isExisting()).toBe(false);
      await shoot("06b-assistant-conclusion", "The conclusion summarizes the chosen Mac");
      await freshClick('[data-action="wizard-back"]');
      expect(await (await $("#vm-name")).getValue()).toBe("UI Tour Mac");
      await picker.mockRestore();
      await freshClick('[data-action="wizard-cancel"]');
      await waitShown("#cancel-wizard-confirm");
      await freshClick('#cancel-wizard-confirm [data-modal="confirm"]');
      await waitForAssistantClosed();
    }

    // ---- Independent per-Mac Settings ------------------------------------
    if (hasVms) {
      // Navigation hides the Library row, so retain the identity asserted before the tour.
      const vmId = fixtureState === "populated"
        ? "tour-mac.sheepvm"
        : firstVmId;
      // Cancelling the wizard returns to the unselected Library. Re-select the asserted Mac before
      // asking for its settings; a stale element handle from the pre-wizard DOM is not evidence.
      const rowSelector = `.vm-row[data-id="${vmId}"]`;
      await waitShown(rowSelector);
      await freshClick(rowSelector);
      await waitShown(".detail-header", 10_000);
      await freshClick('button[data-action="settings"]', { what: "Mac Settings button" });
      await browser.waitUntil(async () => (await browser.getWindowHandles()).length >= 2, {
        timeout: 20_000,
        timeoutMsg: "Mac Settings did not open this Mac's window",
      });
      await focusMacSettings(vmId);
      const labelsAfterSettings = await browser.execute(async () => {
        const api = (window as unknown as { __TAURI_INTERNALS__: { invoke: (command: string) => Promise<string[]> } }).__TAURI_INTERNALS__;
        return api.invoke("plugin:window|get_all_windows");
      });
      expect(labelsAfterSettings).toContain(`configuration-${vmId.replace(/[^a-zA-Z0-9_-]/g, "-")}`);

      // Settings renders after the window's own prefs load; asking for a tab during that
      // gap reports "not existing" and would silently drop sections from the contact sheet.
      await waitShown(".console-settings__shell", 20_000);

      expect(await browser.execute(() => { const nav = document.querySelector(".console-settings__nav")!; return nav.scrollHeight - nav.clientHeight; })).toBeLessThanOrEqual(1);
      // Which sections a STOPPED Mac offers: all of them. The split by state is a running-Mac
      // behaviour, and a stopped Mac's panel must stay whole.
      const tabs = await browser.execute(() =>
        Array.from(document.querySelectorAll(".console-settings__tab"))
          .map((tab) => tab.textContent?.trim() || ""),
      );
      expect(tabs.length).toBeGreaterThanOrEqual(14);
      expect(await browser.execute(() => Math.min(...Array.from(document.querySelectorAll('.console-settings__tab'))
        .map(tab => tab.getBoundingClientRect().height)))).toBeGreaterThanOrEqual(40);
      fs.writeFileSync(
        path.join(artifacts, "settings-in-mac-window.txt"),
        `settings opens independently of the Mac display: true\n` +
          `sections offered while stopped: ${JSON.stringify(tabs)}\n` +
          `separate Settings window exists: true\n`,
      );

      const sections = [
        ["general", "Mac Name"],
        ["memory", "Mac Memory"],
        ["system-disk", "Drive 1 · System Disk"],
        ["work-disk", "Drive 2 · Work Disk"],
        ["optical", "CD/DVD"],
        ["pram", "PRAM"],
        ["shared-folder", "Shared Folders"],
        ["storage", "Storage & Recovery"],
        ["display", "Display"],
        ["network", "Network"],
        ["input", "Input"],
        ["sound", "Audio"],
        ["compatibility", "ROM & Compatibility"],
        ["advanced", "Advanced"],
        ["guest-services", "Guest Services"],
        ["unclassic", "UnClassic"],
        ["automation", "Automation (MCP)"],
      ] as const;
      for (const [index, [key, title]] of sections.entries()) {
        // Each section click re-renders the pane, so query the next tab fresh (#2559).
        await freshClick(`.console-settings__tab[data-section="${key}"]`, {
          timeout: 10_000,
          timeoutMsg: `Mac Settings has no "${title}" section -- the tour would omit it silently`,
        });
        await browser.waitUntil(
          async () => (await $(".console-settings__body").getHTML()).length > 200,
          { timeout: 10_000, timeoutMsg: `Settings section "${key}" never rendered` },
        );
        // Long editors deliberately scroll vertically, but never sideways.
        // Preserve diagnostics for a failed page rather than losing the exact
        // WebKit sizing failure when the isolated app is reaped.
        const overflow = await browser.execute(() => {
          const body = document.querySelector<HTMLElement>('.console-settings__body')!;
          const bounds = body.getBoundingClientRect();
          return { pixels: body.scrollWidth - body.clientWidth, bodyWidth: body.clientWidth,
            offenders: Array.from(body.querySelectorAll<HTMLElement>('*')).filter(el =>
              el.getBoundingClientRect().right > bounds.right + 1 || el.scrollWidth > el.clientWidth + 1)
              .slice(0, 40).map(el => { const style = getComputedStyle(el); const rect = el.getBoundingClientRect();
                return { tag: el.tagName, id: el.id, class: el.className, width: rect.width,
                  right: rect.right, scroll: el.scrollWidth, client: el.clientWidth,
                  minWidth: style.minWidth, boxSizing: style.boxSizing, padding: style.padding }; }) };
        });
        if (overflow.pixels > 1) {
          fs.writeFileSync(path.join(artifacts, `overflow-${key}.json`), JSON.stringify(overflow, null, 2));
          await shoot(`failure-${key}`, `Diagnostic only: horizontal overflow in ${title}`);
        }
        expect(overflow.pixels).toBeLessThanOrEqual(1);
        await shoot(`07-${String(index + 1).padStart(2, "0")}-settings-${key}`, `Settings → ${title}`);
        if (key === "guest-services") {
          await expect($('.guest-services [role="status"]')).toHaveText("Off");
          expect(await $('[data-action="guest-disk-access"]').isExisting()).toBe(false);
        }
        if (key === "unclassic") {
          await expect($(".unclassic-page")).toExist();
        }
        if (key === "automation") {
          await expect($("#setting-allow-mcp-automation")).toExist();
        }
        if (key === "display") {
          await freshClick('#settings-help-graphics-adapters');
          await waitShown("#settings-help-modal");
          await expect($('#settings-help-modal')).toHaveText(expect.stringContaining("Graphics adapters"));
          await shoot("07-display-context-help", "Contextual help opens separately from the editor");
          await browser.keys("Escape");
          await browser.waitUntil(async () => !(await $('#settings-help-modal').isExisting()));
          expect(await browser.execute(() => document.activeElement?.id)).toBe("settings-help-graphics-adapters");
        }
      }

      // Check every editor at the actual minimum width as well as its default.
      await resize(700, 460);
      for (const [key] of sections) {
        await freshClick(`.console-settings__tab[data-section="${key}"]`);
        const pixels = await browser.execute(() => {
          const body = document.querySelector('.console-settings__body')!;
          return body.scrollWidth - body.clientWidth;
        });
        if (pixels > 1) await shoot(`failure-minimum-${key}`, `Diagnostic only: minimum-width overflow in ${key}`);
        expect(pixels).toBeLessThanOrEqual(1);
      }

      // A compact window needs two independent scrollers. The storage poll must
      // actually replace the DOM before retained positions count as a regression check.
      await resize(700, 460);
      await freshClick('.console-settings__tab[data-section="system-disk"]');
      const scrollBefore = await browser.execute(() => {
        const pane = document.querySelector<HTMLElement>('.console-settings__pane')!;
        const nav = document.querySelector<HTMLElement>('.console-settings__nav')!;
        pane.scrollTop = 180; nav.scrollTop = nav.scrollHeight;
        (window as unknown as { tourSettingsPane: HTMLElement }).tourSettingsPane = pane;
        return { pane: pane.scrollTop, nav: nav.scrollTop };
      });
      expect(scrollBefore.pane).toBeGreaterThan(0);
      expect(scrollBefore.nav).toBeGreaterThan(0);
      await browser.waitUntil(async () => browser.execute(() =>
        (window as unknown as { tourSettingsPane: HTMLElement }).tourSettingsPane !== document.querySelector('.console-settings__pane')),
        { timeout: 10_000, timeoutMsg: "Storage poll never rebuilt the Settings pane" });
      const scrollAfter = await browser.execute(() => ({
        pane: document.querySelector('.console-settings__pane')!.scrollTop,
        nav: document.querySelector('.console-settings__nav')!.scrollTop,
      }));
      expect(scrollAfter).toEqual(scrollBefore);
      await shoot("07b-settings-compact-scroll", "Storage refresh preserves both scrollers at the Settings minimum");
      await freshClick('.console-settings__tab[data-section="general"]');
      expect(await browser.execute(() => document.querySelector('.console-settings__pane')!.scrollTop)).toBe(0);
      await resize(780, 700);

      // ---- App Settings ----------------------------------------------------
      // Expert mode and the emulator engine are app-global, and both were previously
      // homeless: expert mode lived inside one Mac's Settings while applying to every
      // Mac, and the engine path was reachable only from an error banner. Advanced now
      // carries a link to where they actually live, which is also how the tour reaches it --
      // the menu bar is native and WebDriver cannot drive it.
      await freshClick('.console-settings__tab[data-section="advanced"]', { what: "Advanced settings tab" });
      await browser.waitUntil(
        async () => (await $(".console-settings__body").getHTML()).length > 200,
        { timeout: 10_000, timeoutMsg: "Advanced never re-rendered before opening App Settings" },
      );
      await freshClick('[data-action="open-app-settings"]', {
        timeout: 10_000,
        timeoutMsg: "Advanced does not point at App Settings, so expert mode has no findable home",
      });
      await browser.waitUntil(async () => (await browser.getWindowHandles()).length >= 3, {
        timeout: 20_000,
        timeoutMsg: "App Settings did not open its own window",
      });
      await switchToSurface(".app-settings-shell", "App Settings");
      await waitShown(".app-settings-shell", 20_000);
      // Asserted before it is photographed: a blank capture must fail the run, not pose as
      // evidence. Check the complete ordered list of app-global settings.
      await $("#app-setting-expert-mode").waitForExist({ timeout: 10_000 });
      const appSettingsHeadings = await browser.execute(() =>
        Array.from(document.querySelectorAll(".app-settings-shell h3"))
          .map((h) => h.textContent?.trim() || ""),
      );
      expect(appSettingsHeadings).toEqual([
        "UnClassic Linux Runtime",
        "Automation (MCP)",
        "Host Web Service",
        "Hybrid Applications",
        "Emulator engine",
        "Expert mode",
        "Where your Macs are kept",
        "Downloaded software",
      ]);
      await shoot("07-09-app-settings", "SheepStation → Settings (app-global, reached from Advanced)");
      await switchToSurface(`.vm-row[data-id="${vmId}"]`, "the populated Library");

      // ---- Developer tools, off by default --------------------------------
      // Both reviewers reached the developer surfaces and neither could use them; one read the
      // empty Inspector as the app being broken. They are hidden until asked for.
      const inspectorHiddenByDefault = !(await $('[data-action="open-inspector"]').isExisting());
      fs.writeFileSync(
        path.join(artifacts, "developer-tools.txt"),
        `Inspector offered in the actions menu by default: ${!inspectorHiddenByDefault}\n`,
      );
      expect(inspectorHiddenByDefault).toBe(true);
      // #2207: the host-wide Runs window is a developer surface too.
      expect(await $('[data-action="open-runs"]').isExisting()).toBe(false);
      await browser.keys("Escape");
      await browser.pause(200);

      // ---- Inspector window ----------------------------------------------
      // The Inspector is a separate window with its own copy of module state and, until this
      // tour, no automated coverage of any kind — nothing else in the suite ever opens it. It is
      // reached from the per-Mac actions menu.
      // Turn developer tools on through the real control, then confirm the surfaces appear. This
      // is also the only assertion that the setting reaches a window that did not set it.
      const devSettingsId = (await (await $(".vm-row")).getAttribute("data-id")) ?? "mac";
      await switchToSurface(".console-settings__shell", `${devSettingsId} settings`);
      await freshClick('.console-settings__tab[data-section="advanced"]');
      // Diagnostics must be absent from this Mac's sections while expert mode is off.
      expect(await $('.console-settings__tab[data-section="debug"]').isExisting()).toBe(false);

      // Expert mode is app-global and now lives in App Settings, not in this per-Mac window.
      // Driving it from there is also the strongest version of the assertion below: the
      // Mac Settings and Library windows did not set it and must still hear about it.
      await switchToSurface(".app-settings-shell", "App Settings");
      await waitShown("#app-setting-expert-mode", 10_000);
      // Set the value and dispatch change explicitly: selectByAttribute does not fire one in this
      // WebKit/Tauri stack, which is why the rest of the suite drives selects this way too.
      await browser.execute(() => {
        const select = document.querySelector<HTMLSelectElement>("#app-setting-expert-mode");
        if (!select) throw new Error("expert mode control is absent");
        select.value = "on";
        select.dispatchEvent(new Event("change", { bubbles: true }));
      });
      await switchToSurface(".console-settings__shell", `${devSettingsId} settings`);
      await browser.waitUntil(
        async () => await $('.console-settings__tab[data-section="debug"]').isExisting(),
        { timeout: 10_000, timeoutMsg: "Diagnostics did not appear after enabling expert mode" },
      );
      await shoot("09-settings-advanced-expert-mode", "Advanced with expert mode enabled");
      await freshClick('.configuration-content--advanced details > summary');
      await expect($('#setting-ignoreillegal')).toBeDisplayed();
      expect(await browser.execute(() => {
        const body = document.querySelector('.console-settings__body')!;
        return body.scrollWidth - body.clientWidth;
      })).toBeLessThanOrEqual(1);
      await shoot("09a-advanced-expert-controls", "Expanded expert controls remain contained in the editor");
      if (fixtureState === "populated") {
        await expect($(".configuration-content--advanced")).toHaveText(expect.stringContaining(
          "Host serial port mapping is unavailable with the Mac OS 9.2.2 ROM",
        ));
        expect(await $("#setting-seriala").isExisting()).toBe(false);
        expect(await $("#setting-ignoresegv").isExisting()).toBe(false);
        expect(await $("#setting-jit68k").isExisting()).toBe(false);
        const readPrefs = () => fs.readFileSync(path.join(library, vmId, "prefs"), "utf8").split("\n");
        const hiddenPrefs = ["seriala /dev/synthetic-tour-serial", "ignoresegv true", "jit68k true"];
        expect(readPrefs()).toEqual(expect.arrayContaining(["hardcursor true", ...hiddenPrefs]));
        // Saving a remaining control must preserve the values whose inputs are absent.
        await browser.execute(() => {
          const cursor = document.querySelector<HTMLSelectElement>("#setting-hardcursor")!;
          cursor.value = "false";
          cursor.dispatchEvent(new Event("change", { bubbles: true }));
        });
        await browser.waitUntil(() => readPrefs().includes("hardcursor false"), {
          timeout: 10_000, timeoutMsg: "Hardware Cursor setting did not save",
        });
        await browser.waitUntil(async () => !(await $("#setting-hardcursor").isDisplayed()), {
          timeout: 10_000, timeoutMsg: "Advanced did not refresh after the settings change",
        });
        expect(await $("#setting-seriala").isExisting()).toBe(false);
        expect(readPrefs()).toEqual(expect.arrayContaining(hiddenPrefs));
      }
      await freshClick('.console-settings__tab[data-section="debug"]');
      await browser.waitUntil(
        async () => (await $(".console-settings__body").getText()).includes("Diagnostic"),
        { timeout: 10_000, timeoutMsg: "Diagnostics appeared in navigation but never rendered" },
      );
      await shoot("09b-settings-debug", "Settings → Diagnostics (expert mode enabled)");
      await switchToSurface(`.vm-row[data-id="${vmId}"]`, "the populated Library");

      const actionsForInspector = await $('button[data-action="vm-actions"]');
      if (await actionsForInspector.isDisplayed()) {
        await freshClick('button[data-action="vm-actions"]', { what: "per-Mac Actions button" });
        await browser.pause(300);
        const inspectorItem = await $('[data-action="open-inspector"]');
        // The Library did not set the value; it must have heard about it.
        expect(await inspectorItem.isExisting()).toBe(true);
        if (await inspectorItem.isExisting()) {
          await freshClick('[data-action="open-inspector"]', { what: "Open Inspector menu item" });
          await browser.waitUntil(
            async () => (await browser.getWindowHandles()).length >= 2,
            { timeout: 20_000, timeoutMsg: "Inspector did not open its window" },
          );
          await switchToSurface(".inspector-window", "Inspector");
          // Assert it actually rendered. A window that opened and threw would otherwise be
          // photographed blank and counted as a pass.
          await browser.waitUntil(
            async () => (await $("body").getHTML()).length > 2000,
            { timeout: 20_000, timeoutMsg: "The Inspector window opened but never rendered" },
          );
          await $(".inspector-toolbar, #insp-tabs, .inspector-tabs").waitForExist({
            timeout: 10_000,
            timeoutMsg: "The Inspector rendered without its toolbar",
          });
          // Navigation must not push session actions past the window edge.
          expect(await browser.execute(() =>
            [".inspector-toolbar__tabs", "#inspector-load-session", "#inspector-record-btn"]
              .every(selector => {
                const rect = document.querySelector(selector)!.getBoundingClientRect();
                return rect.left >= 0 && rect.right <= window.innerWidth;
              }),
          )).toBe(true);
          for (const panel of ["overview", "timeline", "log", "registers", "memory", "hotblocks", "analysis", "compare", "debug"]) {
            await freshClick(`.inspector-toolbar__tab[data-panel="${panel}"]`);
            expect(await $(`#panel-${panel}`).isDisplayed()).toBe(true);
          }
          await freshClick('.inspector-toolbar__tab[data-panel="overview"]');
          await shoot("08-inspector", "Inspector window (own window, own module state)");
          await switchToSurface(`.vm-row[data-id="${vmId}"]`, "the populated Library");
        } else {
          await browser.keys("Escape");
        }
      }

      // ---- Runs window (#2207) --------------------------------------------
      // Host-wide emulator runs from `sheep runs --json`, offered in the Library footer only
      // with developer tools on. Asserted end to end: the button appears, the window opens and
      // renders, and the backend call SUCCEEDS ("Updated ..."), not merely that a shell drew.
      await $('button[data-action="open-runs"]').waitForExist({ timeout: 10_000, timeoutMsg: "Runs did not appear with developer tools on" });
      const handlesBeforeRuns = (await browser.getWindowHandles()).length;
      await freshClick('button[data-action="open-runs"]', { what: "Runs button" });
      await browser.waitUntil(
        async () => (await browser.getWindowHandles()).length > handlesBeforeRuns,
        { timeout: 20_000, timeoutMsg: "Runs did not open its window" },
      );
      await switchToSurface(".runs-window", "Runs");
      try {
        await browser.waitUntil(
          async () => /^Updated /.test(await $("#runs-status").getText()),
          { timeout: 30_000 },
        );
      } catch {
        // The status line carries the backend's own error; without it this failure says nothing.
        await shoot("08b-runs-failed", "Runs window that did not load");
        throw new Error(`The Runs window never loaded the board (sheep runs --json): ` +
          `${await freshText("#runs-status")}`);
      }
      await $(".runs-section").waitForExist({ timeout: 10_000 });
      await shoot("08b-runs", "Runs window (host-wide emulator runs, developer tools)");
      await switchToSurface(`.vm-row[data-id="${vmId}"]`, "the populated Library");
    }

    // ---- Stopped Mac Library detail & independent Settings tour ----------
    // Under Native SDL3 Console (#3815), a stopped Mac is managed from the
    // Library detail pane and its independent per-Mac Settings window rather
    // than a separate Console WebView. Keep this assets-free tour exercising
    // the stopped Mac's Library actions, compact containment, and independent
    // Settings round-trip.
    if (hasVms) {
      const targetVmId = await (await $(".vm-row")).getAttribute("data-id");
      await waitShown(`.vm-row[data-id="${targetVmId}"]`, 20_000);
      await freshClick(`.vm-row[data-id="${targetVmId}"]`);
      await waitShown(".detail-header", 10_000);
      await expect($(`.vm-row[data-id="${targetVmId}"] .vm-row__state`)).toHaveText("Stopped");
      expect(await $(`.detail-header [data-action="launch"][data-id="${targetVmId}"]`).isDisplayed()).toBe(true);
      expect(await $(`.detail-header [data-action="settings"][data-id="${targetVmId}"]`).isDisplayed()).toBe(true);
      await shoot("10-library-stopped-detail", "Stopped Mac selected in Library detail pane");

      await freshClick(`button[data-action="vm-actions"][data-id="${targetVmId}"]`, { what: "Library Actions menu" });
      await waitShown("#context-menu", 10_000);
      const expandedWhileOpen = await freshAttr(`button[data-action="vm-actions"][data-id="${targetVmId}"]`, "aria-expanded");
      await shoot("10b-library-actions-menu", "Actions menu opened from the Library");
      await browser.keys("Escape");
      await browser.pause(200);
      const afterClose = await browser.execute(() => {
        const el = document.activeElement as HTMLElement | null;
        return el?.dataset?.action ?? el?.tagName ?? "none";
      });
      const expandedAfterClose = await freshAttr(`button[data-action="vm-actions"][data-id="${targetVmId}"]`, "aria-expanded");
      fs.writeFileSync(
        path.join(artifacts, "device-menu.txt"),
        `library actions menu opens: true\naria-expanded open/closed: ${expandedWhileOpen}/${expandedAfterClose}\nfocus after Escape: ${afterClose}\n`,
      );
      expect(expandedWhileOpen).toBe("true");
      expect(expandedAfterClose).toBe("false");
      expect(afterClose).toBe("vm-actions");

      await resize(680, 520);
      await assertContained(".cc-master-detail");
      await shoot("12-library-680", "Compact Library master-detail layout");
      const libraryBefore = await browser.execute(() => {
        const r = document.querySelector(".cc-master-detail")!.getBoundingClientRect();
        return { width: r.width, height: r.height };
      });
      await freshClick(`.detail-header [data-action="settings"][data-id="${targetVmId}"]`);
      await focusMacSettings(targetVmId);
      await freshClick('.console-settings__tab[data-section="optical"]');
      await waitShown(".configuration-content--optical");
      await expect($(".configuration-content--optical")).toHaveText(expect.stringContaining("No disc inserted"));
      await freshClick('.console-settings__tab[data-section="general"]');
      await resize(700, 520);
      await assertContained(".configuration-window");
      await assertContained(".console-settings__pane");
      await shoot("13-independent-settings", "Item/value navigation beside a single settings editor");
      await browser.tauri.switchWindow("main");
      const libraryAfter = await browser.execute(() => {
        const r = document.querySelector(".cc-master-detail")!.getBoundingClientRect();
        return { width: r.width, height: r.height };
      });
      expect(libraryAfter).toEqual(libraryBefore);
    }

    // ---- Contact sheet ---------------------------------------------------
    fs.writeFileSync(path.join(artifacts, "INDEX.md"), contactSheet(hasVms, captured));

      // Fail closed. A tour that captured nothing must not report success.
      expect(captured.length).toBeGreaterThan(2);
    } catch (error) {
      throwIfDesktopLocked("tour");
      throw error;
    }
  });
});
