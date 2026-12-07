import fs from "node:fs";
import path from "node:path";

// Read-only parity with manifest_store.rs Envelope/profile_id/token. Project
// only after validation, so an unknown or ambiguous envelope cannot select a
// foreign VM. This does not establish CAS or process ownership. Callers retain
// their full wizard/profile assertions and independent live-process checks.
// Profile fields remain raw: the phase assertions validate their own contracts.
export type ManifestProfile = { id: string; [key: string]: any };

function object(value: unknown): value is Record<string, unknown> {
  return value !== null && typeof value === "object" && !Array.isArray(value);
}

function token(value: unknown): boolean {
  return typeof value === "string" && value.length === 32 && /^[0-9a-f]{32}$/.test(value);
}

export function decodeManifest(value: unknown): ManifestProfile[] {
  let profiles: unknown[];
  let incarnations: Record<string, unknown> | undefined;
  if (Array.isArray(value)) {
    profiles = value;
  } else if (object(value)) {
    const keys = Object.keys(value).sort().join(",");
    if (keys !== "incarnations,profiles,revision,schema" || value.schema !== 2
        || !token(value.revision) || !Array.isArray(value.profiles) || !object(value.incarnations)) {
      throw new Error("invalid library schema/revision/envelope");
    }
    profiles = value.profiles;
    incarnations = value.incarnations;
  } else {
    throw new Error("library must be a legacy array or schema-2 envelope");
  }
  const ids = new Set<string>();
  for (const profile of profiles) {
    const id = object(profile) ? profile.id : undefined;
    if (typeof id !== "string" || !id || Buffer.byteLength(id, "utf8") > 255
        || Buffer.from(id, "utf8").toString("utf8") !== id
        || id === "." || id === ".." || /[/\\\0]/.test(id)) {
      throw new Error("invalid profile ID");
    }
    if (ids.has(id)) throw new Error("duplicate profile ID");
    ids.add(id);
  }
  if (incarnations !== undefined && (Object.keys(incarnations).length !== ids.size
      || Object.keys(incarnations).some(id => !ids.has(id))
      || Object.values(incarnations).some(value => !token(value)))) {
    throw new Error("invalid profile incarnation set");
  }
  return profiles as ManifestProfile[];
}

export function readManifest(library: string): ManifestProfile[] {
  // Refuse malformed UTF-8 rather than letting Node replace invalid bytes and
  // accidentally admit a different ID than the file actually contains.
  // Preserve a BOM in the string so JSON.parse rejects it, as serde_json does.
  const text = new TextDecoder("utf-8", { fatal: true, ignoreBOM: true }).decode(
    fs.readFileSync(path.join(library, "vms.json")));
  return decodeManifest(JSON.parse(text));
}
