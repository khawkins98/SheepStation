/** Declared OS intent, never inferred from a ROM label or override filename. */
export function nativeSystemTarget(value?: string | null): {
  id: "macos921" | "macos922"; name: string; sysv: "0921" | "0922";
} {
  if (value === "macos921") return { id: "macos921", name: "Mac OS 9.2.1", sysv: "0921" };
  // Historical native records and the ordinary wizard default retain 9.2.2.
  if (value == null || value === "" || value === "macos922") {
    return { id: "macos922", name: "Mac OS 9.2.2", sysv: "0922" };
  }
  throw new Error("Choose Mac OS 9.2.1 or 9.2.2 as this native Mac's target.");
}
