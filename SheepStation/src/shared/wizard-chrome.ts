/**
 * The New Mac wizard's chrome: the step indicator and the bottom button bar (#2590 follow-up).
 *
 * Both follow the macOS assistant pattern (HIG: "Sheets", "Buttons" -> default button placement):
 *
 * - **Button bar.** Cancel sits alone at the leading edge; Back and the step's primary action are
 *   grouped at the trailing edge with the primary (default) button rightmost. The three used to be
 *   spread across the bar with `space-between`, which put Back in the middle, a long way from the
 *   button it pairs with. Back is omitted, not disabled, on the first step: a disabled Back is a
 *   control that can never do anything there. Every step renders through this one helper so the
 *   placement cannot drift between steps again.
 *
 * - **Step indicator.** Completed steps are real buttons (`data-action="wizard-goto"`) that go
 *   back to that step; the current step carries `aria-current="step"`; future steps are plain text
 *   and are NOT focusable or clickable, because jumping forward would skip the checks each step's
 *   Next button gates on (installer verdict, ROM choice). While the wizard is busy creating a Mac
 *   the completed-step buttons are disabled for the same reason Back is.
 *
 * What this module does NOT establish: that `wizard-goto` is safe for any index. The caller's
 * handler must still refuse a target that is not strictly behind the current step.
 */

export interface WizardStepLabel {
  /** Display label, matching the step's own heading. */
  label: string;
  /** The wizardStep value this indicator stands for (Mac OS 9.2.2 skips index 1, the ROM step). */
  index: number;
}

export function renderWizardProgress(steps: WizardStepLabel[], current: number, busy: boolean): string {
  return steps
    .map(({ label, index }, i) => {
      const number = i + 1;
      if (index < current) {
        return `
    <li class="wizard-step-indicator done">
      <button type="button" class="wizard-step-link" data-action="wizard-goto" data-step="${index}"${busy ? " disabled" : ""}>
        <span class="step-num" aria-hidden="true">✓</span>
        <span class="step-label">${label}</span><span class="ss-sr-only">, step ${number}, completed. Go back to this step.</span>
      </button>
    </li>`;
      }
      if (index === current) {
        return `
    <li class="wizard-step-indicator active" aria-current="step">
      <span class="step-num" aria-hidden="true">${number}</span>
      <span class="step-label">${label}</span><span class="ss-sr-only">, step ${number} of ${steps.length}</span>
    </li>`;
      }
      return `
    <li class="wizard-step-indicator upcoming">
      <span class="step-num" aria-hidden="true">${number}</span>
      <span class="step-label">${label}</span><span class="ss-sr-only">, step ${number}, not yet available</span>
    </li>`;
    })
    .join('<li class="step-connector" aria-hidden="true"></li>');
}

/**
 * `primary` is trusted markup for the trailing button(s); the last one must be the default
 * (primary) button so it sits rightmost. The Return key handler clicks `.wizard-nav .btn-primary`.
 */
export function renderWizardNav(options: { back: boolean; primary: string; busy?: boolean; progress?: { current: number; total: number } }): string {
  const busy = options.busy ? " disabled" : "";
  return `<div class="wizard-nav">
            <button class="btn btn-secondary" data-action="wizard-cancel"${busy}>Cancel</button>
            <div class="wizard-nav__forward">
              ${options.back ? `<button class="btn btn-secondary" data-action="wizard-back"${busy}>Back</button>` : ""}
              ${options.progress ? `<span class="wizard-page-count" role="status" aria-label="Step ${options.progress.current} of ${options.progress.total}">${options.progress.current} / ${options.progress.total}</span>` : ""}
              ${options.primary}
            </div>
          </div>`;
}

// Keep the existing step IDs for media, review and the other deep links.
export const EXPERIENCE_STEP = 6;

export function setupStepOrder(oldWorld: boolean, offerApps = false): number[] {
  return [0, EXPERIENCE_STEP, ...(oldWorld ? [1] : []), 2, 4, ...(!oldWorld && offerApps ? [5] : []), 3];
}

export function setupStepMove(oldWorld: boolean, current: number, direction: -1 | 1, offerApps = false): number | null {
  const order = setupStepOrder(oldWorld, offerApps);
  const position = order.indexOf(current);
  return position < 0 ? null : order[position + direction] ?? null;
}

export function setupCanRevisit(oldWorld: boolean, current: number, target: number, offerApps = false): boolean {
  const order = setupStepOrder(oldWorld, offerApps);
  return order.indexOf(target) >= 0 && order.indexOf(target) < order.indexOf(current);
}
