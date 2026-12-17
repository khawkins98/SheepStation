import type {
  UnclassicInstallProgress,
  UnclassicRuntimeStatus,
  UnclassicView,
} from "../settings/unclassic.ts";

export const UNCLASSIC_PENDING_CLOSE_MESSAGE =
  "Finish installing or removing the UnClassic Linux Runtime before closing settings.";

export interface UnclassicSettingsController {
  readonly view: UnclassicView;
  run(action?: "status" | "install" | "remove"): Promise<void>;
  setProgress(progress: UnclassicInstallProgress | null): void;
}

export interface UnclassicEventTarget {
  addEventListener(type: string, listener: EventListener): void;
  removeEventListener(type: string, listener: EventListener): void;
}

export type UnclassicListenFn = <T = unknown>(
  event: string,
  handler: (event: { payload: T }) => void,
) => Promise<() => void>;

export interface AttachUnclassicSettingsOptions {
  controller: UnclassicSettingsController;
  listen: UnclassicListenFn;
  onStatusChange?: (status: UnclassicRuntimeStatus | null) => void;
  onCloseBlocked?: () => void;
  eventTarget?: UnclassicEventTarget;
}

export interface UnclassicSettingsBinding {
  /** Returns true (and notifies `onCloseBlocked`) when a runtime install/removal is active. */
  blockCloseIfPending(): boolean;
  /** Detaches DOM and Tauri event listeners. Safe to call more than once. */
  dispose(): void;
}

/**
 * Holding Return across a setup redraw must not activate the newly focused UnClassic action button.
 */
export function shouldSuppressUnclassicEnterRepeat(event: {
  repeat?: boolean;
  key?: string;
  target?: EventTarget | null;
}): boolean {
  if (!event.repeat || event.key !== "Enter") return false;
  const target = event.target as { dataset?: { action?: string } } | null | undefined;
  return target?.dataset?.action === "unclassic";
}

export function isUnclassicCloseBlocked(view: Pick<UnclassicView, "pending">): boolean {
  return Boolean(view.pending);
}

/**
 * Shared UnClassic runtime lifecycle binding for both SheepStation Settings and Mac Settings:
 * - refreshes runtime status on initial mount, window focus, and `unclassic-runtime-changed`
 * - forwards `unclassic-runtime-progress` updates to the controller
 * - suppresses auto-repeat Enter on `[data-action="unclassic"]` controls
 * - guards window close while a runtime install or removal is in flight
 */
export function attachUnclassicSettingsWindow(
  options: AttachUnclassicSettingsOptions,
): UnclassicSettingsBinding {
  const { controller, listen, onStatusChange, onCloseBlocked } = options;
  const eventTarget: UnclassicEventTarget = options.eventTarget ?? window;
  let disposed = false;
  const unlistens: Array<() => void> = [];

  const registerUnlisten = (pending: Promise<() => void>) => {
    void pending
      .then((unlisten) => {
        if (disposed) unlisten();
        else unlistens.push(unlisten);
      })
      .catch(() => {});
  };

  const refreshStatus = () => {
    void controller.run("status").then(() => {
      if (!disposed) onStatusChange?.(controller.view.status);
    });
  };

  const onFocus: EventListener = () => {
    refreshStatus();
  };

  const onKeydown: EventListener = (event) => {
    if (shouldSuppressUnclassicEnterRepeat(event as KeyboardEvent)) {
      event.preventDefault();
    }
  };

  eventTarget.addEventListener("focus", onFocus);
  eventTarget.addEventListener("keydown", onKeydown);

  registerUnlisten(
    listen("unclassic-runtime-changed", () => {
      if (disposed) return;
      controller.setProgress(null);
      refreshStatus();
    }),
  );
  registerUnlisten(
    listen<UnclassicInstallProgress>("unclassic-runtime-progress", (event) => {
      if (disposed) return;
      controller.setProgress(event.payload);
    }),
  );
  registerUnlisten(
    listen("vm-running-state", () => {
      if (disposed) return;
      refreshStatus();
    }),
  );

  refreshStatus();

  return {
    blockCloseIfPending(): boolean {
      if (!isUnclassicCloseBlocked(controller.view)) return false;
      onCloseBlocked?.();
      return true;
    },
    dispose(): void {
      if (disposed) return;
      disposed = true;
      eventTarget.removeEventListener("focus", onFocus);
      eventTarget.removeEventListener("keydown", onKeydown);
      while (unlistens.length > 0) {
        unlistens.pop()?.();
      }
    },
  };
}
