import { beforeAll, describe, expect, it, vi } from "vitest";
import consoleControllerTs from "../sdl3-console/console-controller.ts?raw";
import {
  decisionKeyAction,
  renderConsoleCloseDecision,
  renderConsolePowerDecision,
} from "./console-decisions.ts";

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

/** Visible words only: tags and attribute values removed. */
function visibleText(html: string): string {
  return html.replace(/<[^>]*>/g, " ").replace(/\s+/g, " ");
}

describe("Console decision panels", () => {
  it("omits unavailable suspend without hiding a normal shutdown", () => {
    const close = renderConsoleCloseDecision("Setup Mac", { canSuspend: false });
    expect(close).not.toContain('data-close-decision="suspend"');
    expect(close).toContain('data-close-decision="shutdown"');
  });

  it("keeps every hook the webview specs click", () => {
    const close = renderConsoleCloseDecision("Tour Mac");
    for (const value of ["keep-running", "suspend", "shutdown", "force-stop", "cancel"]) {
      expect(close).toContain(`data-close-decision="${value}"`);
    }
    expect(close).toContain('id="console-close-title"');
    expect(close).toContain('id="console-close-description"');
    const power = renderConsolePowerDecision("Tour Mac");
    for (const value of ["restart", "shutdown", "force-stop", "cancel"]) {
      expect(power).toContain(`data-power-decision="${value}"`);
    }
    expect(power).toContain('id="console-power-title"');
    expect(power).toContain('id="console-power-description"');
  });

  it("speaks to a newcomer, not about the emulator", () => {
    for (const html of [renderConsoleCloseDecision("Tour Mac"), renderConsolePowerDecision("Tour Mac")]) {
      const text = visibleText(html);
      expect(text).not.toMatch(/\bguest\b|emulation|emulator|Classic Mac OS|Power key|terminate/i);
      // Force Stop still warns about the one thing it can cost.
      expect(text).toContain("Unsaved work on the Mac may be lost.");
    }
  });

  it("uses the same choice names as the Power menu and describes same-PID restart", () => {
    const text = visibleText(renderConsolePowerDecision("Tour Mac"));
    for (const label of ["Restart", "Shut Down", "Force Stop", "Cancel"]) expect(text).toContain(label);
    expect(text).toContain("restart in place inside this window");
    expect(text).not.toContain("reconnects");
  });

  it("offers Sleep first, or Wake while the Mac is asleep (#46)", () => {
    const awake = renderConsolePowerDecision("Tour Mac");
    expect(awake).toContain('data-power-decision="sleep"');
    expect(awake).not.toContain('data-power-decision="wake"');
    expect(awake.indexOf('data-power-decision="sleep"')).toBeLessThan(awake.indexOf('data-power-decision="restart"'));
    const asleep = renderConsolePowerDecision("Tour Mac", true, true);
    expect(asleep).toContain('data-power-decision="wake"');
    expect(asleep).not.toContain('data-power-decision="sleep"');
    for (const html of [awake, asleep]) {
      expect(visibleText(html)).not.toMatch(/\bguest\b|emulation|emulator|Classic Mac OS|Power key|terminate/i);
    }
  });

  it("omits Restart on configurations that do not support in-place restart", () => {
    const restricted = renderConsolePowerDecision("Classic Mac", false);
    expect(restricted).not.toContain('data-power-decision="restart"');
    expect(restricted).toContain('data-power-decision="shutdown"');
    expect(restricted).toContain('data-power-decision="force-stop"');
    expect(visibleText(restricted)).not.toMatch(/\bguest\b|emulation|emulator|Classic Mac OS|Power key|terminate/i);
  });

  it("escapes the Mac's name", () => {
    expect(renderConsoleCloseDecision("<b>Mac</b>")).toContain("&lt;b&gt;Mac&lt;/b&gt; is running");
  });

  it("includes Restart in the close panel only when explicitly requested", () => {
    expect(renderConsoleCloseDecision("Tour Mac")).not.toContain('data-close-decision="restart"');
    expect(renderConsoleCloseDecision("Tour Mac", { canRestart: false })).not.toContain('data-close-decision="restart"');
    const withRestart = renderConsoleCloseDecision("Tour Mac", { canRestart: true });
    expect(withRestart).toContain('data-close-decision="restart"');
    expect(visibleText(withRestart)).not.toMatch(/\bguest\b|emulation|emulator|Classic Mac OS|Power key|terminate/i);
  });
});

describe("decisionKeyAction", () => {
  it("cancels on Escape", () => {
    expect(decisionKeyAction("Escape", false, 2, 4)).toEqual({ kind: "cancel" });
  });

  it("activates the focused choice on Return, because this webview does not", () => {
    expect(decisionKeyAction("Enter", false, 1, 4)).toEqual({ kind: "activate", index: 1 });
  });

  it("never picks a choice on Return when no choice has focus", () => {
    // A lifecycle action the user did not land on must not be chosen for them.
    expect(decisionKeyAction("Enter", false, -1, 4)).toEqual({ kind: "none" });
  });

  it("wraps Tab and Shift-Tab inside the panel", () => {
    expect(decisionKeyAction("Tab", false, 3, 4)).toEqual({ kind: "focus", index: 0 });
    expect(decisionKeyAction("Tab", true, 0, 4)).toEqual({ kind: "focus", index: 3 });
    expect(decisionKeyAction("Tab", false, -1, 4)).toEqual({ kind: "focus", index: 0 });
    expect(decisionKeyAction("Tab", true, -1, 4)).toEqual({ kind: "focus", index: 3 });
  });

  it("leaves other keys and empty panels alone", () => {
    expect(decisionKeyAction("a", false, 0, 4)).toEqual({ kind: "none" });
    expect(decisionKeyAction(" ", false, 0, 4)).toEqual({ kind: "none" });
    expect(decisionKeyAction("Tab", false, -1, 0)).toEqual({ kind: "none" });
  });
});

describe("console decision modal lifecycle contract", () => {
  it("routes showConsoleDecision through openModal(customPanel: true) and FIFO-drains multi-VM close requests", () => {
    const start = consoleControllerTs.indexOf("export function showConsoleDecision<");
    const body = consoleControllerTs.slice(start, consoleControllerTs.indexOf("export function showConsoleCloseDecision(", start));
    expect(body).toContain("return openModal<T>({");
    expect(body).toContain('overlayClass: "console-close-overlay"');
    expect(body).toContain("customPanel: true");
    expect(body).not.toContain('document.addEventListener("keydown"');

    const closeStart = consoleControllerTs.indexOf("export async function handleSdl3CloseRequested(");
    const closeBody = consoleControllerTs.slice(closeStart, consoleControllerTs.indexOf("export async function syncSdl3ChromeForVm(", closeStart));
    expect(closeBody).toContain("store.sdl3CloseQueue.push(vmId)");
    expect(closeBody).toContain("while (store.sdl3CloseQueue.length > 0)");
    expect(closeBody).toContain("store.sdl3ClosePendingVms.delete(nextVmId)");
  });
});
