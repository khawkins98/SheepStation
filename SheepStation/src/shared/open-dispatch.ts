/**
 * Unified classification and dispatch for files/bundles opened via Finder
 * (`RunEvent::Opened`), CLI (`--open PATH`), or drag-and-drop (`handleFileDrop`).
 *
 * Distinct file formats stay strictly separated:
 * - `.sheepstation`: JSON pointer document -> selects/focuses Library Mac without
 *   auto-booting; warns cleanly if quarantined (`com.apple.quarantine`) or unknown.
 * - `.sheepvm`: upstream SheepShaver package bundle -> routed to import/convert-to-profile
 *   (preserving foreign-bundle, in-use, quarantine, and HFS/media checks; no auto-boot).
 * - Prefs / disk images / software -> routed to `handleFileDrop` staging/import flow.
 *
 * Credits: Em Adespoton (`adespoton`, `dadanobel/ptolemy#14`) for document/URI open
 * without auto-booting; Christian Bauer (Frodo 4.5 / SheepShaver).
 */
import { errorMessage } from "./command-error.ts";
import { fileName } from "./format.ts";

export interface MacPointerOpenResult {
  found: boolean;
  id: string;
  name: string;
  quarantined: boolean;
  warning: string | null;
  pointerName: string | null;
}

export interface SheepvmInspectResult {
  path: string;
  suggestedName: string;
  alreadyInLibrary: boolean;
  existingId: string | null;
  existingName: string | null;
  machineTarget: string;
  quarantined: boolean;
  quarantineWarning: string | null;
  inBundleFiles: string[];
  externalFiles: string[];
}

export interface SheepvmImportResult {
  alreadyInLibrary: boolean;
  profile: { id: string; name: string };
  quarantined: boolean;
  copiedFiles: number;
}

export type OpenedPathKind = "pointer" | "sheepvm" | "prefs" | "media";

export interface ClassifiedOpenedPath {
  kind: OpenedPathKind;
  path: string;
  basename: string;
  extension: string;
}

export function normalizeOpenedPath(raw: string): string {
  const trimmed = raw.trim();
  if (trimmed.length > 1) {
    return trimmed.replace(/\/+$/, "") || "/";
  }
  return trimmed;
}

/** Extensions the drop handler routes as ROMs, disks or discs; never a settings file. */
const MEDIA_EXTENSIONS = new Set([
  ".rom", ".bin", ".img", ".dsk", ".hfv", ".image", ".iso", ".toast", ".cdr", ".dmg",
]);

/**
 * Whether a dropped or opened file is a SheepShaver settings file, by name.
 *
 * The rule used to be "the name contains prefs", checked ahead of the disc and disk branches, so
 * "Photoshop Prefs Fix.iso" was sent to the settings importer and the user got an error about
 * settings (or an imported Mac) instead of an inserted disc. Deliberately no wider than the
 * names such a file really has: "prefs" (what this app writes inside a Mac's folder),
 * anything ending "_prefs" (".sheepshaver_prefs", "macos9_prefs"), and a renamed copy that
 * still carries "sheepshaver_prefs" (".sheepshaver_prefs.bak") unless its extension says it is
 * media. `basename` and `extension` are lower-case, as classifyOpenedPath produces them.
 */
export function isPrefsFileName(basename: string, extension: string): boolean {
  if (basename === "prefs" || basename.endsWith("_prefs")) return true;
  return basename.includes("sheepshaver_prefs") && !MEDIA_EXTENSIONS.has(extension);
}

export function classifyOpenedPath(rawPath: string): ClassifiedOpenedPath {
  const path = normalizeOpenedPath(rawPath);
  const basename = fileName(path).toLowerCase();
  const extension = basename.includes(".") ? basename.slice(basename.lastIndexOf(".")) : "";

  if (extension === ".sheepstation") {
    return { kind: "pointer", path, basename, extension };
  }
  if (extension === ".sheepvm") {
    return { kind: "sheepvm", path, basename, extension };
  }
  if (isPrefsFileName(basename, extension)) {
    return { kind: "prefs", path, basename, extension };
  }
  return { kind: "media", path, basename, extension };
}

export interface OpenDispatchDeps {
  openMacPointer: (path: string) => Promise<MacPointerOpenResult>;
  inspectSheepvmBundle: (path: string) => Promise<SheepvmInspectResult>;
  importSheepvmBundle: (path: string, allowQuarantined: boolean) => Promise<SheepvmImportResult>;
  confirmQuarantinedSheepvm: (inspect: SheepvmInspectResult) => Promise<boolean>;
  selectMac: (id: string) => Promise<void>;
  handleLegacyDrop: (path: string) => Promise<void>;
  notifyInfo: (message: string, durationMs?: number) => void;
  notifySuccess: (message: string, durationMs?: number) => void;
  notifyError: (message: string, durationMs?: number) => void;
}

export async function dispatchSpecialOpenedPath(
  classified: ClassifiedOpenedPath,
  deps: OpenDispatchDeps,
): Promise<"handled" | "delegate-legacy"> {
  if (classified.kind === "pointer") {
    try {
      const result = await deps.openMacPointer(classified.path);
      if (!result.found) {
        deps.notifyError(
          result.warning ??
            `Cannot open “${fileName(classified.path)}”: Mac “${result.name}” was not found in your Library.`,
          10000,
        );
        return "handled";
      }
      await deps.selectMac(result.id);
      if (result.quarantined) {
        deps.notifyInfo(
          result.warning ??
            `“${fileName(classified.path)}” is marked as downloaded from the internet (com.apple.quarantine). Selected “${result.name}” without starting it.`,
          10000,
        );
      } else {
        deps.notifySuccess(`Selected “${result.name}” (not started).`);
      }
    } catch (err) {
      deps.notifyError(`Could not open “${fileName(classified.path)}”: ${errorMessage(err)}`, 10000);
    }
    return "handled";
  }

  if (classified.kind === "sheepvm") {
    try {
      const inspect = await deps.inspectSheepvmBundle(classified.path);
      if (inspect.alreadyInLibrary && inspect.existingId) {
        await deps.selectMac(inspect.existingId);
        deps.notifyInfo(
          `“${inspect.existingName ?? inspect.suggestedName}” is already in your Mac Library.`,
        );
        return "handled";
      }
      if (inspect.quarantined) {
        const confirmed = await deps.confirmQuarantinedSheepvm(inspect);
        if (!confirmed) {
          deps.notifyInfo("Import cancelled.");
          return "handled";
        }
      }
      const imported = await deps.importSheepvmBundle(classified.path, inspect.quarantined);
      await deps.selectMac(imported.profile.id);
      deps.notifySuccess(
        `Imported “${imported.profile.name}” from .sheepvm bundle (not started).`,
      );
    } catch (err) {
      deps.notifyError(`Could not import “${fileName(classified.path)}”: ${errorMessage(err)}`, 10000);
    }
    return "handled";
  }

  return "delegate-legacy";
}
