import { describe, expect, it } from "vitest";
import { JIT_CACHE_NOTICE, shouldShowJitCacheNotice } from "./jit-cache-notice.ts";

describe("jit cache notice (#2601)", () => {
  it("shows once per VM and names the setting", () => {
    const shown = new Set<string>();
    expect(shouldShowJitCacheNotice(shown, "a")).toBe(true);
    expect(shouldShowJitCacheNotice(shown, "a")).toBe(false);
    expect(shouldShowJitCacheNotice(shown, "b")).toBe(true);
    expect(JIT_CACHE_NOTICE).toContain("JIT Cache Size");
    expect(JIT_CACHE_NOTICE).toContain("SheepStation → Settings…");
    expect(JIT_CACHE_NOTICE).toContain("Mac Settings → Advanced");
    expect(JIT_CACHE_NOTICE).toContain("Help → SheepStation Help");
    expect(JIT_CACHE_NOTICE).not.toContain("Help > FAQ");
    expect(JIT_CACHE_NOTICE).not.toContain("Settings > Advanced");
  });
});
