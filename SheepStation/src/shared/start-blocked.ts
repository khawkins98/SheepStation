/**
 * The attributes that disable Start / New Mac and say why (#816, #2573).
 *
 * `title` always carries the reason, so the disabled button explains itself on hover and as its
 * accessible description. `aria-describedby` additionally points at the Library's launch-recovery
 * banner, which repeats the reason beside the actions that fix it (Choose SheepShaver…) -- but
 * ONLY when that banner is actually on the page. It renders only in the Library and only while
 * an error banner is set; the Console window never renders it. Before #2573 every disabled
 * Start pointed at it unconditionally, and a dangling aria-describedby is not neutral: assistive
 * technology that resolves it finds nothing and drops the description, while the title would
 * otherwise have been used.
 *
 * What this does not establish: that the banner says the same thing as `reason`. The banner
 * shows whatever error set it; the title remains the reason of record for the button.
 */
import { escapeAttr } from "./escape.ts";

export function startBlockedAttributes(reason: string | null, recoveryBannerId: string | null): string {
  if (!reason) return "";
  const describedBy = recoveryBannerId ? ` aria-describedby="${escapeAttr(recoveryBannerId)}"` : "";
  return ` disabled title="${escapeAttr(reason)}"${describedBy}`;
}
