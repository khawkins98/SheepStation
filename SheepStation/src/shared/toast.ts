/**
 * Transient status messages.
 *
 * Self-contained: its dependencies are escapeHtml and the dialog shell, and it owns the container
 * element it renders into rather than participating in the app's whole-page render(). Moved out of
 * main.ts (#814) so that extracted windows can report errors without importing the Library.
 *
 * ERRORS ARE NOT TOASTS. `showToast(message, "error")` opens a dialog instead -- see
 * `error-modal.ts` for why, and for what happens when an error arrives while another dialog is
 * already open. The name and signature stay so that every existing call site keeps working and
 * the routing lives in ONE place rather than at seventy-five of them; nothing about a caller
 * changes except where its message ends up.
 *
 * Passive info/success toasts stay `pointer-events: none` and fade out automatically. Actionable
 * download-style notifications (for example a saved PDF print offering "Open PDF" / "Show in
 * Finder") opt into `.toast--interactive` with hover-paused auto-dismiss and an explicit dismiss
 * control.
 */
import { escapeHtml } from "./escape.ts";
import { reportError } from "./error-modal.ts";

type ToastType = "info" | "success" | "error";

export interface ToastAction {
  label: string;
  onClick: () => void;
  primary?: boolean;
}

export interface ToastOptions {
  actions?: ToastAction[];
  dismissible?: boolean;
}

interface Toast {
  id: number;
  message: string;
  type: ToastType;
  actions: ToastAction[];
  dismissible: boolean;
  durationMs: number;
  remainingMs: number;
  timerStartedAt: number | null;
  hovered: boolean;
  focused: boolean;
  timer: ReturnType<typeof setTimeout> | null;
}

let toasts: Toast[] = [];
let toastCounter = 0;

function clearToastTimer(toast: Toast): void {
  if (toast.timer !== null) {
    clearTimeout(toast.timer);
    toast.timer = null;
  }
  if (toast.timerStartedAt !== null) {
    const elapsed = Math.max(0, Date.now() - toast.timerStartedAt);
    toast.remainingMs = Math.max(0, toast.remainingMs - elapsed);
    toast.timerStartedAt = null;
  }
}

function scheduleToastDismiss(toast: Toast, delayMs: number): void {
  clearToastTimer(toast);
  toast.remainingMs = delayMs;
  toast.timerStartedAt = Date.now();
  toast.timer = setTimeout(() => dismissToast(toast.id), delayMs);
}

function resumeToastIfUnengaged(toast: Toast): void {
  if (toast.hovered || toast.focused) return;
  if (!toasts.some((t) => t.id === toast.id)) return;
  scheduleToastDismiss(toast, Math.max(4000, toast.remainingMs));
}

function dismissToast(id: number): void {
  const existing = toasts.find((toast) => toast.id === id);
  if (existing) clearToastTimer(existing);
  toasts = toasts.filter((toast) => toast.id !== id);
  renderToasts();
}

export function showToast(
  message: string,
  type: ToastType = "info",
  durationMs = 5000,
  options?: ToastOptions,
) {
  // The one branch. `durationMs` is still accepted for errors so every existing call site keeps
  // working unchanged; it has no meaning for a dialog, which is dismissed rather than waited out.
  if (type === "error") {
    reportError(message);
    return;
  }
  const id = ++toastCounter;
  const actions = options?.actions ? [...options.actions] : [];
  const dismissible = options?.dismissible === true || actions.length > 0;
  const toast: Toast = {
    id,
    message,
    type,
    actions,
    dismissible,
    durationMs,
    remainingMs: durationMs,
    timerStartedAt: null,
    hovered: false,
    focused: false,
    timer: null,
  };
  toasts.push(toast);
  renderToasts();
  scheduleToastDismiss(toast, durationMs);
}

function buildToastElement(toast: Toast): HTMLElement {
  const wrapper = document.createElement("div");
  const interactive = toast.actions.length > 0 || toast.dismissible;
  if (!interactive) {
    wrapper.innerHTML = `<div class="toast toast-${toast.type}" data-toast-card="${toast.id}">
      <span class="toast__accent" aria-hidden="true"></span>
      <span class="toast__message">${escapeHtml(toast.message)}</span>
    </div>`;
    return wrapper.firstElementChild as HTMLElement;
  }

  const actionsHtml = toast.actions.length > 0
    ? `<div class="toast__actions">${toast.actions
        .map(
          (action, idx) =>
            `<button type="button" class="toast__action${action.primary ? " toast__action--primary" : ""}" data-toast-id="${toast.id}" data-toast-action="${idx}">${escapeHtml(action.label)}</button>`,
        )
        .join("")}</div>`
    : "";
  const closeHtml = toast.dismissible
    ? `<button type="button" class="toast__close" data-toast-dismiss="${toast.id}" aria-label="Dismiss notification">&times;</button>`
    : "";
  wrapper.innerHTML = `<div class="toast toast-${toast.type} toast--interactive" data-toast-card="${toast.id}">
      <div class="toast__row">
        <span class="toast__accent" aria-hidden="true"></span>
        <span class="toast__message">${escapeHtml(toast.message)}</span>
        ${closeHtml}
      </div>
      ${actionsHtml}
    </div>`;
  const card = wrapper.firstElementChild as HTMLElement;

  // Bind interactive action, dismiss, hover-pause, and keyboard focus-pause handlers once
  // per card; reconciling by data-toast-card keeps hovered/focused cards alive when other
  // toasts arrive or dismiss.
  card.addEventListener("mouseenter", () => {
    toast.hovered = true;
    clearToastTimer(toast);
  });
  card.addEventListener("mouseleave", () => {
    toast.hovered = false;
    resumeToastIfUnengaged(toast);
  });
  card.addEventListener("focusin", () => {
    toast.focused = true;
    clearToastTimer(toast);
  });
  card.addEventListener("focusout", (event) => {
    const next = event.relatedTarget as Node | null;
    if (next && card.contains(next)) return;
    toast.focused = false;
    resumeToastIfUnengaged(toast);
  });
  const closeBtn = card.querySelector<HTMLButtonElement>(`[data-toast-dismiss="${toast.id}"]`);
  closeBtn?.addEventListener("click", () => dismissToast(toast.id));
  for (let idx = 0; idx < toast.actions.length; idx++) {
    const actionBtn = card.querySelector<HTMLButtonElement>(
      `[data-toast-id="${toast.id}"][data-toast-action="${idx}"]`,
    );
    const handler = toast.actions[idx]?.onClick;
    if (actionBtn && handler) {
      actionBtn.addEventListener("click", () => {
        handler();
        dismissToast(toast.id);
      });
    }
  }
  return card;
}

export function renderToasts() {
  let container = document.getElementById("toast-container");
  if (!container) {
    container = document.createElement("div");
    container.id = "toast-container";
    container.setAttribute("role", "status");
    container.setAttribute("aria-live", "polite");
    container.setAttribute("aria-atomic", "false");
    document.body.appendChild(container);
    // The anchor moves with the window; follow it while a toast is up.
    window.addEventListener("resize", () => placeToastContainer(document.getElementById("toast-container")));
  }
  placeToastContainer(container);

  const liveIds = new Set(toasts.map((t) => String(t.id)));
  for (const child of Array.from(container.children)) {
    const cardId = child.getAttribute("data-toast-card");
    if (!cardId || !liveIds.has(cardId)) {
      child.remove();
    }
  }
  for (const toast of toasts) {
    if (!container.querySelector(`[data-toast-card="${toast.id}"]`)) {
      container.appendChild(buildToastElement(toast));
    }
  }
}

/** Gap, in CSS pixels, between the toast and the top edge of the guest display. */
const TOAST_ANCHOR_INSET_PX = 12;

/**
 * Position the toast stack above the Settings Done footer when present, or keep the default corner.
 */
function placeToastContainer(container: HTMLElement | null): void {
  if (!container) return;
  // Measure the footer rather than assuming its height: wrapped text or larger
  // type must never put save feedback back over the Done button.
  const footer = document.querySelector<HTMLElement>(".configuration-window__footer");
  if (footer) {
    container.style.bottom = `${Math.round(window.innerHeight - footer.getBoundingClientRect().top + TOAST_ANCHOR_INSET_PX)}px`;
  } else {
    container.style.removeProperty("bottom");
  }
  container.classList.remove("toast-container--display");
  container.style.removeProperty("top");
  container.style.removeProperty("left");
  container.style.removeProperty("max-width");
}
