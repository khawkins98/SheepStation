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
    expect(html).toContain("12 GiB");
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
    expect(formatCacheSize(710_955_555)).toBe("678 MiB");
    expect(formatCacheSize(512)).toBe("512 bytes");
    expect(formatCacheSize(1536)).toBe("1.5 KiB");
    expect(formatCacheSize(5 * 1024 * 1024)).toBe("5.0 MiB");
    expect(formatCacheSize(12_884_901_888)).toBe("12 GiB");
  });
});

describe("UnClassic Linux Runtime settings section", () => {
  const baseStatus = {
    available: false,
    managedInstalled: false,
    installerAvailable: true,
    version: "0.2.0",
    license: "GPL-2.0-or-later",
    licenseUrl: "https://www.gnu.org/licenses/old-licenses/gpl-2.0.html",
    sourceUrl: "https://github.com/khawkins98/SheepStation",
    installerBytes: 512 * 1024 * 1024,
    path: "/Users/demo/Library/Application Support/SheepStation/tools/unclassic",
    backendKrunAvailable: false,
  };

  it("is invisible when null or unsupported", () => {
    expect(renderAppSettings(context())).not.toMatch(/unclassic/i);
    expect(renderAppSettings(context({
      unclassic: {
        status: {
          available: false,
          managedInstalled: false,
          installerAvailable: false,
          version: "",
          license: "",
          licenseUrl: "",
          sourceUrl: "",
          installerBytes: 0,
          path: null,
        },
        pending: null,
        error: null,
      },
    }))).not.toMatch(/unclassic/i);
  });

  it("offers Install Linux Runtime before Emulator engine with size and HTTPS GPL links", () => {
    const html = renderAppSettings(context({
      unclassic: { status: baseStatus, pending: null, error: null },
    }));
    expect(html).toContain("UnClassic Linux Runtime");
    expect(html).toContain("Not installed");
    expect(html).toContain("Install Linux Runtime");
    expect(html).toContain('data-unclassic="install"');
    expect(html).toContain("512 MiB download");
    expect(html).toContain("GPL-2.0-or-later License");
    expect(html).toContain("Runtime Source");
    expect(html.indexOf("UnClassic Linux Runtime")).toBeLessThan(html.indexOf("Emulator engine"));
  });

  it("shows pending state while installing", () => {
    const html = renderAppSettings(context({
      unclassic: { status: baseStatus, pending: "install", error: null },
    }));
    expect(html).toContain("Installing…");
    expect(html).toContain("Installing Linux Runtime…");
    expect(html).toMatch(/data-unclassic="install"\s+aria-disabled="true"/);
  });

  it("shows Installed badge, optional libkrun indicator, and Remove button when managed", () => {
    const html = renderAppSettings(context({
      unclassic: {
        status: { ...baseStatus, available: true, managedInstalled: true, backendKrunAvailable: true },
        pending: null,
        error: null,
      },
    }));
    expect(html).toContain("Installed");
    expect(html).toContain("libkrun 3D backend staged");
    expect(html).toContain("Remove Linux Runtime…");
    expect(html).toContain('data-unclassic="remove"');
    expect(html).not.toContain('data-unclassic="install"');
  });

  it("truncates long paths cleanly while preserving escaped full tooltip", () => {
    const path = '/Users/demo/Library/Application Support/SheepStation/"Example"/tools/unclassic';
    const html = renderAppSettings(context({
      unclassic: { status: { ...baseStatus, path }, pending: null, error: null },
    }));
    expect(html).toContain('title="/Users/demo/Library/Application Support/SheepStation/&quot;Example&quot;/tools/unclassic"');
    expect(html).toContain('>…/&quot;Example&quot;/tools/unclassic</span>');
  });

  it("drops unsafe non-https URLs and renders error callout with Check Again", () => {
    const html = renderAppSettings(context({
      unclassic: {
        status: { ...baseStatus, licenseUrl: "javascript:alert(1)", sourceUrl: "http://insecure.example" },
        pending: null,
        error: "Download <failed>",
      },
    }));
    expect(html).not.toContain("javascript:");
    expect(html).not.toContain("http://insecure.example");
    expect(html).toContain("Download &lt;failed&gt;");
    expect(html).toContain('data-unclassic="status"');
    expect(html).toContain("Check Again");
  });
});
