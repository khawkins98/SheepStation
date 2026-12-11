/**
 * Covers the fix for the user-advocate report's #4: staging failures reaching the user as raw CLI
 * diagnostics ("sheep stage: unsupported input: ... nor a directory", a `brew install` command,
 * two 64-character checksums). Each case below is a real string the CLI is known to produce.
 */
import { describe, expect, it } from "vitest";
import { humanizeStageError } from "./stage-error.ts";

describe("humanizeStageError", () => {
  it("names the file for an unsupported input, without the classifier's decision tree", () => {
    const raw = "sheep stage: unsupported input: manual.pdf is neither mountable media, a " +
      "supported archive (.bin, .cpt, .dmg, .hqx, .sea, .sit, .zip), nor a directory";
    const result = humanizeStageError(raw);
    expect(result.headline).toBe('SheepStation can\'t open "manual.pdf".');
    expect(result.detail).not.toMatch(/neither mountable media/);
  });

  it("explains an unreadable disc image instead of wrapping it", () => {
    const raw = "sheep stage: unsupported input: Game.img is not a disc image SheepStation can " +
      "read (no HFS volume found)";
    const result = humanizeStageError(raw);
    expect(result.headline).toBe('SheepStation can\'t read the disc image "Game.img".');
    expect(result.detail).toMatch(/DiskCopy/);
  });

  it("explains a missing host tool without a shell command", () => {
    const raw = "sheep stage: required host tool not found: unar (brew install unar)";
    const result = humanizeStageError(raw);
    expect(result.headline + (result.detail ?? "")).not.toMatch(/brew/i);
    expect(result.headline).toMatch(/helper tool/i);
  });

  it("explains a checksum mismatch without printing the hashes", () => {
    const raw = "sheep catalog resolve: bugdom-demo: checksum mismatch " +
      "(expected 12ef3423179e3de7c4c20fa41328aad04359f46f3aefdd6ce329735688aadc1e, " +
      "got a91b000000000000000000000000000000000000000000000000000000000000)";
    const result = humanizeStageError(raw);
    expect(result.headline + (result.detail ?? "")).not.toMatch(/[0-9a-f]{16,}/);
    expect(result.headline).toMatch(/didn't match/i);
  });

  it("explains a network failure in plain terms", () => {
    const raw = "sheep catalog resolve: nanosaur: download failed: <urlopen error " +
      "[Errno 8] nodename nor servname provided>";
    const result = humanizeStageError(raw);
    expect(result.headline).toMatch(/couldn't reach/i);
    expect(result.headline + (result.detail ?? "")).not.toMatch(/urlopen|errno/i);
  });

  it("explains a native HFS+ build failure without naming internal tools", () => {
    for (const raw of [
      "sheep stage: native-hfsplus: /usr/bin/hdiutil create failed: Resource busy",
      "sheep stage: native HFS+ staging failed",
    ]) {
      const result = humanizeStageError(raw);
      expect(result.headline).toMatch(/couldn't prepare a mac-readable disc/i);
      expect(result.headline + (result.detail ?? "")).not.toMatch(/native-hfsplus|hdiutil/i);
    }
  });

  it("strips the CLI prefix even for an unrecognized failure shape", () => {
    const result = humanizeStageError("sheep stage: some brand new failure the CLI added");
    expect(result.headline).toBe("some brand new failure the CLI added");
  });

  it("strips a catalog-resolve subcommand prefix", () => {
    const result = humanizeStageError("sheep catalog resolve: bugdom-demo: something went wrong");
    expect(result.headline).not.toMatch(/^sheep/i);
  });

  it("explains an emoji/CJK title that MacRoman can't encode", () => {
    const raw = "sheep stage: '😀 Game' contains a character classic Mac OS cannot " +
      "represent (not encodable as MacRoman): 'charmap' codec can't encode character " +
      "'\\U0001f600' in position 0: character maps to <undefined>";
    const result = humanizeStageError(raw);
    expect(result.headline).toMatch(/can't display/i);
    expect(result.headline).toContain("😀 Game");
    expect(result.headline + (result.detail ?? "")).not.toMatch(/charmap|codec|undefined/i);
  });

  it("explains a title with a symbol MacRoman can't represent the same way", () => {
    // Plain curly quotes/dashes are actually IN MacRoman (Mac OS defines them) and encode
    // fine -- an arrow or other dingbat is a real failure, verified against the CLI's own
    // _validate_volume_name().
    const raw = "sheep stage: 'Adventure→Land' contains a character classic Mac OS " +
      "cannot represent (not encodable as MacRoman): 'charmap' codec can't encode character " +
      "'\\u2192' in position 9: character maps to <undefined>";
    const result = humanizeStageError(raw);
    expect(result.headline).toMatch(/can't display/i);
    expect(result.headline + (result.detail ?? "")).not.toMatch(/charmap|codec|undefined/i);
  });

  it("explains a missing catalogue manifest without a bare filesystem path as the headline", () => {
    // The real #1007 failure: the packaged .app shipped without catalog-seed.json, so every
    // "sheep catalog list" call raised this. The absolute Contents/Resources path is useful
    // detail for a bug report, but it must not be the headline the user reads first.
    const raw = "sheep catalog list: cannot read catalogue manifest " +
      "/Users/x/SheepStation.app/Contents/Resources/launcher/SheepShaver/tools/sheeplib/" +
      "catalog-seed.json: [Errno 2] No such file or directory";
    const result = humanizeStageError(raw);
    expect(result.headline).not.toMatch(/Contents\/Resources|Errno/);
    expect(result.headline).toMatch(/catalogue/i);
    expect(result.detail).toMatch(/catalog-seed\.json/);
  });

  it("explains a malformed catalogue manifest the same way", () => {
    const raw = "sheep catalog list: malformed catalogue manifest /path/catalog-seed.json: " +
      "Expecting value: line 1 column 1 (char 0)";
    const result = humanizeStageError(raw);
    expect(result.headline).not.toMatch(/\/path/);
    expect(result.headline).toMatch(/catalogue/i);
  });

  it("strips a catalog-list subcommand prefix", () => {
    const result = humanizeStageError("sheep catalog list: something went wrong");
    expect(result.headline).not.toMatch(/^sheep/i);
  });

  it("strips classic-software subcommand prefixes with or without a leading sheep token", () => {
    expect(humanizeStageError("sheep classic-software list: manifest unreadable").headline)
      .toBe("manifest unreadable");
    expect(humanizeStageError("classic-software list: manifest unreadable").headline)
      .toBe("manifest unreadable");
    expect(humanizeStageError("sheep classic-software stage: download failed for gc").headline)
      .toBe("Couldn't reach the source to download this title.");
    for (const raw of [
      "classic-software stage: native-hfsplus: /usr/bin/hdiutil create failed: Resource busy",
      "sheep classic-software stage: native-hfsplus: /usr/bin/hdiutil create failed: Resource busy",
    ]) {
      const result = humanizeStageError(raw);
      expect(result.headline).toMatch(/couldn't prepare a mac-readable disc/i);
      expect(result.headline + (result.detail ?? "")).not.toMatch(/classic-software|native-hfsplus|hdiutil/i);
    }
  });

  it("passes through a message with no CLI prefix unchanged", () => {
    expect(humanizeStageError("a plain message").headline).toBe("a plain message");
  });
});

describe("the drive being occupied", () => {
  /**
   * Reported live. The raw refusal reached a user as "Disconnect the managed Exchange Disk
   * before inserting a disc; both use device 1" -- three implementation nouns, and it called
   * the disk "Exchange Disk" while the window beside it called the same disk "Removable Disk".
   */
  it("says which disk, in the words the rest of the app uses", () => {
    const raw = "Disconnect the managed Exchange Disk before inserting a disc; both use device 1.";
    const { headline, detail } = humanizeStageError(raw);
    expect(headline).toContain("removable disk");
    expect(headline).not.toMatch(/device 1|Exchange Disk/);
    expect(detail).not.toMatch(/device 1|Exchange Disk/);
  });

  it("tells the user what to do about it", () => {
    const { detail } = humanizeStageError("both use device 1.");
    expect(detail).toMatch(/Disconnect it while this Mac is stopped/);
  });

  it("keeps the runtime-disc wording of the same refusal", () => {
    // vm.rs raises a differently-worded variant of the same rule.
    const raw = "Disconnect the managed Exchange Disk before inserting a runtime disc; both use device 1.";
    expect(humanizeStageError(raw).headline).toContain("removable disk");
  });
});
