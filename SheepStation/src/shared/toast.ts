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
 * The reason errors stopped being toasts is the reason they never expired: the app puts real
 * content in them -- a bug-report zip path, an exported filename, a hash prefix, a Terminal
 * command to run. That belongs somewhere it can be read at the reader's pace and selected, which
 * a 13px strip in the corner of the window was not. Informational and success toasts still fade,
 * because they say nothing worth keeping.
 */
import { escapeHtml } from "./escape.ts";
import { reportError } from "./error-modal.ts";

type ToastType = "info" | "success" | "error";

interface Toast {
  id: number;
  message: string;
  type: ToastType;
}

let toasts: Toast[] = [];
let toastCounter = 0;

function dismissToast(id: number): void {
  toasts = toasts.filter((toast) => toast.id !== id);
  renderToasts();
}

export function showToast(message: string, type: ToastType = "info", durationMs = 5000) {
  // The one branch. `durationMs` is still accepted for errors so every existing call site keeps
  // working unchanged; it has no meaning for a dialog, which is dismissed rather than waited out.
  if (type === "error") {
    reportError(message);
    return;
  }
  const id = ++toastCounter;
  toasts.push({ id, message, type });
  renderToasts();
  setTimeout(() => dismissToast(id), durationMs);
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
  // Every toast that reaches here fades on its own, so none of them carries a dismiss control:
  // the ✕ and the never-expiring toast both existed for errors, which are dialogs now.
  container.innerHTML = toasts
    .map((toast) => `<div class="toast toast-${toast.type}">
      <span class="toast__accent" aria-hidden="true"></span>
      <span class="toast__message">${escapeHtml(toast.message)}</span>
    </div>`)
    .join("");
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
