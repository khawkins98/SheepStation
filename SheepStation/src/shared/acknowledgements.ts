/**
 * Read-only Third-Party Acknowledgements viewer (#2).
 *
 * Pure HTML/filtering helpers live here so unit tests can pin both the packaged
 * Contents/Resources/Licenses case and the missing-resources development-build
 * fallback without mounting a Tauri webview. Uses `data-modal` attributes only
 * (never `data-action` -- see `modal-shell.ts`).
 */
import { escapeAttr, escapeHtml } from "./escape.ts";

export interface ThirdPartyPackage {
  name: string;
  version: string;
  licence: string | null;
  dir: string | null;
  files: string[];
  overrideLicence: string | null;
}

export interface ThirdPartyManifest {
  schema: number | null;
  cargoTarget: string | null;
  cargo: ThirdPartyPackage[];
  npm: ThirdPartyPackage[];
}

export interface ThirdPartyAcknowledgements {
  packaged: boolean;
  credits: string | null;
  readme: string | null;
  manifest: ThirdPartyManifest | null;
  warnings: string[];
  fallbackMessage: string | null;
}

export function filterThirdPartyPackages(
  manifest: ThirdPartyManifest | null,
  query: string,
): { cargo: ThirdPartyPackage[]; npm: ThirdPartyPackage[] } {
  if (!manifest) return { cargo: [], npm: [] };
  const needle = query.trim().toLowerCase();
  if (!needle) {
    return { cargo: manifest.cargo, npm: manifest.npm };
  }
  const matches = (pkg: ThirdPartyPackage): boolean =>
    [pkg.name, pkg.version, pkg.licence ?? "", pkg.overrideLicence ?? ""]
      .some((field) => field.toLowerCase().includes(needle));
  return {
    cargo: manifest.cargo.filter(matches),
    npm: manifest.npm.filter(matches),
  };
}

function renderPackageRow(pkg: ThirdPartyPackage): string {
  const licence = pkg.licence ?? "licence undeclared";
  const overrideBadge = pkg.overrideLicence
    ? `<span class="ack-badge">SPDX override: ${escapeHtml(pkg.overrideLicence)}</span>`
    : "";
  const files = pkg.files.length
    ? `<div class="ack-pkg__files">Notice files: ${escapeHtml(pkg.files.join(", "))}</div>`
    : "";
  return `
    <li class="ack-pkg">
      <div class="ack-pkg__head">
        <strong>${escapeHtml(pkg.name)}</strong>
        <span class="ack-pkg__version">${escapeHtml(pkg.version)}</span>
        <span class="ack-pkg__licence">${escapeHtml(licence)}</span>
        ${overrideBadge}
      </div>
      ${files}
    </li>`;
}

function renderPackageSection(
  heading: string,
  packages: ThirdPartyPackage[],
  total: number,
): string {
  const countLabel = packages.length === total
    ? `${total}`
    : `${packages.length} of ${total}`;
  const items = packages.length
    ? `<ul class="ack-list">${packages.map(renderPackageRow).join("")}</ul>`
    : `<p class="ack-empty">No matching packages.</p>`;
  return `
    <section class="ack-section">
      <h3>${escapeHtml(heading)} <span class="ack-count">(${escapeHtml(countLabel)})</span></h3>
      ${items}
    </section>`;
}

export function renderAcknowledgementsPackagesHtml(
  manifest: ThirdPartyManifest | null,
  query: string,
): string {
  if (!manifest) return "";
  const filtered = filterThirdPartyPackages(manifest, query);
  return `
    ${renderPackageSection("Rust crates", filtered.cargo, manifest.cargo.length)}
    ${renderPackageSection("Bundled npm packages", filtered.npm, manifest.npm.length)}`;
}

export function renderAcknowledgementsSearchStatus(
  manifest: ThirdPartyManifest | null,
  query: string,
): string {
  const needle = query.trim();
  if (!manifest || !needle) return "";
  const { cargo, npm } = filterThirdPartyPackages(manifest, needle);
  const crateNoun = cargo.length === 1 ? "Rust crate" : "Rust crates";
  const npmNoun = npm.length === 1 ? "npm package" : "npm packages";
  return `Showing ${cargo.length} ${crateNoun} and ${npm.length} ${npmNoun} matching "${needle}".`;
}

/**
 * Show CREDITS.md as plain text: drop Markdown marks and link targets, keep the words.
 * Section links, "Source:"/"Ours:" lines and the paragraph about them go too, because they are
 * only links. The page address stays, so readers can open the linked version.
 */
export function creditsAsText(markdown: string): string {
  return markdown
    .replace(/^In the \[online version\]\(([^)]*)\)[\s\S]*?\n\n/m, "With links: $1\n\n")
    .replace(/\[open an issue\]\(([^)]*)\)/, "open an issue at $1")
    .replace(/^(?:\[[^\]]+\]\(#[^)]*\)(?: ·)?\s*)+$/gm, "")
    .replace(/^ +(?:Source|Ours): \[[\s\S]*?\)\.\n/gm, "")
    .replace(/\[([^\]]+)\]\([^)]*\)/g, "$1")
    .replace(/^#+ /gm, "")
    .replace(/\*\*|`/g, "")
    .trim();
}

export function renderAcknowledgementsBody(
  data: ThirdPartyAcknowledgements,
  query = "",
): string {
  const warnings = data.warnings.length
    ? `<div class="ack-warnings" role="status">${data.warnings
        .map((w) => `<p class="ack-warning">${escapeHtml(w)}</p>`)
        .join("")}</div>`
    : "";

  const content = data.packaged
    ? `
      ${data.credits
        ? `<details class="ack-readme-wrap" open>
            <summary>People and projects behind SheepStation (CREDITS.md)</summary>
            <pre class="ack-readme" tabindex="0">${escapeHtml(creditsAsText(data.credits))}</pre>
          </details>`
        : ""}
      ${data.readme
        ? `<details class="ack-readme-wrap"${data.credits ? "" : " open"}>
            <summary>Bundled licence index (README.txt)</summary>
            <pre class="ack-readme" tabindex="0">${escapeHtml(data.readme)}</pre>
          </details>`
        : ""}
      ${data.manifest
        ? `<div class="ack-search-row">
            <label class="ss-sr-only" for="ack-search-input">Filter bundled packages</label>
            <input
              id="ack-search-input"
              class="input ack-search"
              type="search"
              data-modal="ack-search"
              value="${escapeAttr(query)}"
              placeholder="Filter Rust crates or npm packages by name or licence"
            />
          </div>
          <p class="ack-search-status" data-modal="ack-search-status" role="status" aria-live="polite">${escapeHtml(renderAcknowledgementsSearchStatus(data.manifest, query))}</p>
          <div class="ack-packages" data-modal="ack-packages">
            ${renderAcknowledgementsPackagesHtml(data.manifest, query)}
          </div>`
        : ""}`
    : `<div class="ack-fallback">
        <p>${escapeHtml(
          data.fallbackMessage
            ?? "Third-party licence notices are packaged in release builds under Contents/Resources/Licenses.",
        )}</p>
      </div>`;

  return `
    <div class="ack-viewer">
      ${warnings}
      ${content}
    </div>
    <div class="modal-panel__actions">
      <button type="button" class="btn btn-primary" data-modal="close">Close</button>
    </div>`;
}
