/**
 * What the catalogue picker does with a `resolve_catalog_entry` result.
 *
 * Pulled out of the modal so the mapping can be tested without a DOM: a `linkout` is a normal,
 * deliberate outcome for a source with no public download API (Macintosh Garden) -- not an error
 * -- and the wording here is what keeps the UI from framing it as one. `fetched` hands its path
 * straight to the existing `stageAndInsert` path; this module does not stage or insert anything
 * itself.
 *
 * The instruction (download from the page, drag the file in) is fixed and written for the person
 * reading it, not assembled from `resolution.reason` -- the backend's `reason` string is written
 * for a maintainer ("no public download API", "deep-linking", "data-sharing with other
 * catalogues") and reads as an excuse when it is the first thing a user sees after a click didn't
 * do what the other rows do. It is kept, unaltered, as `reasonDetail` so the UI can offer it
 * behind an optional "Why?" disclosure instead of leading with it.
 */

export type CatalogResolution =
  | { kind: "fetched"; path: string; cached: boolean }
  | { kind: "linkout"; url: string; reason: string };

export type CatalogOutcome =
  | { kind: "insert"; path: string; cached: boolean }
  | { kind: "linkout"; url: string; message: string; reasonDetail: string };

export function catalogResolutionOutcome(resolution: CatalogResolution): CatalogOutcome {
  if (resolution.kind === "fetched") {
    return { kind: "insert", path: resolution.path, cached: resolution.cached };
  }
  return {
    kind: "linkout",
    url: resolution.url,
    message: "Download the version you want from the page that just opened, then drag the " +
      "downloaded file onto this window. It will be prepared and inserted automatically, the " +
      "same as any other title.",
    reasonDetail: resolution.reason,
  };
}

/**
 * Validate dynamic external catalog URLs before passing them to the host shell opener.
 * Only http: and https: URLs are accepted; file:, javascript:, data:, smb:, and custom
 * schemes are rejected so catalog data cannot launch local files or handlers.
 */
export function parseSafeExternalUrl(rawUrl: string | null | undefined): string | null {
  if (typeof rawUrl !== "string") return null;
  const trimmed = rawUrl.trim();
  if (!trimmed) return null;
  try {
    const parsed = new URL(trimmed);
    if (parsed.protocol !== "http:" && parsed.protocol !== "https:") return null;
    return parsed.href;
  } catch {
    return null;
  }
}
