import { nativeSystemTarget } from "../../src/shared/native-system-target.ts";

/** Registered test-arm metadata; this never detects an OS from a ROM. */
export function nativeGoldenGuest(release = "922") {
  if (release !== "921" && release !== "922") throw new Error("Unknown native golden guest release");
  const target = nativeSystemTarget(`macos${release}`);
  return { ...target, release, journeyName: `WebView ${release === "921" ? "9.2.1" : "9.2.2"} Journey`,
    family: release === "921" ? "v02.24" : "v02.28",
    romMd5: release === "921" ? "f97d43821fea307578697a64b1705f8b" : "d69b40cf8fe0fa00c98c75dd41e888d4" };
}
