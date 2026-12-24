/**
 * #3013 part 3: offer existing library Macs the Software Update schedule-off change, with consent.
 *
 * Why (technical): Mac OS 9.2.2 enables a weekly Software Update check at first boot; while its
 * background Engine runs, a confirmed Shut Down clears the dialog and the Mac keeps running. New
 * Macs from the install journey get the schedule turned off at their first stop (part 1). Macs
 * made before that, or imported, were never changed: the maintainer decided (2026-11-15) that the
 * app OFFERS them the same change at launch and applies it only on consent, with a receipt.
 * Why (plain): nobody's Mac is changed without being asked, and "Don't Ask Again" means it.
 *
 * The backend owns who is offered (`software_update_offers`: stopped, installed, Mac OS 9.2.2,
 * disk inside its own bundle, schedule read as on, no receipt, not deferred this launch) and
 * every write. This module owns the words and the order of calls, so both are testable.
 * Answers: Turn Off -> `apply_software_update_offer`; Not Now -> `defer_software_update_offer`
 * (remembered by this app process only, so the next launch asks again); Don't Ask Again ->
 * `decline_software_update_offer` (written to the Mac's bundle). Closing the dialog is Not Now:
 * the choice that changes nothing.
 * Limits: the copy names days and times as the disk's schedule records them (guest local time);
 * a slow or stalled check can delay Shut Down.
 */
// escapeAttr, not escapeHtml: it is pure (no DOM), so the copy is testable without a document,
// and it escapes & " < > -- a superset of what text content needs.
import { errorMessage } from "./command-error.ts";
import { escapeAttr as escapeText } from "./escape.ts";

export interface ScheduleOffer {
  id: string;
  name: string;
  /** Firing weekdays as the backend reports them: "Mon".."Sun". */
  days: string[];
  /** Time of day it fires from, "HH:MM" (guest local time). */
  from: string;
}

export type OfferAnswer = "turn-off" | "not-now" | "never";

const DAY_NAMES: Record<string, string> = {
  Mon: "Monday", Tue: "Tuesday", Wed: "Wednesday", Thu: "Thursday",
  Fri: "Friday", Sat: "Saturday", Sun: "Sunday",
};

/** "Tuesday", "Tuesday and Saturday", "Monday, Tuesday and Friday". */
export function offerDayPhrase(days: string[]): string {
  const names = days.map((d) => DAY_NAMES[d] ?? d);
  if (names.length <= 1) return names[0] ?? "week";
  return `${names.slice(0, -1).join(", ")} and ${names[names.length - 1]}`;
}

export function offerCopy(offer: ScheduleOffer): { title: string; body: string } {
  const name = escapeText(offer.name);
  const when = `every ${escapeText(offerDayPhrase(offer.days))} from ${escapeText(offer.from)}`;
  return {
    title: "Turn off the weekly Software Update check?",
    body: `
      <p>Mac OS on “${name}” checks for software updates ${when}. While that check is running, this Mac may stay on after you choose Shut Down.</p>
      <p>SheepStation can turn this weekly check off now, while the Mac is stopped. It changes only
        that one setting. You can turn it back on at any time in
        <strong>Control Panels &gt; Software Update</strong> inside Mac OS.</p>`,
  };
}

/** The dialog's buttons, as HTML. Turn Off is the default; nothing here is destructive. */
export function renderOfferActions(): string {
  return `
      <div class="modal-panel__actions">
        <button class="btn btn-secondary" data-modal="never">Don’t Ask Again</button>
        <button class="btn btn-secondary" data-modal="not-now">Not Now</button>
        <button class="btn btn-primary" data-modal="turn-off">Turn Off</button>
      </div>`;
}

export const OFFER_ANSWER_COMMAND: Record<OfferAnswer, string> = {
  "turn-off": "apply_software_update_offer",
  "not-now": "defer_software_update_offer",
  never: "decline_software_update_offer",
};

export interface OfferDeps {
  canAsk?(id: string): boolean;
  ask(offer: ScheduleOffer): Promise<OfferAnswer>;
  invoke(command: string, args: Record<string, unknown>): Promise<unknown>;
  notify(message: string, kind: "success" | "error" | "info"): void;
}

/** Ask about each offer in turn and send exactly one answer command per Mac. */
export async function runSoftwareUpdateOffers(
  offers: ScheduleOffer[],
  deps: OfferDeps,
): Promise<Record<string, OfferAnswer>> {
  const answers: Record<string, OfferAnswer> = {};
  for (const offer of offers) {
    if (deps.canAsk && !deps.canAsk(offer.id)) continue;
    const answer = await deps.ask(offer);
    answers[offer.id] = answer;
    try {
      await deps.invoke(OFFER_ANSWER_COMMAND[answer], { id: offer.id });
      if (answer === "turn-off") {
        deps.notify(`The weekly Software Update check is off on “${offer.name}”.`, "success");
      }
    } catch (err) {
      // The backend's refusal text is plain words (it never carries a path); fall back otherwise.
      const msg = errorMessage(err);
      const detail = msg && !msg.includes("/") ? ` ${msg}` : "";
      const what = answer === "turn-off"
        ? `SheepStation could not confirm the weekly check is off on “${offer.name}”.`
        : `SheepStation could not record your answer for “${offer.name}”.`;
      deps.notify(`${what}${detail}`, "error");
    }
  }
  return answers;
}
