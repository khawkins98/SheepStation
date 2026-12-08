export interface GuestScreenSize { width: number; height: number }

/** Advisory guest CrsrPin geometry from UI snapshot, never a DMEnd witness. */
export function parseGuestScreenSize(raw: string): GuestScreenSize | null {
  try {
    const snapshot = JSON.parse(raw);
    if (!snapshot || snapshot.schemaVersion !== 1 || snapshot.snapshotStatus !== undefined) return null;
    const screen = snapshot.screen;
    if (!screen || ![screen.width, screen.height].every((n) =>
      Number.isInteger(n) && n > 0 && n <= 8192)) return null;
    return { width: screen.width, height: screen.height };
  } catch { return null; }
}

/** A late reply from an exited process must not describe a replacement Mac. */
export class GuestScreenObservations {
  private generations = new Map<string, symbol>();
  private sizes = new Map<string, GuestScreenSize>();

  begin(id: string): symbol {
    const generation = Symbol(id);
    this.generations.set(id, generation);
    this.sizes.delete(id);
    return generation;
  }
  token(id: string): symbol { return this.generations.get(id) ?? this.begin(id); }
  isCurrent(id: string, generation: symbol): boolean { return this.generations.get(id) === generation; }
  clear(id: string): void { this.generations.delete(id); this.sizes.delete(id); }
  observe(id: string, generation: symbol, raw: string): void {
    if (!this.isCurrent(id, generation)) return;
    const size = parseGuestScreenSize(raw);
    if (size) this.sizes.set(id, size);
  }
  label(id: string): string {
    const size = this.sizes.get(id);
    return size ? `${size.width}×${size.height}` : "Display";
  }
}
