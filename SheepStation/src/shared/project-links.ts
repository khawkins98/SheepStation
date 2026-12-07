/**
 * The one place the app names its public source repository (#3651).
 *
 * WHY (technical): help, refusal, settings and first-run screens all link to the repository's
 * README, docs and issue tracker. They used to hard-code the private development repository
 * (`khawkins98/NewSheep`), which public users cannot open. Every link now derives from this
 * constant, so the cutover to the public repository is a one-line change here and in the Rust
 * twin, `PROJECT_REPO_URL` in `src-tauri/src/main.rs`; keep the two identical.
 *
 * WHY (plain): a "Get help" link that 404s for every user is worse than no link.
 *
 * Limit: the public repository `khawkins98/sheepstation` is created at the cutover (#3646).
 * Until then these links 404, including for the maintainer, who reads the private repository
 * instead. Deliberately no per-issue link helper: issue numbers do NOT carry over to the public
 * repository (its history starts fresh), so a link to a pre-cutover issue would 404 now and point
 * at an unrelated issue later. Cite such issues as plain text.
 */
export const PROJECT_REPO_URL = "https://github.com/khawkins98/sheepstation";

/** The public issue tracker. */
export const PROJECT_ISSUES_URL = `${PROJECT_REPO_URL}/issues`;

/** A file on the default branch, e.g. `projectFileUrl("docs/INSTALLER-MEDIA.md")`. */
export function projectFileUrl(path: string): string {
  return `${PROJECT_REPO_URL}/blob/main/${path}`;
}
