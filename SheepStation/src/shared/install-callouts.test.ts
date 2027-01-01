import { beforeAll, describe, expect, it, vi } from "vitest";
import { installJustFinished, renderInstallCallout, type InstallCalloutInput } from "./install-callouts.ts";
import { bootMediaPrompt } from "./boot-media-prompt.ts";

beforeAll(() => {
  // The shared escaper delegates to a text node; the same stub the settings suites use.
  vi.stubGlobal("document", {
    createElement: () => {
      let text = "";
      return {
        set textContent(value: string) { text = value; },
        get innerHTML() {
          return text
            .replaceAll("&", "&amp;")
            .replaceAll("<", "&lt;")
            .replaceAll(">", "&gt;")
            .replaceAll('"', "&quot;");
        },
      };
    },
  });
});

function callout(over: Partial<InstallCalloutInput>): string {
  return renderInstallCallout({
    phase: "installed",
    vmId: "vm-1",
    running: false,
    imported: false,
    separateInstaller: true,
    ...over,
  });
}

/** The words a person reads first: the headline and the first paragraph, tags removed. */
function lead(html: string): string {
  const strong = html.match(/<strong>([\s\S]*?)<\/strong>/)?.[1] ?? "";
  const first = html.match(/<p>([\s\S]*?)<\/p>/)?.[1] ?? "";
  return `${strong} ${first}`.replace(/<[^>]*>/g, " ").replace(/\s+/g, " ");
}

/** Muted mechanism lines only. */
function details(html: string): string {
  return [...html.matchAll(/setup-callout__detail">([\s\S]*?)<\/p>/g)].map((m) => m[1]).join(" ");
}

// #2574: these describe the emulator's bookkeeping, not the user's next step. They may appear in
// the muted detail line, never in the headline or the first sentence.
const JARGON = [/standalone/i, /settled/i, /managed/i, /validat/i, /\btarget\b(?! Installation)/, /guest/i, /emulator/i];

const ALL: Array<Partial<InstallCalloutInput>> = [];
for (const phase of ["installer", "pending", "failed", "installed"]) {
  for (const running of [false, true]) {
    for (const imported of [false, true]) {
      for (const separateInstaller of [false, true]) ALL.push({ phase, running, imported, separateInstaller });
    }
  }
}

describe("Library install callouts (#2574)", () => {
  it("leads with plain words in every phase and state", () => {
    for (const input of ALL) {
      const text = lead(callout(input));
      for (const word of JARGON) expect(text, JSON.stringify(input)).not.toMatch(word);
    }
  });

  it("keeps failure details available for troubleshooting", () => {
    expect(details(callout({ phase: "failed", failureDetail: "Target validation could not start: <x>" })))
      .toContain("Target validation could not start: &lt;x&gt;");
  });

  // Keep the existing action hooks while describing completion in plain words.
  it("offers installer ejection and the existing repair actions", () => {
    const installer = callout({ phase: "installer" });
    expect(installer).toContain('data-action="mark-installed" data-id="vm-1">Eject Installer CD…</button>');
    const failed = callout({ phase: "failed" });
    expect(failed).toContain('data-action="boot-installer-again" data-id="vm-1">Boot Installer Again</button>');
    expect(failed).toContain('data-action="locate-native-installer" data-id="vm-1">Locate Installer ISO…</button>');
    expect(callout({ phase: "installed" })).toContain(">Boot Installer Again for Repair</button>");
  });

  it("offers each action only where it did before", () => {
    expect(callout({ phase: "installer", running: true })).not.toContain("<button");
    expect(callout({ phase: "pending", imported: true })).not.toContain("boot-installer-again");
    expect(callout({ phase: "pending", running: true })).not.toContain("boot-installer-again");
    expect(callout({ phase: "failed", imported: true })).not.toContain("<button");
    expect(callout({ phase: "installed", separateInstaller: false })).not.toContain("<button");
    expect(callout({ phase: "installed", running: true })).not.toContain("<button");
  });

  it("describes startup while running and leaves a next step after a cancelled start", () => {
    for (const imported of [false, true]) {
      const starting = lead(callout({ phase: "pending", running: true, imported }));
      expect(starting).toContain("Starting Mac OS…");
      expect(starting).not.toContain("Start this Mac");
      expect(lead(callout({ phase: "pending", running: false, imported }))).toContain("Start this Mac");
    }
  });

  it("gives a failed start a specific next step", () => {
    expect(lead(callout({ phase: "failed" }))).toContain("Start the installer again to repair the installation");
    expect(lead(callout({ phase: "failed", imported: true }))).toContain("Start this Mac again to try once more");
  });

  it("keeps the failure an alert and the others a status", () => {
    expect(callout({ phase: "failed" })).toContain('role="alert"');
    expect(callout({ phase: "installed" })).toContain('role="status"');
  });

  it("says nothing for a Mac with no install phase", () => {
    expect(callout({ phase: null })).toBe("");
    expect(callout({ phase: "something-new" })).toBe("");
  });
});

describe("Boot Media prompt (#2574)", () => {
  it("says what happens to the installer, not how it is attached", () => {
    const text = bootMediaPrompt(true);
    expect(text).toContain("CD drive, read-only");
    expect(text).toContain("Your file is never changed");
    expect(text).not.toMatch(/native|optical media/i);
  });

  it("says what disk to choose first, with the partition rule as detail", () => {
    const html = bootMediaPrompt(false);
    const first = html.split("<span")[0];
    expect(first).toContain("Choose a disk image that already has Mac OS 9.2.2 installed.");
    expect(first).not.toMatch(/Apple_HFS|Apple_Driver_ATA/);
    expect(html).toMatch(/<span class="media-status__detail">[^<]*Apple_HFS[^<]*Apple_Driver_ATA/);
  });
});

describe("installJustFinished", () => {
  it("reports completion once: from the change to installed until that run ends", () => {
    expect(installJustFinished("a", "installer", true)).toBe(false);
    expect(installJustFinished("a", "pending", true)).toBe(false);
    expect(installJustFinished("a", "installed", true)).toBe(true);
    expect(installJustFinished("a", "installed", true)).toBe(true);
    expect(installJustFinished("a", "installed", false)).toBe(false);
    expect(installJustFinished("a", "installed", true)).toBe(false);
  });

  it("stays quiet for a Mac that was already installed when the app opened", () => {
    expect(installJustFinished("b", "installed", true)).toBe(false);
    expect(installJustFinished("b", "installed", true)).toBe(false);
  });
  it("suppresses Apple-only completion guidance throughout companion setup", () => {
    for (const phase of ["installer", "pending", "failed", "installed"]) {
      for (const running of [true, false]) expect(callout({ phase, running, os93Setup: "checking" })).toBe("");
    }
  });

});
