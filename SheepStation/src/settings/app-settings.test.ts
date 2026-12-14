import { beforeAll, describe, expect, it, vi } from "vitest";
import { engineBadge, formatCacheSize, offersBuiltInEngine, renderAppSettings, type AppSettingsContext } from "./app-settings.ts";

beforeAll(() => {
  // Same one DOM contract the sections suite stubs: the shared escaper delegates to a text node.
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

function context(over: Partial<AppSettingsContext> = {}): AppSettingsContext {
  return {
    unclassic: { status: null, pending: null, error: null },
    engine: { found: true, path: "/opt/homebrew/bin/SheepShaver", detail: "SheepShaver is ready." },
    library: { path: "/Users/x/Library/Application Support/SheepStation/VMs", exists: true },
    expertMode: false,
    quarantineDetected: false,
    stagedCache: { path: "/tmp/staged", exists: true, entries: 0, bytes: 0, inUse: 0 },
    clearingCache: false,
    ...over,
  };
}

describe("App Settings", () => {
  it("shows the engine path with no error present", () => {
    // The whole point: this was previously reachable only from an error banner, so it could
    // not be inspected while the app was working. See the IA spec, section 3.1.
    const html = renderAppSettings(context());
    expect(html).toContain("/opt/homebrew/bin/SheepShaver");
    expect(html).toContain("Ready");
    expect(html).toContain('data-action="choose-emulator"');
  });

  // #2573: the engine path is a read-only fact, not a field. A <label> with no control tells
  // assistive technology a form field exists when there is none.
  it("never renders a label element that labels nothing", () => {
    const html = renderAppSettings(context());
    expect(html).toContain('<span class="form-label">SheepShaver</span>');
    for (const label of html.match(/<label\b[^>]*>/g) ?? []) expect(label).toMatch(/\bfor="/);
  });

  it("says so plainly when the engine is missing", () => {
    const html = renderAppSettings(context({
      engine: { found: false, path: "", detail: "Could not find SheepShaver." },
    }));
    expect(html).toContain("Not found");
    expect(html).toContain("Missing");
    expect(html).toContain("Could not find SheepShaver.");
  });

  it("labels the engine inside the app as built in (#2529)", () => {
    const html = renderAppSettings(context({
      engine: {
        found: true,
        path: "/Applications/SheepStation.app/Contents/MacOS/SheepShaver",
        detail: "Using the SheepShaver engine built into SheepStation.",
        source: "bundled",
        bundledAvailable: true,
      },
    }));
    expect(html).toContain("Built in");
    expect(html).toContain("SheepStation includes it");
    // Already on the built-in engine: nothing to go back to.
    expect(html).not.toContain('data-action="use-bundled-emulator"');
    // The override stays available, per the maintainer decision on #2529.
    expect(html).toContain('data-action="choose-emulator"');
  });

  it("offers the built-in engine back only after the user chose another", () => {
    const chosen = {
      found: true,
      path: "/Users/x/NewSheep/SheepShaver/src/Unix/SheepShaver",
      detail: "Using the SheepShaver you chose instead of the built-in engine.",
      source: "chosen",
      bundledAvailable: true,
    };
    expect(offersBuiltInEngine(chosen)).toBe(true);
    expect(renderAppSettings(context({ engine: chosen })))
      .toContain('data-action="use-bundled-emulator"');

    // A development build carries no engine, so forgetting the choice could strand the app.
    expect(offersBuiltInEngine({ ...chosen, bundledAvailable: false })).toBe(false);
    // $NS_SLOT_BINARY would still win, so the button would do nothing.
    expect(offersBuiltInEngine({ ...chosen, source: "environment" })).toBe(false);
    expect(offersBuiltInEngine(null)).toBe(false);
    expect(offersBuiltInEngine({ found: false, path: "", detail: "", bundledAvailable: true }))
      .toBe(false);
  });

  it("warns about an engine that is not a SheepStation build, without hiding the controls", () => {
    const warning = "This SheepShaver is not a recognisable SheepStation build.";
    const html = renderAppSettings(context({
      engine: {
        found: true,
        path: "/opt/homebrew/bin/SheepShaver",
        detail: "SheepShaver is ready.",
        source: "discovered",
        identified: false,
        warning,
      },
    }));
    expect(html).toContain(warning);
    expect(html).toContain("data-engine-warning");
    expect(html).toContain("Unverified");
    expect(html).not.toContain(">Ready<");
    // Warn, never refuse (#2529): choosing another engine stays available.
    expect(html).toContain('data-action="choose-emulator"');
  });

  it("shows no warning for an identified engine", () => {
    const html = renderAppSettings(context({
      engine: {
        found: true, path: "/x/SheepShaver", detail: "", source: "bundled",
        identified: true, warning: null,
      },
    }));
    expect(html).not.toContain("data-engine-warning");
    expect(html).toContain("Built in");
  });

  it("keeps the badge plain for engines that are not built in", () => {
    expect(engineBadge(null)).toBe("Missing");
    expect(engineBadge({ found: true, path: "/x", detail: "", source: "discovered" })).toBe("Ready");
    expect(engineBadge({ found: true, path: "/x", detail: "", source: "bundled" })).toBe("Built in");
  });

  it("offers Clear Quarantine only when quarantine was detected", () => {
    expect(renderAppSettings(context())).not.toContain('data-action="clear-quarantine"');
    expect(renderAppSettings(context({ quarantineDetected: true })))
      .toContain('data-action="clear-quarantine"');
  });

  it("explains quarantine in plain words, with the same sentence as the Library banner", () => {
    const html = renderAppSettings(context({ quarantineDetected: true }));
    expect(html).toContain("macOS has marked SheepShaver as downloaded from the internet");
    // The button label docs/RELEASE-CLEAN-MAC-TEST.md step 5 tells a tester to look for.
    expect(html).toContain(">Clear Quarantine</button>");
    expect(html).not.toMatch(/binary|Gatekeeper/);
  });

  it("reflects expert mode in both directions", () => {
    expect(renderAppSettings(context({ expertMode: true })))
      .toContain('<option value="on" selected>On</option>');
    expect(renderAppSettings(context({ expertMode: false })))
      .toContain('<option value="off" selected>Off (recommended)</option>');
  });

  it("says expert mode cannot repair a Mac that will not start and names what it reveals", () => {
    // The honest framing. It was the reason the old developer-tools control existed at all,
    // and it is why hiding it by default is not merely tidiness.
    const html = renderAppSettings(context());
    expect(html).toContain("cannot repair a Mac that will not");
    expect(html).toContain("Diagnostics section");
    expect(html).toContain("JIT cache");
    expect(html).toContain("Inspector");
    expect(html).toContain("Host Runs…");
  });

  it("shows the library path, and disables Show in Finder before it exists", () => {
    expect(renderAppSettings(context())).toContain("SheepStation/VMs");
    const missing = renderAppSettings(context({
      library: { path: "/nope/VMs", exists: false },
    }));
    expect(missing).toContain("does not exist yet");
    expect(missing).toMatch(/data-action="reveal-library"[^>]*disabled/);
  });

  it("reports checking rather than guessing before the reads answer", () => {
    const html = renderAppSettings(context({ engine: null, library: null }));
    expect(html).toContain("Checking…");
    expect(html).not.toContain("Not found");
  });

  it("escapes a path containing markup", () => {
    const html = renderAppSettings(context({
      engine: { found: true, path: '/tmp/<script>"x"', detail: "ok" },
    }));
    expect(html).not.toContain("<script>");
    expect(html).toContain("&lt;script&gt;");
  });
});

describe("downloaded software", () => {
  it("says how much is kept, in a size a person reads", () => {
    const html = renderAppSettings(context({
      stagedCache: { path: "/tmp/staged", exists: true, entries: 30, bytes: 12_884_901_888, inUse: 0 },
    }));
    expect(html).toContain("30 items");
    expect(html).toContain("12 GB");
  });

  it("cannot be emptied when everything in it is in use", () => {
    // A staged image can BE the disc a Mac has in its drive: runtime_optical_media points
    // straight into this directory, so deleting one would break that Mac later, as a broken
    // disc rather than as anything to do with a cache.
    const html = renderAppSettings(context({
      stagedCache: { path: "/tmp/staged", exists: true, entries: 2, bytes: 100, inUse: 2 },
    }));
    expect(html).toMatch(/data-action="clear-staged-cache"[^>]*disabled/);
  });

  it("says what will be kept, and why, before emptying", () => {
    const html = renderAppSettings(context({
      stagedCache: { path: "/tmp/staged", exists: true, entries: 5, bytes: 100, inUse: 1 },
    }));
    expect(html).toContain("1 of these is in a Mac's drive right now");
    expect(html).not.toMatch(/data-action="clear-staged-cache"[^>]*disabled/);
  });

  it("offers nothing to empty when nothing is kept", () => {
    const html = renderAppSettings(context({
      stagedCache: { path: "/tmp/staged", exists: true, entries: 0, bytes: 0, inUse: 0 },
    }));
    expect(html).toContain("Nothing kept yet");
    expect(html).toMatch(/data-action="clear-staged-cache"[^>]*disabled/);
  });

  it("reports checking rather than guessing before the read answers", () => {
    expect(renderAppSettings(context({ stagedCache: null }))).toContain("Checking…");
  });

  it("says it is working while it clears", () => {
    const html = renderAppSettings(context({
      stagedCache: { path: "/tmp/staged", exists: true, entries: 5, bytes: 100, inUse: 0 },
      clearingCache: true,
    }));
    expect(html).toContain("Clearing…");
    expect(html).toMatch(/data-action="clear-staged-cache"[^>]*disabled/);
  });
});

describe("cache sizes", () => {
  it("reads like a disk size rather than a byte count", () => {
    expect(formatCacheSize(512)).toBe("512 bytes");
    expect(formatCacheSize(1536)).toBe("1.5 KB");
    expect(formatCacheSize(5 * 1024 * 1024)).toBe("5.0 MB");
    expect(formatCacheSize(12_884_901_888)).toBe("12 GB");
  });
});

describe("Unclassic workspace", () => {
  function workspace(connection: "absent" | "disabled" | "enabled", busy = false, problem: string | null = null, ready = !problem) {
    return renderAppSettings(context({ unclassic: {
      status: { connection, ready, busy, problem, path: "/shared/<disk>" },
      pending: null,
      error: null,
    } }));
  }

  it("is invisible without a provisioned companion", () => {
    expect(renderAppSettings(context())).not.toMatch(/unclassic/i);
  });

  it("offers the existing workspace before engine settings without reinstalling or starting it", () => {
    const html = workspace("absent");
    expect(html).toContain("Connect Workspace");
    expect(html).toContain("reuse the existing startup disk");
    expect(html).not.toContain("Install Unclassic");
    expect(html.indexOf("Connect Workspace")).toBeLessThan(html.indexOf("Emulator engine"));
    expect(html).toContain('data-unclassic="setup"');
    expect(html).not.toContain('data-unclassic="open"');
    expect(html).toContain("/shared/&lt;disk&gt;");
    expect(html).toContain("entire disk");
    expect(html).toContain("Software Center");
  });

  it("offers a local install only for a new workspace and describes the disk copy", () => {
    const html = renderAppSettings(context({ unclassic: {
      status: { connection: "absent", install: true, ready: true, busy: false, problem: null, path: "/demo" },
      pending: "setup", error: null,
    } }));
    expect(html).toContain("Install Unclassic");
    expect(html).toContain("private Mac startup disk");
    expect(html).toContain("preparing your disk");
    expect(html).toMatch(/data-unclassic="setup"\s+aria-disabled="true"/);
    expect(html).not.toContain("Connect Workspace");
    expect(html).not.toContain("existing startup disk");
    expect(html).not.toContain("your workspace, documents");
    expect(html).not.toContain('data-unclassic="open"');
  });

  it("blocks opening while busy and still lets the owner turn off or disconnect", () => {
    const html = workspace("enabled", true);
    expect(html).toMatch(/data-unclassic="open"\s+aria-disabled="true"/);
    expect(html).toMatch(/data-unclassic="disable"\s*>/);
    expect(html).toMatch(/data-unclassic="uninstall"\s*>/);
    expect(html).toContain("Special → Shut Down");
    expect(html).toContain("Linux Applications window");
    expect(html).toContain("Gallery → Linux Applications");
    expect(html).toContain("Linux home and Gallery are temporary");
    expect(html).toContain("including system files");
    expect(html).toContain("keep your workspace");
    expect(html).toContain("Neither frees disk space");
    expect(html).not.toContain("Workspace location and recovery");
  });

  it.each([
    [0, "5 built-in apps only"],
    [1, "Firefox and 5 built-in apps"],
    [2, "Calculator and 5 built-in apps"],
    [3, "Firefox, Calculator and 5 built-in apps"],
  ] as const)("shows Software Center selection %i for the next launch only", (featured, summary) => {
    const status = { connection: "enabled" as const, ready: true, busy: true, problem: null, path: "/demo", featured };
    const render = (error: string | null) => renderAppSettings(context({ unclassic: {
      status, pending: null, error,
    } }));
    expect(render(null)).toContain(`<strong>Next launch</strong> · ${summary}`);
    expect(render("Cannot refresh")).not.toContain("Next launch");
    expect(workspace("enabled")).not.toContain("Next launch");
  });

  it("explains how to stop a busy workspace before recovering missing components", () => {
    const html = workspace("enabled", true, "Missing components");
    expect(html).toContain("may be opening or in use");
    expect(html).toContain("Special → Shut Down in Finder before recovery");
    expect(html).toContain("Workspace location and recovery");
    expect(html).toContain("<code>/shared/&lt;disk&gt;</code>");
    expect(html).toContain("Keep the installation folder intact");
    expect(html).toContain("Check Again");
  });

  it("keeps the distinguishing path suffix visible with the full escaped location on hover", () => {
    const path = '/Users/demo/Library/Application Support/SheepStation/"Example"/Workspace/state';
    const html = renderAppSettings(context({ unclassic: {
      status: { connection: "enabled", ready: true, busy: false, problem: null, path },
      pending: null, error: null,
    } }));
    expect(html).toContain('title="/Users/demo/Library/Application Support/SheepStation/&quot;Example&quot;/Workspace/state"');
    expect(html).toContain('>…/&quot;Example&quot;/Workspace/state</span>');
  });

  it.each(["disabled", "absent"] as const)("retains Finder guidance for a busy %s workspace", (connection) => {
    const html = workspace(connection, true);
    expect(html).toContain("Gallery → Linux Applications");
    expect(html).toContain("Special → Shut Down");
    expect(html).not.toContain('data-unclassic="open"');
    expect(html).not.toContain("After connecting");
  });

  it("does not offer Finder instructions or imply personal files on a failed install", () => {
    const html = renderAppSettings(context({ unclassic: {
      status: { connection: "absent", install: true, ready: false, busy: false, problem: "Missing media", path: "/demo" },
      pending: null, error: null,
    } }));
    expect(html).toContain("Missing media");
    expect(html).toContain("Check Again");
    expect(html).not.toContain("Gallery → Linux Applications");
    expect(html).not.toContain("existing startup disk");
    expect(html).toMatch(/data-unclassic="setup"\s+aria-disabled="true"/);
  });

  it("offers only a status check for an unidentified workspace", () => {
    const html = renderAppSettings(context({ unclassic: {
      status: { connection: "unknown", ready: false, busy: null, problem: "Missing record", path: "/demo" },
      pending: null, error: null,
    } }));
    expect(html).toContain("Missing record");
    expect(html).toContain("Check Again");
    expect(html).not.toContain("Not connected");
    expect(html).not.toMatch(/data-unclassic="(setup|enable|disable|open|uninstall)"/);
  });

  it("keeps a partial workspace intact without offering to reinstall", () => {
    const html = workspace("absent", false, "Existing workspace");
    expect(html).toContain("cannot resume in an existing Workspace folder");
    expect(html).not.toContain("Install Unclassic");
    expect(html).toMatch(/data-unclassic="setup"\s+aria-disabled="true"/);
  });

  it("allows recovery when the backend reports a previous failure but is ready", () => {
    const warning = "The last session did not finish normally.";
    const enabled = workspace("enabled", false, warning, true);
    expect(enabled).toContain(warning);
    expect(enabled).toContain("Open Workspace to try again");
    expect(enabled).not.toContain("Check Again");
    expect(enabled).toMatch(/data-unclassic="open"\s*>/);
    expect(workspace("disabled", false, warning, true)).toMatch(/data-unclassic="enable"\s*>/);
    expect(workspace("absent", false, warning, true)).toMatch(/data-unclassic="setup"\s*>/);
  });

  it("never offers Open while disabled, and reports a stale marker as text", () => {
    const disabled = workspace("disabled");
    expect(disabled).toContain('data-unclassic="enable"');
    expect(disabled).not.toContain('data-unclassic="open"');
    const stale = workspace("enabled", false, "Check <marker>");
    expect(stale).toContain("Check &lt;marker&gt;");
    expect(stale).toMatch(/data-unclassic="open"\s+aria-disabled="true"/);
    expect(stale).toContain("Check Again");
    expect(stale).not.toContain("Gallery → Linux Applications");
  });
});
