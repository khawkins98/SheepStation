import { describe, expect, it } from "vitest";
import mainTs from "../main.ts?raw";
import libraryActionsTs from "../library/library-actions.ts?raw";
import {
  OFFER_ANSWER_COMMAND,
  offerCopy,
  offerDayPhrase,
  renderOfferActions,
  runSoftwareUpdateOffers,
  type OfferAnswer,
  type ScheduleOffer,
} from "./software-update-offer.ts";

const MY_MAC: ScheduleOffer = { id: "my-mac-7200dd68", name: "My Mac", days: ["Tue"], from: "19:15" };

/** A fake backend with the real contract: Don't Ask Again and Turn Off persist, Not Now does not. */
function fakeBackend(macs: ScheduleOffer[]) {
  const persisted = new Map<string, string>();
  const deferredThisLaunch = new Set<string>();
  const calls: Array<[string, string]> = [];
  return {
    calls,
    persisted,
    offers: () => macs.filter((m) => !persisted.has(m.id) && !deferredThisLaunch.has(m.id)),
    relaunch: () => deferredThisLaunch.clear(),
    invoke: async (command: string, args: Record<string, unknown>) => {
      const id = String(args.id);
      calls.push([command, id]);
      if (command === "apply_software_update_offer") persisted.set(id, "disabled");
      else if (command === "decline_software_update_offer") persisted.set(id, "declined");
      else if (command === "defer_software_update_offer") deferredThisLaunch.add(id);
      else throw new Error(`unexpected ${command}`);
    },
  };
}

function deps(backend: ReturnType<typeof fakeBackend>, answer: OfferAnswer, notes: string[] = []) {
  let asked = 0;
  return {
    asked: () => asked,
    ask: async () => { asked++; return answer; },
    invoke: backend.invoke,
    notify: (m: string) => { notes.push(m); },
  };
}

describe("existing-Mac Software Update offer (#3013 part 3)", () => {
  it("names the Mac, the day and the time, and where to turn it back on, in plain words", () => {
    const { title, body } = offerCopy(MY_MAC);
    expect(title).toBe("Turn off the weekly Software Update check?");
    expect(body).toContain("“My Mac”");
    expect(body).toContain("every Tuesday from 19:15");
    expect(body).toContain("Control Panels &gt; Software Update");
    expect(body).toContain("may stay on after you choose Shut Down");
    // No raw paths, pids, ids or file names in the copy.
    const text = body.replace(/<[^>]+>/g, "");
    expect(text).not.toMatch(/\/|\.dsk|\.sheepvm|\bpid\b|my-mac-7200dd68|scpp|0x/i);
    expect(offerDayPhrase(["Tue", "Sat"])).toBe("Tuesday and Saturday");
  });

  it("escapes the Mac's name", () => {
    expect(offerCopy({ ...MY_MAC, name: "<b>x</b>" }).body).toContain("&lt;b&gt;x&lt;/b&gt;");
  });

  it("offers exactly three answers, with Turn Off as the default", () => {
    const html = renderOfferActions();
    expect([...html.matchAll(/data-modal="([^"]+)"/g)].map((m) => m[1])).toEqual(["never", "not-now", "turn-off"]);
    expect(html).toMatch(/btn-primary" data-modal="turn-off">Turn Off</);
    expect(OFFER_ANSWER_COMMAND).toEqual({
      "turn-off": "apply_software_update_offer",
      "not-now": "defer_software_update_offer",
      never: "decline_software_update_offer",
    });
  });

  it("skips a Mac that started while another offer was open without recording consent", async () => {
    const backend = fakeBackend([MY_MAC]);
    const d = deps(backend, "not-now");
    await runSoftwareUpdateOffers([MY_MAC, { ...MY_MAC, id: "busy" }], {
      ...d, canAsk: () => d.asked() === 0,
    });
    expect(d.asked()).toBe(1);
    expect(backend.calls).toEqual([["defer_software_update_offer", MY_MAC.id]]);
  });

  it("Turn Off applies the change once and says so", async () => {
    const backend = fakeBackend([MY_MAC]);
    const notes: string[] = [];
    await runSoftwareUpdateOffers(backend.offers(), deps(backend, "turn-off", notes));
    expect(backend.calls).toEqual([["apply_software_update_offer", MY_MAC.id]]);
    expect(notes).toEqual(["The weekly Software Update check is off on “My Mac”."]);
    backend.relaunch();
    expect(backend.offers()).toEqual([]);
  });

  it("Not Now changes nothing and asks again at the next launch", async () => {
    const backend = fakeBackend([MY_MAC]);
    const d = deps(backend, "not-now");
    await runSoftwareUpdateOffers(backend.offers(), d);
    expect(backend.calls).toEqual([["defer_software_update_offer", MY_MAC.id]]);
    expect(backend.offers()).toEqual([]); // not again in this launch
    backend.relaunch();
    expect(backend.offers()).toEqual([MY_MAC]); // asked again next launch
  });

  it("Don't Ask Again is never asked again, even after a relaunch", async () => {
    const backend = fakeBackend([MY_MAC]);
    const d = deps(backend, "never");
    await runSoftwareUpdateOffers(backend.offers(), d);
    expect(backend.calls).toEqual([["decline_software_update_offer", MY_MAC.id]]);
    backend.relaunch();
    await runSoftwareUpdateOffers(backend.offers(), d);
    expect(d.asked()).toBe(1);
    expect(backend.calls.some(([c]) => c === "apply_software_update_offer")).toBe(false);
  });

  it("a refused Turn Off is reported in plain words without a path", async () => {
    const notes: string[] = [];
    await runSoftwareUpdateOffers([MY_MAC], {
      ask: async () => "turn-off",
      invoke: async () => { throw "Shut this Mac down first; its settings can be changed only while it is stopped."; },
      notify: (m) => { notes.push(m); },
    });
    expect(notes[0]).toContain("could not confirm the weekly check is off on “My Mac”");
    expect(notes[0]).toContain("Shut this Mac down first");
    const withPath: string[] = [];
    await runSoftwareUpdateOffers([MY_MAC], {
      ask: async () => "turn-off",
      invoke: async () => { throw "cannot open /Users/x/My Mac.dsk"; },
      notify: (m) => { withPath.push(m); },
    });
    expect(withPath[0]).not.toContain("/");
  });

  it("the Library asks once per window, after it renders, and closing the dialog is Not Now", () => {
    const start = libraryActionsTs.indexOf("export async function offerSoftwareUpdateChanges");
    expect(start).toBeGreaterThan(0);
    const body = libraryActionsTs.slice(start, libraryActionsTs.indexOf("\n}\n", start));
    expect(body).toContain('invoke<ScheduleOffer[]>("software_update_offers")');
    expect(body).toContain('cancelValue: "not-now"');
    expect(body).toContain("softwareUpdateOffersAsked");
    // Only the Library window asks: never the Console, Settings or the assistant.
    expect(mainTs).toMatch(/await guardLibraryCloseWhileMacsRun\(\);\s*render\(\);\s*void offerSoftwareUpdateChanges\(\);/);
  });
});
