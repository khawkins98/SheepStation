import { describe, expect, it } from "vitest";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import ts from "typescript";
import { decodeManifest, readManifest } from "./library-manifest.ts";

const cases: { name: string; value: any; valid: boolean }[] = JSON.parse(fs.readFileSync(
  new URL("../../../SheepShaver/e2e/tests/fixtures/library-manifests.json", import.meta.url), "utf8"));

describe("read-only Rust manifest format contract", () => {
  it.each([Buffer.from("{"), Buffer.from("undefined"),
    Buffer.from([0xef, 0xbb, 0xbf, 0x5b, 0x5d]),
    Buffer.from('[{"id":"own.sheepvm","future":NaN}]'),
    Buffer.from('[{"id":"own.sheepvm","future":Infinity}]'),
    Buffer.concat([Buffer.from('[{"id":"bad'), Buffer.from([0xff]), Buffer.from('.sheepvm"}]')])])(
    "refuses malformed JSON or UTF-8: %s", raw => {
      const root = fs.mkdtempSync(path.join(os.tmpdir(), "manifest-invalid-"));
      try {
        fs.writeFileSync(path.join(root, "vms.json"), raw);
        expect(() => readManifest(root)).toThrow();
      } finally {
        fs.rmSync(root, { recursive: true, force: true });
      }
    });

  it.each(cases)("$name", ({ value, valid }) => {
    const root = fs.mkdtempSync(path.join(os.tmpdir(), "manifest-reader-"));
    try {
      fs.writeFileSync(path.join(root, "vms.json"), JSON.stringify(value));
      if (valid) {
        const expected = Array.isArray(value) ? value : value.profiles;
        expect(decodeManifest(value)).toEqual(expected);
        expect(readManifest(root)).toEqual(expected);
      } else {
        expect(() => readManifest(root)).toThrow();
      }
    } finally {
      fs.rmSync(root, { recursive: true, force: true });
    }
  });

  it("executes the real create-phase manifest assertions for both formats", () => {
    // Extract the actual wizard's persisted-state assertions, not a duplicate
    // expectation list. No WDIO app/UI launch is needed to expose array drift.
    const source = fs.readFileSync(new URL("./specs/smoke.spec.ts", import.meta.url), "utf8");
    const begin = source.indexOf("    const manifest = readManifest(library);", source.indexOf('timeoutMsg: "created VM did not settle'));
    const end = source.indexOf("\n  });", begin);
    expect(begin).toBeGreaterThan(0);
    const code = ts.transpileModule(source.slice(begin, end), {
      compilerOptions: { target: ts.ScriptTarget.ES2022 },
    }).outputText;
    // `nativeNvram` is the spec's Remember PRAM settings choice (#2681), read from the
    // golden runner's environment just before Create.
    const assertCreated = new Function("readManifest", "library", "expect", "path", "fs", "iso", "guest",
      "nativeNvram", "apps", code);
    const guest = { id: "922", release: "922", family: "newworld-922", romMd5: "rom-md5" };
    const root = fs.mkdtempSync(path.join(os.tmpdir(), "wizard-manifest-"));
    try {
      const id = "own.sheepvm";
      const home = path.join(root, id);
      fs.mkdirSync(home);
      const iso = path.join(root, "installer.iso");
      fs.writeFileSync(iso, "fixture media, never launched");
      const disk = path.join(home, "My Mac.dsk");
      fs.writeFileSync(disk, "fixture disk, never launched");
      fs.writeFileSync(path.join(home, "prefs"), "screen win/800/600\ndynamic_resize true\nvideo_mode_list full\n");
      const profile: Record<string, unknown> = { id, machine_target: "newworld", ati_graphics: false, r100_graphics: false,
        graphics_adapter: "sheepstation", graphics_choice_remembered: true,
        graphics_policy_version: 1, storage_topology: "native-separate-v1", installer_media: iso,
        os_target: guest.id, media_rom: { family: guest.family, source_path: fs.realpathSync(iso),
          md5: guest.romMd5, path: "private-rom" }, rom_path: "private-rom",
        system_disk: disk, system_disk_format: "preformatted",
        native_nvram_device: "c".repeat(32) };
      for (const value of [[profile], { schema: 2, revision: "a".repeat(32), profiles: [profile],
        incarnations: { [id]: "b".repeat(32) } }]) {
        fs.writeFileSync(path.join(root, "vms.json"), JSON.stringify(value));
        assertCreated(readManifest, root, expect, path, fs, iso, guest, "on");
        expect(() => assertCreated(readManifest, root, expect, path, fs, iso, guest, "on", "on")).toThrow();
        profile.unclassic = { enabled: true, token: "d".repeat(32) };
        fs.writeFileSync(path.join(root, "vms.json"), JSON.stringify(value));
        assertCreated(readManifest, root, expect, path, fs, iso, guest, "on", "on");
        expect(() => assertCreated(readManifest, root, expect, path, fs, iso, guest, "on", "off")).toThrow();
        delete profile.unclassic;
        // Ensure preserving the assertions matters: a wrong topology must fail.
        profile.storage_topology = "wrong";
        fs.writeFileSync(path.join(root, "vms.json"), JSON.stringify(value));
        expect(() => assertCreated(readManifest, root, expect, path, fs, iso, guest, "on")).toThrow();
        profile.storage_topology = "native-separate-v1";
        // #2681: On requires a bound device; Off requires none, and the recorded choice.
        fs.writeFileSync(path.join(root, "vms.json"), JSON.stringify(value));
        expect(() => assertCreated(readManifest, root, expect, path, fs, iso, guest, "off")).toThrow();
        delete profile.native_nvram_device;
        fs.writeFileSync(path.join(root, "vms.json"), JSON.stringify(value));
        expect(() => assertCreated(readManifest, root, expect, path, fs, iso, guest, "off")).toThrow();
        profile.native_nvram_disabled = true;
        fs.writeFileSync(path.join(root, "vms.json"), JSON.stringify(value));
        assertCreated(readManifest, root, expect, path, fs, iso, guest, "off");
        expect(() => assertCreated(readManifest, root, expect, path, fs, iso, guest, "on")).toThrow();
        delete profile.native_nvram_disabled;
        profile.native_nvram_device = "c".repeat(32);
      }
    } finally {
      fs.rmSync(root, { recursive: true, force: true });
    }
  });
});
