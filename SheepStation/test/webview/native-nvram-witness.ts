/** Passive typed service evidence; no guest writes or address assumptions. */
export function nativeServiceWitness(snapshot: unknown, expectedOn: boolean, bootLog: string) {
  const raw = snapshot as { nonce?: unknown; nvramService?: {
    status?: unknown; view?: unknown; valueHex?: unknown;
  } } | null;
  const service = raw?.nvramService;
  const base = { bootLog, snapshotNonce: raw?.nonce, expectedOn,
    serviceValue: service?.valueHex };
  if (typeof raw?.nonce !== "string" || !raw.nonce || service?.status !== "readable"
      || service.view !== "guest-logical-memory" || typeof service.valueHex !== "string"
      || !/^[0-9a-f]{8}$/.test(service.valueHex)) {
    return { ...base, verdict: "UNMEASURED", reason: "no fresh readable guest-logical native service" };
  }
  if ((service.valueHex !== "00000000") !== expectedOn) {
    return { ...base, verdict: "FAIL", reason: "native service disagrees with Remember PRAM settings" };
  }
  return { ...base, verdict: "PASS", reason: "typed guest service matches the selected route" };
}
