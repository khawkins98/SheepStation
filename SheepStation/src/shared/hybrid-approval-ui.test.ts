import { describe, expect, it } from "vitest";
import { renderAppSettings, type AppSettingsContext } from "../settings/app-settings.ts";
import {
  HYBRID_SANDBOX_STATEMENT,
  canTrustPublisher,
  formatDigestShort,
  renderHybridApprovalBody,
} from "./hybrid-approval-ui.ts";
import type { HybridPendingApproval, HybridPolicyView } from "./ipc-types.ts";

const DIGEST_A = "a".repeat(64);
const PUBKEY_B = "b".repeat(64);

function makePending(overrides: Partial<HybridPendingApproval> = {}): HybridPendingApproval {
  return {
    vmId: "vm-1",
    packageDigest: DIGEST_A,
    packageId: "com.example.calc",
    hasValidSig: false,
    publisherId: "",
    pubkeySha256: "",
    requestedMemMib: 128,
    allowTiles: false,
    ...overrides,
  };
}

function makeAppSettingsContext(overrides: Partial<AppSettingsContext> = {}): AppSettingsContext {
  return {
    unclassic: { status: null, pending: null, error: null },
    engine: { found: true, path: "/Applications/SheepShaver", detail: "Ready", source: "bundled" },
    library: { path: "/Users/test/Library/Application Support/SheepStation/VMs", exists: true },
    expertMode: false,
    quarantineDetected: false,
    stagedCache: { path: "/tmp/cache", exists: true, entries: 0, bytes: 0, inUse: 0 },
    clearingCache: false,
    ...overrides,
  };
}

function makePolicy(overrides: Partial<HybridPolicyView> = {}): HybridPolicyView {
  return {
    hybridEnabled: false,
    storePath: "/Users/test/Library/Application Support/SheepStation/hybrid-approvals.json",
    exists: true,
    killSwitchJson: false,
    killSwitchEnvActive: false,
    killSwitchEffective: false,
    entries: [],
    trustedPublishers: [],
    revokedPublishers: [],
    ...overrides,
  };
}

describe("hybrid-approval-ui", () => {
  it("gates Trust Publisher strictly on valid signature and valid publisher identity", () => {
    expect(canTrustPublisher(makePending())).toBe(false);
    expect(canTrustPublisher(makePending({
      hasValidSig: false,
      publisherId: "acme.dev",
      pubkeySha256: PUBKEY_B,
    }))).toBe(false);
    expect(canTrustPublisher(makePending({
      hasValidSig: true,
      publisherId: "bad/id",
      pubkeySha256: PUBKEY_B,
    }))).toBe(false);
    expect(canTrustPublisher(makePending({
      hasValidSig: true,
      publisherId: "acme.dev",
      pubkeySha256: "B".repeat(64),
    }))).toBe(false);
    expect(canTrustPublisher(makePending({
      hasValidSig: true,
      publisherId: "acme.dev",
      pubkeySha256: PUBKEY_B,
    }))).toBe(true);
  });

  it("renders unsigned approval dialog without Trust Publisher and includes sandbox boundary", () => {
    const html = renderHybridApprovalBody(makePending({ allowTiles: true, requestedMemMib: 256 }));
    expect(html).toContain("Unsigned local package");
    expect(html).toContain("256 MiB");
    expect(html).toContain("Requested (viewport tiles)");
    expect(html).toContain(HYBRID_SANDBOX_STATEMENT);
    expect(html).toContain(formatDigestShort(DIGEST_A));
    expect(html).toContain(DIGEST_A);
    expect(html).toContain('data-hybrid-decision="deny"');
    expect(html).toContain('data-hybrid-decision="allow_version"');
    expect(html).not.toContain('data-hybrid-decision="trust_publisher"');
    expect(html).not.toContain("data-action=");
    expect(html).not.toMatch(/—|&mdash;|&#8212;/);
  });

  it("renders signed approval dialog with Trust Publisher button", () => {
    const html = renderHybridApprovalBody(makePending({
      hasValidSig: true,
      publisherId: "Acme.Dev",
      pubkeySha256: PUBKEY_B,
    }));
    expect(html).toContain("Signed by Acme.Dev");
    expect(html).toContain(PUBKEY_B);
    expect(html).toContain('data-hybrid-decision="trust_publisher"');
  });

  it("escapes XSS payloads in packageId, publisherId, and digests", () => {
    const html = renderHybridApprovalBody(makePending({
      packageId: '<img src=x onerror="alert(1)">',
      packageDigest: '"><script>evil()</script>',
      hasValidSig: true,
      publisherId: "<svg onload=alert(2)>",
      pubkeySha256: '"><b onclick=x()>',
    }));
    expect(html).not.toContain("<img src=x");
    expect(html).not.toContain("<script>");
    expect(html).not.toContain("<svg onload");
    expect(html).toContain("&lt;img src=x onerror=&quot;alert(1)&quot;&gt;");
    expect(html).not.toContain('data-hybrid-decision="trust_publisher"');
  });
});

describe("Settings -> Hybrid Applications", () => {
  it("renders kill-switch toggle, package table, trusted and revoked publisher tables", () => {
    const html = renderAppSettings(makeAppSettingsContext({
      hybrid: {
        error: null,
        policy: makePolicy({
          entries: [
            {
              packageDigest: DIGEST_A,
              packageId: "com.example.calc",
              status: "approved",
              trustTier: "local_dev",
              maxMemMib: 128,
              maxTimeoutMs: 5000,
              allowTiles: true,
            },
            {
              packageDigest: "c".repeat(64),
              packageId: "com.example.bad",
              status: "revoked",
              trustTier: "third_party",
              maxMemMib: 64,
              maxTimeoutMs: 5000,
              allowTiles: false,
            },
          ],
          trustedPublishers: [
            {
              publisherId: "Acme.Dev",
              pubkeySha256: PUBKEY_B,
              trustTier: "third_party",
              maxMemMib: 256,
              maxTimeoutMs: 10000,
              allowTiles: false,
            },
          ],
          revokedPublishers: ["bad.pub"],
        }),
      },
    }));

    expect(html).toContain("Hybrid Applications");
    expect(html).toContain('id="hybrid-enabled"');
    expect(html).toContain('data-hybrid-policy-badge>Disabled<');
    expect(html).toContain('data-action="hybrid-toggle-kill-switch"');
    expect(html).toContain('data-next-state="on"');
    expect(html).toContain("com.example.calc");
    expect(html).toContain("com.example.bad");
    expect(html).toContain(`data-action="hybrid-revoke-entry" data-digest="${DIGEST_A}"`);
    expect(html).toContain(`data-action="hybrid-remove-entry" data-digest="${"c".repeat(64)}"`);
    expect(html).toContain("Acme.Dev");
    expect(html).toContain(`data-action="hybrid-revoke-publisher" data-target="${PUBKEY_B}"`);
    expect(html).toContain("bad.pub");
    expect(html).toContain('data-action="hybrid-unrevoke-publisher" data-target="bad.pub"');
    expect(html).not.toMatch(/—|&mdash;|&#8212;/);
  });

  it("renders Active badge and checked toggle when hybridEnabled is true", () => {
    const html = renderAppSettings(makeAppSettingsContext({
      hybrid: {
        error: null,
        policy: makePolicy({ hybridEnabled: true }),
      },
    }));
    expect(html).toContain('data-hybrid-policy-badge>Active<');
    expect(html).toMatch(/id="hybrid-enabled"[^>]*checked/);
  });

  it("disables toggle and controls while busy", () => {
    const html = renderAppSettings(makeAppSettingsContext({
      hybrid: {
        error: null,
        busy: true,
        policy: makePolicy({ hybridEnabled: true }),
      },
    }));
    expect(html).toMatch(/id="hybrid-enabled"[^>]*disabled/);
    expect(html).toMatch(/data-action="hybrid-toggle-kill-switch"[^>]*disabled/);
    expect(html).toMatch(/data-action="hybrid-refresh-policy"[^>]*disabled/);
  });

  it("shows kill-switch active state and env override notice", () => {
    const html = renderAppSettings(makeAppSettingsContext({
      hybrid: {
        error: null,
        policy: makePolicy({
          hybridEnabled: true,
          killSwitchJson: true,
          killSwitchEnvActive: true,
          killSwitchEffective: true,
        }),
      },
    }));
    expect(html).toContain('data-hybrid-policy-badge>Kill Switch Active<');
    expect(html).toContain('data-next-state="off"');
    expect(html).toContain("NS_HYBRID_KILL_SWITCH");
  });

  it("escapes store error messages and policy entries", () => {
    const html = renderAppSettings(makeAppSettingsContext({
      hybrid: {
        error: '<script>alert("boom")</script>',
        policy: null,
      },
    }));
    expect(html).not.toContain("<script>");
    expect(html).toContain("&lt;script&gt;alert(&quot;boom&quot;)&lt;/script&gt;");
  });
});
